/*
 * floss_camd.c - FLOSS msm_camera server for GT-I9505 (jflte), replacing
 * the proprietary mm-qcamera-daemon for the rear camera (Fujitsu M10MO "jc")
 * and the front camera (Samsung s5k6b2yx raw Bayer through the VFE pixel
 * pipeline, msmcam_front.c; its AE/AWB runs in the HAL, floss_3a.c, and
 * reaches us as FRONT_CID_* controls).
 *
 * The kernel (msm-jf server/msm_cam_server.c) turns client operations on
 * /dev/video0 into commands for the process holding /dev/video100:
 *   OPEN          -> open /dev/msm_camera/<config>, then set sizes + hw init
 *   VID_CAP_TYPE  -> (S_FMT) validate the NV21 preview (1440x1080, 1920x1080,
 *                    1280x720; the HAL sets the jc size first) or the RDI2
 *                    capture instance (2816x4101 lines), fill planes
 *   STREAM_ON/OFF -> VFE/CSI/ISPIF/sensor sequence (msmcam_hw.c)
 *   SET_CTRL      -> whitelisted jc native commands (3A, sizes, fps)
 *   CLOSE         -> release VFE/ISPIF subdevs, close config node
 * The msm-jf kernel always diverts RDI2 frames to the server for
 * post-processing (msm_mctl_check_pp: OUTPUT_TYPE_R2) and holds them until
 * MSM_CAM_IOCTL_PICT_PP_DONE; the daemon hands each one straight back to the
 * client's RDI2 instance (config-node event MSM_CAM_RESP_DIV_FRAME_EVT_MSG).
 * Everything else is acknowledged without action.
 *
 * Runs as the init service (user camera, SELinux mm-qcamerad), like the
 * daemon it replaces. Logs to logcat, tag "floss_camd".
 * SPDX-License-Identifier: GPL-2.0-only
 */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#include <android/log.h>
#include <media/msm_camera.h>

#include "floss_3a.h"
#include "msmcam_front.h"
#include "msmcam_hw.h"

#define PAYLOAD_MAX 8192

static void alog(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    __android_log_vprint(ANDROID_LOG_INFO, "floss_camd", fmt, ap);
    va_end(ap);
}

static int session_ok, front, front_streaming;
static int front_w, front_h;
static unsigned n_divert;

/* SIGTERM is honoured only between sessions, and only CLOSE_QUIET_MS after the
 * last CLOSE. The kernel's msm_close() sends CLOSE to us, then powers the
 * sensor down (mctl_release) and only afterwards clears pcam_active
 * (msm_server_end_session). msm_close_server(), run when this process closes
 * /dev/video100, does not take that lock: inside the window it calls
 * mctl_release a second time and then dereferences pmctl->pcam_ptr, already
 * NULL, which is a kernel oops and a reboot (twice on 2026-12-12). */
#define CLOSE_QUIET_MS 3000
static volatile sig_atomic_t term_requested;
static struct timespec last_close;
static long ms_since(const struct timespec *t)
{
    struct timespec n;
    clock_gettime(CLOCK_MONOTONIC, &n);
    return (n.tv_sec - t->tv_sec) * 1000 + (n.tv_nsec - t->tv_nsec) / 1000000;
}
static void on_term(int sig) { (void)sig; term_requested = 1; }

static void subscribe_divert(void)
{
    struct v4l2_event_subscription sub = { .type = V4L2_EVENT_PRIVATE_START + MSM_CAM_RESP_DIV_FRAME_EVT_MSG };
    if (ioctl(msmcam_cfg, VIDIOC_SUBSCRIBE_EVENT, &sub) < 0) alog("config subscribe divert: %s", strerror(errno));
}

/* one pending config-node event: return a diverted RDI2 frame to its client */
static void on_config_event(void)
{
    struct msm_isp_event_ctrl ue;
    struct v4l2_event ev;
    memset(&ue, 0, sizeof ue);
    memset(&ev, 0, sizeof ev);
    *(uint32_t *)ev.u.data = (uint32_t)(uintptr_t)&ue;   /* kernel copies the event ctrl here */
    if (ioctl(msmcam_cfg, VIDIOC_DQEVENT, &ev) < 0) { alog("config DQEVENT: %s", strerror(errno)); return; }
    if (ev.type != V4L2_EVENT_PRIVATE_START + MSM_CAM_RESP_DIV_FRAME_EVT_MSG) return;
    struct msm_pp_frame fr = ue.isp_data.div_frame.frame;
    if (!msmcam_handle_rdi2 || fr.inst_handle != msmcam_handle_rdi2) {
        alog("divert: frame for handle %#x (RDI2 %#x), mode %u: not ours, returned dirty-free anyway",
             fr.inst_handle, msmcam_handle_rdi2, ue.isp_data.div_frame.image_mode);
    }
    int rc = ioctl(msmcam_cfg, MSM_CAM_IOCTL_PICT_PP_DONE, &fr);
    if (++n_divert <= 3 || rc < 0)
        alog("divert %u: RDI2 frame %u buf %u returned to client: %s", n_divert, fr.frame_id, fr.buf_idx,
             rc < 0 ? strerror(errno) : "ok");
}

/* The config node name does not identify the camera (the kernel hands out
 * config nodes per session); the sensor name on it does. */
static int on_open(const char *cfgname)
{
    char node[96], fw[64];
    session_ok = front = 0;
    snprintf(node, sizeof node, "/dev/msm_camera/%s", cfgname);
    msmcam_cfg = open(node, O_RDWR);
    alog("OPEN %s: %s", node, msmcam_cfg >= 0 ? "ok" : strerror(errno));
    if (msmcam_cfg < 0) return 0;
    struct msm_camsensor_info info;
    memset(&info, 0, sizeof info);
    if (ioctl(msmcam_cfg, MSM_CAM_IOCTL_GET_SENSOR_INFO, &info) == 0 && !strncmp(info.name, "s5k6b2yx", 8)) front = 1;
    alog("sensor '%.32s': %s camera", info.name, front ? "front (FLOSS VFE pipeline)" : "rear (jc ISP)");
    if (!front && !msmcam_firmware_safe(0, fw, sizeof fw)) {   /* refuse the session */
        close(msmcam_cfg);
        msmcam_cfg = -1;
        return 0;
    }
    if (!front) subscribe_divert();
    n_divert = 0;
    return 1;
}

static void after_open(void)
{
    msmcam_cfg_errs = 0;
    if (front) { session_ok = msmcam_hw_init() == 0; return; }
    /* the ISP picks these up at CFG_SET_MODE (jc_set_sizes) */
    msmcam_native(EXT_CAM_SET_PREVIEW_SIZE, 0, MSMCAM_W, MSMCAM_H);
    msmcam_native(EXT_CAM_SET_CAPTURE_SIZE, 0, 4128, 3096);
    msmcam_cfg_errs = 0;
    session_ok = msmcam_hw_init() == 0;
}

static int on_vid_cap(char *payload)
{
    struct img_plane_info *pi = (struct img_plane_info *)payload;
    alog("VID_CAP_TYPE %ux%u fmt %.4s planes %u mode %u handle %#x", pi->width, pi->height,
         (char *)&pi->pixelformat, pi->num_planes, pi->ext_mode, pi->inst_handle);
    if (!session_ok) return 0;
    if (front) {
        if (!front_size_ok(pi->width, pi->height) || pi->num_planes != 2 || pi->pixelformat != V4L2_PIX_FMT_NV21 ||
            pi->ext_mode != MSM_V4L2_EXT_CAPTURE_MODE_PREVIEW || !msmcam_handle_ok(pi->inst_handle))
            return 0;
        msmcam_handle = pi->inst_handle;
        front_w = pi->width; front_h = pi->height;
        pi->plane[0].plane_id = 0; pi->plane[0].offset = 0; pi->plane[0].size = pi->width * pi->height;
        pi->plane[1].plane_id = 1; pi->plane[1].offset = 0; pi->plane[1].size = pi->width * pi->height / 2;
        pi->sp_y_offset = 0;
        return sizeof *pi;
    }
    if (pi->ext_mode == MSM_V4L2_EXT_CAPTURE_MODE_RDI2) {
        /* jc capture data (CSI DT 0x32): one plane of 2816-byte lines */
        if (pi->width != MSMCAM_RDI2_W || pi->height != MSMCAM_RDI2_H || pi->num_planes != 1 ||
            pi->pixelformat != V4L2_PIX_FMT_YUYV || !msmcam_handle_rdi2_ok(pi->inst_handle))
            return 0;
        msmcam_handle_rdi2 = pi->inst_handle;
        pi->plane[0].plane_id = 0; pi->plane[0].offset = 0; pi->plane[0].size = MSMCAM_RDI2_SIZE;
        pi->sp_y_offset = 0;
        return sizeof *pi;
    }
    if (!msmcam_size_ok(pi->width, pi->height) || pi->num_planes != 2 ||
        pi->pixelformat != V4L2_PIX_FMT_NV21 || pi->ext_mode != MSM_V4L2_EXT_CAPTURE_MODE_PREVIEW ||
        !msmcam_handle_ok(pi->inst_handle))
        return 0;
    msmcam_handle = pi->inst_handle;
    msmcam_w = pi->width; msmcam_h = pi->height;     /* WM geometry at STREAM_ON */
    pi->plane[0].plane_id = 0; pi->plane[0].offset = 0; pi->plane[0].size = pi->width * pi->height;
    pi->plane[1].plane_id = 1; pi->plane[1].offset = 0; pi->plane[1].size = pi->width * pi->height / 2;
    pi->sp_y_offset = 0;
    return sizeof *pi;
}

/* front 3A from the HAL (floss_3a): exposure, WB gains, CCM by CCT/lux */
static int front_ctrl(uint32_t id, uint32_t v)
{
    static int n;
    if (!session_ok) return 0;
    if (!front_streaming) return 1;   /* the HAL re-sends its state after stream on */
    int rc;
    switch (id & FRONT_CID_MASK) {
    case FRONT_CID_EXP:
        rc = front_set_exposure(v & 0xFFF, v >> 12);
        break;
    case FRONT_CID_WB:
        rc = front_set_wb(v >> 16, 128, v & 0xFFFF);
        break;
    case FRONT_CID_CCM: {
        float m[9];
        f3a_ccm((float)(v >> 16), (float)(v & 0xFFFF), m);
        rc = front_set_ccm(m);
        break;
    }
    default:
        return 0;
    }
    if (++n <= 6 || rc) alog("front ctrl %#x value %#x: %s", id, v, rc ? "failed" : "ok");
    return rc == 0;
}

static int on_set_ctrl(const char *payload)
{
    const struct v4l2_control *c = (const struct v4l2_control *)payload;
    if (front) return front_ctrl((uint32_t)c->id, (uint32_t)c->value);
    if (((uint32_t)c->id & MSMCAM_CID_MASK) != MSMCAM_CID_NATIVE) {
        alog("SET_CTRL id %#x value %d: not a FLOSS control, ignored", c->id, c->value);
        return 1;
    }
    uint16_t mode = c->id & 0xFF, addr = (c->id >> 8) & 0xFF;
    if (!session_ok || !msmcam_native_allowed(mode)) return 0;
    return msmcam_native(mode, addr, (uint32_t)c->value >> 16, c->value & 0xFFFF) >= 0;
}

int main(void)
{
    static char payload[PAYLOAD_MAX];
    msmcam_log = alog;
    msmcam_srv = open(MSMCAM_SERVER_NODE, O_RDWR | O_NONBLOCK);
    if (msmcam_srv < 0) { alog("open %s: %s", MSMCAM_SERVER_NODE, strerror(errno)); return 1; }
    struct v4l2_event_subscription sub = { .type = V4L2_EVENT_ALL };
    if (ioctl(msmcam_srv, VIDIOC_SUBSCRIBE_EVENT, &sub) < 0) { alog("subscribe: %s", strerror(errno)); return 1; }
    msmcam_find_subdev_revisions();
    struct sigaction sa = { .sa_handler = on_term };   /* no SA_RESTART: poll returns EINTR */
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    alog("ready (pid %d)", getpid());

    for (;;) {
        if (term_requested && msmcam_cfg < 0 && ms_since(&last_close) >= CLOSE_QUIET_MS) {
            alog("SIGTERM: no session for %ld ms, exiting", ms_since(&last_close));
            return 0;
        }
        struct pollfd p[2] = { { .fd = msmcam_srv, .events = POLLIN | POLLPRI },
                               { .fd = msmcam_cfg, .events = POLLPRI } };
        if (poll(p, msmcam_cfg >= 0 ? 2 : 1, term_requested ? 250 : -1) <= 0) continue;
        if (msmcam_cfg >= 0 && (p[1].revents & POLLPRI)) on_config_event();
        if (!(p[0].revents & (POLLIN | POLLPRI))) continue;
        struct v4l2_event ev;
        memset(&ev, 0, sizeof ev);
        if (ioctl(msmcam_srv, VIDIOC_DQEVENT, &ev) < 0) continue;
        if (ev.type != V4L2_EVENT_PRIVATE_START + MSM_CAM_RESP_V4L2) continue;
        struct msm_isp_event_ctrl ie;
        memset(&ie, 0, sizeof ie);
        memset(payload, 0, sizeof payload);
        ie.isp_data.ctrl.queue_idx = ev.u.data[0];
        ie.isp_data.ctrl.value = payload;
        struct msm_camera_v4l2_ioctl_t io = { .len = sizeof ie, .ioctl_ptr = &ie };
        if (ioctl(msmcam_srv, MSM_CAM_V4L2_IOCTL_GET_EVENT_PAYLOAD, &io) < 0) {
            alog("GET_EVENT_PAYLOAD: %s", strerror(errno));
            continue;
        }
        struct msm_ctrl_cmd c = ie.isp_data.ctrl;
        int status = 1, len = 0, opened = 0;
        switch (c.type) {
        case MSM_V4L2_OPEN:
            status = opened = on_open(payload);
            break;
        case MSM_V4L2_CLOSE:
            alog("CLOSE (%u RDI2 frames returned)", n_divert);
            if (msmcam_cfg >= 0) { msmcam_hw_release(); close(msmcam_cfg); msmcam_cfg = -1; }
            session_ok = front = front_streaming = 0;
            msmcam_handle = msmcam_handle_rdi2 = 0;
            clock_gettime(CLOCK_MONOTONIC, &last_close);
            if (term_requested) alog("SIGTERM pending: exiting %d ms after this CLOSE", CLOSE_QUIET_MS);
            break;
        case MSM_V4L2_VID_CAP_TYPE:
            len = on_vid_cap(payload);
            status = len > 0;
            break;
        case MSM_V4L2_STREAM_ON:
            alog("STREAM_ON stream_type %u", c.stream_type);
            if (front)
                status = front_streaming = session_ok && c.stream_type == MSM_V4L2_EXT_CAPTURE_MODE_PREVIEW &&
                                           front_hw_stream_on(msmcam_handle, front_w, front_h, FM_DEFAULT) == 0;
            else if (c.stream_type == MSM_V4L2_EXT_CAPTURE_MODE_RDI2)   /* joins at the preview STREAM_ON, as in stock */
                status = session_ok && msmcam_handle_rdi2_ok(msmcam_handle_rdi2);
            else
                status = session_ok && c.stream_type == MSM_V4L2_EXT_CAPTURE_MODE_PREVIEW && msmcam_hw_stream_on() == 0;
            break;
        case MSM_V4L2_STREAM_OFF:
            alog("STREAM_OFF stream_type %u", c.stream_type);
            if (session_ok && c.stream_type == MSM_V4L2_EXT_CAPTURE_MODE_PREVIEW) {
                if (front) { front_streaming = 0; front_hw_stream_off(); }
                else msmcam_hw_stream_off();
            }
            if (c.stream_type == MSM_V4L2_EXT_CAPTURE_MODE_RDI2) msmcam_handle_rdi2 = 0;
            break;
        case MSM_V4L2_SET_CTRL:
            status = on_set_ctrl(payload);
            break;
        default:
            alog("cmd type %u (len %u) acknowledged without action", c.type, c.length);
            break;
        }
        c.status = status;
        c.length = len;
        c.value = len ? payload : NULL;
        io.len = sizeof c;
        io.ioctl_ptr = &c;
        if (ioctl(msmcam_srv, MSM_CAM_V4L2_IOCTL_CTRL_CMD_DONE, &io) < 0)
            alog("CTRL_CMD_DONE type %u: %s", c.type, strerror(errno));
        if (opened) after_open();
    }
}
