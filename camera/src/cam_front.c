/*
 * cam_front.c - M4 bring-up test for the jflte front camera (s5k6b2yx raw
 * Bayer) through the VFE pixel pipeline, with FLOSS AE/AWB (floss_3a) in the
 * loop. Acts as the msm camera server itself (like cam_rdi for M1): stop
 * mm-qcamera-daemon / floss_camd first.
 *
 *   cam_front [FRAMES] [WxH] [MODULES_HEX]
 *
 * Reports statistics only (luma/chroma means, spread, levels, 3A state,
 * frame rate, sequence gaps); no image is written anywhere.
 * SPDX-License-Identifier: GPL-2.0-only
 */
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include <media/msm_camera.h>
#include <media/msm_isp.h>

#include "floss_3a.h"
#include "msmcam_front.h"
#include "msmcam_hw.h"

#define NBUF 6
#define ALIGN4K(x) (((x) + 4095) & ~4095u)
#define PAYLOAD_MAX 8192

struct ion3_alloc { size_t len, align; unsigned int heap_mask, flags; void *handle; };
struct ion3_fd { void *handle; int fd; };
struct ion3_handle { void *handle; };
#define ION3_IOC_ALLOC _IOWR('I', 0, struct ion3_alloc)
#define ION3_IOC_FREE _IOWR('I', 1, struct ion3_handle)
#define ION3_IOC_SHARE _IOWR('I', 4, struct ion3_fd)
#define ION3_IOMMU_HEAP_ID 25

static int W = 1920, H = 1080;
static uint32_t g_modules = FM_DEFAULT;
static volatile int g_stop, g_stream_ok;
static int g_reply_errs;

static double now_s(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

static void logf_(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    printf("[%9.3f] ", now_s());
    vprintf(fmt, ap);
    printf("\n");
    fflush(stdout);
    va_end(ap);
}

/* ---- server -------------------------------------------------------------- */
static void *server_thread(void *arg)
{
    (void)arg;
    static char payload[PAYLOAD_MAX];
    while (!g_stop) {
        struct pollfd p = { .fd = msmcam_srv, .events = POLLIN | POLLPRI };
        if (poll(&p, 1, 200) <= 0) continue;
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
        if (ioctl(msmcam_srv, MSM_CAM_V4L2_IOCTL_GET_EVENT_PAYLOAD, &io) < 0) continue;
        struct msm_ctrl_cmd c = ie.isp_data.ctrl;
        int status = 1, reply_len = 0;
        switch (c.type) {
        case MSM_V4L2_OPEN: {
            char node[96];
            snprintf(node, sizeof node, "/dev/msm_camera/%s", payload);
            msmcam_cfg = open(node, O_RDWR);
            logf_("server: OPEN %s: %s", node, msmcam_cfg >= 0 ? "ok" : strerror(errno));
            status = msmcam_cfg >= 0;
            break;
        }
        case MSM_V4L2_CLOSE:
            logf_("server: CLOSE");
            if (msmcam_cfg >= 0) { close(msmcam_cfg); msmcam_cfg = -1; }
            break;
        case MSM_V4L2_VID_CAP_TYPE: {
            struct img_plane_info *pi = (struct img_plane_info *)payload;
            logf_("server: VID_CAP_TYPE %ux%u fmt %.4s planes %u mode %u handle %#x", pi->width, pi->height,
                  (char *)&pi->pixelformat, pi->num_planes, pi->ext_mode, pi->inst_handle);
            if ((int)pi->width != W || (int)pi->height != H || pi->num_planes != 2 || !msmcam_handle_ok(pi->inst_handle)) {
                status = 0;
                break;
            }
            msmcam_handle = pi->inst_handle;
            pi->plane[0].plane_id = 0; pi->plane[0].offset = 0; pi->plane[0].size = W * H;
            pi->plane[1].plane_id = 1; pi->plane[1].offset = 0; pi->plane[1].size = W * H / 2;
            pi->sp_y_offset = 0;
            reply_len = sizeof *pi;
            break;
        }
        case MSM_V4L2_STREAM_ON:
            logf_("server: STREAM_ON");
            g_stream_ok = front_hw_stream_on(msmcam_handle, W, H, g_modules) == 0;
            status = g_stream_ok;
            break;
        case MSM_V4L2_STREAM_OFF:
            logf_("server: STREAM_OFF");
            front_hw_stream_off();
            break;
        default:
            break;
        }
        c.status = status;
        c.length = reply_len;
        c.value = reply_len ? payload : NULL;
        io.len = sizeof c;
        io.ioctl_ptr = &c;
        if (ioctl(msmcam_srv, MSM_CAM_V4L2_IOCTL_CTRL_CMD_DONE, &io) < 0) g_reply_errs++;
    }
    return NULL;
}

/* ---- buffers -------------------------------------------------------------- */
struct ionbuf { int ion; void *h; int fd; size_t len; uint8_t *p; };

static int ion_get(int ion, size_t len, struct ionbuf *b)
{
    struct ion3_alloc a = { .len = len, .align = 4096, .heap_mask = 1u << ION3_IOMMU_HEAP_ID, .flags = 0 };
    if (ioctl(ion, ION3_IOC_ALLOC, &a) < 0) { logf_("ION alloc %zu: %s", len, strerror(errno)); return -1; }
    struct ion3_fd f = { .handle = a.handle };
    if (ioctl(ion, ION3_IOC_SHARE, &f) < 0) { logf_("ION share: %s", strerror(errno)); return -1; }
    b->ion = ion; b->h = a.handle; b->fd = f.fd; b->len = len;
    b->p = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_SHARED, f.fd, 0);
    if (b->p == MAP_FAILED) { b->p = NULL; logf_("mmap: %s", strerror(errno)); return -1; }
    memset(b->p, 0xA5, len);
    return 0;
}

static void ion_put(struct ionbuf *b)
{
    if (b->p) munmap(b->p, b->len);
    if (b->fd >= 0) close(b->fd);
    if (b->h) { struct ion3_handle hh = { .handle = b->h }; ioctl(b->ion, ION3_IOC_FREE, &hh); }
    memset(b, 0, sizeof *b);
    b->fd = -1;
}

static int qbuf(int v, struct ionbuf *y, struct ionbuf *c, int i)
{
    struct v4l2_plane pl[2];
    memset(pl, 0, sizeof pl);
    pl[0].m.userptr = (unsigned long)y->fd; pl[0].length = W * H;
    pl[1].m.userptr = (unsigned long)c->fd; pl[1].length = W * H / 2;
    struct v4l2_buffer b;
    memset(&b, 0, sizeof b);
    b.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE; b.memory = V4L2_MEMORY_USERPTR;
    b.index = i; b.m.planes = pl; b.length = 2;
    if (ioctl(v, VIDIOC_QBUF, &b) < 0) { logf_("QBUF %d: %s", i, strerror(errno)); return -1; }
    return 0;
}

struct fstats { double ymean, ysd, vmean, umean, csd; int ymin, ymax, levels, unwritten; };
static void stats(const uint8_t *y, const uint8_t *c, struct fstats *s)
{
    long hist[256] = { 0 };
    double sum = 0, sq = 0, vs = 0, us = 0, cs = 0;
    long n = 0, nc = 0;
    int unw = 0;
    for (int j = 0; j < H; j += 4)
        for (int i = 0; i < W; i += 4) { int v = y[j * W + i]; hist[v]++; sum += v; sq += v * v; n++; }
    for (int j = 0; j < H / 2; j += 4)
        for (int i = 0; i < W; i += 8) {
            int v = c[j * W + i], u = c[j * W + i + 1];
            vs += v; us += u; cs += (v - 128) * (v - 128) + (u - 128) * (u - 128); nc++;
        }
    /* last rows still holding the 0xA5 fill = plane not fully written */
    int a5 = 0;
    for (int i = 0; i < W; i++) a5 += y[(H - 1) * W + i] == 0xA5;
    if (a5 > W * 9 / 10) unw |= 1;
    a5 = 0;
    for (int i = 0; i < W; i++) a5 += c[(H / 2 - 1) * W + i] == 0xA5;
    if (a5 > W * 9 / 10) unw |= 2;
    s->ymean = sum / n; s->ysd = sqrt(sq / n - s->ymean * s->ymean);
    s->vmean = vs / nc; s->umean = us / nc; s->csd = sqrt(cs / nc / 2);
    s->ymin = 255; s->ymax = 0; s->levels = 0;
    for (int v = 0; v < 256; v++) if (hist[v]) { s->levels++; if (v < s->ymin) s->ymin = v; if (v > s->ymax) s->ymax = v; }
    s->unwritten = unw;
}

int main(int argc, char **argv)
{
    int nframes = argc > 1 ? atoi(argv[1]) : 90;
    if (argc > 2 && sscanf(argv[2], "%dx%d", &W, &H) != 2) return 2;
    if (argc > 3) g_modules = (uint32_t)strtoul(argv[3], NULL, 16);
    if (argc > 4) front_vfe_cfg = atoi(argv[4]);
    msmcam_log = logf_;
    logf_("cam_front M4: %d frames, %dx%d NV21, modules %#x, VFE_CFG %d", nframes, W, H, g_modules, front_vfe_cfg);
    if (!front_size_ok(W, H)) { logf_("size unsupported"); return 2; }
    int holder = msmcam_node_held_by_other(MSMCAM_SERVER_NODE);
    if (holder) { logf_("ABORT: %s held by pid %d (stop the camera daemon)", MSMCAM_SERVER_NODE, holder); return 2; }
    msmcam_find_subdev_revisions();
    int ion = open("/dev/ion", O_RDONLY);
    msmcam_srv = open(MSMCAM_SERVER_NODE, O_RDWR | O_NONBLOCK);
    if (ion < 0 || msmcam_srv < 0) { logf_("open ion/server: %s", strerror(errno)); return 1; }
    struct v4l2_event_subscription sub = { .type = V4L2_EVENT_ALL };
    if (ioctl(msmcam_srv, VIDIOC_SUBSCRIBE_EVENT, &sub) < 0) { logf_("subscribe: %s", strerror(errno)); return 1; }
    pthread_t th;
    pthread_create(&th, NULL, server_thread, NULL);

    int fails = 0, got = 0, vprev = -1;
    struct ionbuf y[NBUF], c[NBUF];
    memset(y, 0, sizeof y); memset(c, 0, sizeof c);
    for (int i = 0; i < NBUF; i++) y[i].fd = c[i].fd = -1;
    double t0 = now_s();
    int vctl = open(FRONT_CAM_NODE, O_RDWR);
    if (vctl < 0) { logf_("open %s: %s", FRONT_CAM_NODE, strerror(errno)); fails++; goto done; }
    logf_("sensor powered (%.2f s)", now_s() - t0);
    if (msmcam_cfg < 0 || msmcam_hw_init()) { logf_("hw init failed"); fails++; goto close_ctl; }
    vprev = open(FRONT_CAM_NODE, O_RDWR | O_NONBLOCK);
    struct v4l2_streamparm sp;
    memset(&sp, 0, sizeof sp);
    sp.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    sp.parm.capture.extendedmode = MSM_V4L2_EXT_CAPTURE_MODE_PREVIEW;
    if (vprev < 0 || ioctl(vprev, VIDIOC_S_PARM, &sp) < 0) { logf_("preview instance: %s", strerror(errno)); fails++; goto release; }
    struct v4l2_format f;
    memset(&f, 0, sizeof f);
    f.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    f.fmt.pix_mp.width = W; f.fmt.pix_mp.height = H;
    f.fmt.pix_mp.pixelformat = V4L2_PIX_FMT_NV21;
    f.fmt.pix_mp.num_planes = 2;
    f.fmt.pix_mp.plane_fmt[0].sizeimage = W * H; f.fmt.pix_mp.plane_fmt[0].bytesperline = W;
    f.fmt.pix_mp.plane_fmt[1].sizeimage = W * H / 2; f.fmt.pix_mp.plane_fmt[1].bytesperline = W;
    if (ioctl(vprev, VIDIOC_S_FMT, &f) < 0) { logf_("S_FMT: %s", strerror(errno)); fails++; goto release; }
    struct v4l2_requestbuffers rb = { .count = NBUF, .type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE, .memory = V4L2_MEMORY_USERPTR };
    if (ioctl(vprev, VIDIOC_REQBUFS, &rb) < 0) { logf_("REQBUFS: %s", strerror(errno)); fails++; goto release; }
    for (int i = 0; i < NBUF; i++)
        if (ion_get(ion, ALIGN4K(W * H), &y[i]) || ion_get(ion, ALIGN4K(W * H / 2), &c[i]) || qbuf(vprev, &y[i], &c[i], i)) {
            fails++; goto free_bufs;
        }
    enum v4l2_buf_type bt = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    t0 = now_s();
    if (ioctl(vprev, VIDIOC_STREAMON, &bt) < 0 || !g_stream_ok) {
        logf_("STREAMON: %s (server ok %d)", strerror(errno), g_stream_ok); fails++; goto stream_off;
    }
    logf_("streaming (%.2f s)", now_s() - t0);

    struct f3a_state s3;
    f3a_init(&s3, 0, 50);
    double tfirst = 0, tlast = 0;
    unsigned last_seq = 0, gaps = 0, napplied = 0;
    double t3a = 0;
    struct fstats fs = { 0 };
    while (got < nframes) {
        struct v4l2_plane pl[2];
        struct v4l2_buffer b;
        memset(pl, 0, sizeof pl); memset(&b, 0, sizeof b);
        b.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE; b.memory = V4L2_MEMORY_USERPTR;
        b.m.planes = pl; b.length = 2;
        double tw = now_s();
        int rc;
        while ((rc = ioctl(vprev, VIDIOC_DQBUF, &b)) < 0 && errno == EAGAIN && now_s() - tw < 3.0) usleep(2000);
        if (rc < 0) { logf_("DQBUF after %d frames: %s", got, strerror(errno)); fails++; break; }
        double t = now_s();
        if (!got) tfirst = t;
        tlast = t;
        got++;
        if (last_seq && b.sequence > last_seq + 1) gaps += b.sequence - last_seq - 1;
        last_seq = b.sequence;
        stats(y[b.index].p, c[b.index].p, &fs);
        struct f3a_out o;
        double ta = now_s();
        int upd = f3a_frame(&s3, y[b.index].p, c[b.index].p, W, H, W, &o);
        t3a += now_s() - ta;
        if (upd) {
            if (o.exp_changed) front_set_exposure(o.gain_reg, o.lines);
            if (o.wb_changed) { front_set_wb(o.wb_q7[0], o.wb_q7[1], o.wb_q7[2]); front_set_ccm(s3.ccm); }
            napplied++;
        }
        if (got <= 3 || got % 15 == 0 || fs.unwritten)
            logf_("frame %3d seq %u: Y mean %.1f sd %.1f [%d..%d] levels %d | V %.1f U %.1f csd %.1f%s | AE idx %d gain %.2f "
                  "lines %u luma %.1f lux %.0f | AWB %.3f %.3f %.3f %.0fK",
                  got, b.sequence, fs.ymean, fs.ysd, fs.ymin, fs.ymax, fs.levels, fs.vmean, fs.umean, fs.csd,
                  fs.unwritten ? " UNWRITTEN" : "", s3.idx, s3.applied.gain, s3.applied.lines, s3.luma, s3.lux,
                  s3.wb[0], s3.wb[1], s3.wb[2], s3.cct);
        if (fs.unwritten) fails++;
        memset(y[b.index].p + (size_t)(H - 1) * W, 0xA5, W);
        memset(c[b.index].p + (size_t)(H / 2 - 1) * W, 0xA5, W);
        if (qbuf(vprev, &y[b.index], &c[b.index], b.index)) { fails++; break; }
    }
    if (got > 1)
        logf_("%d frames, %.2f fps, %u sequence gaps, %u 3A updates (3A %.1f ms/frame); final Y sd %.1f levels %d, "
              "AE settled %d", got, (got - 1) / (tlast - tfirst), gaps, napplied, 1000 * t3a / got, fs.ysd, fs.levels,
              s3.settled);
    if (got < nframes || fs.levels < 16 || fs.ysd < 1.0) { logf_("FAIL: too few frames or a flat image"); fails++; }
stream_off:
    if (ioctl(vprev, VIDIOC_STREAMOFF, &bt) < 0) logf_("STREAMOFF: %s", strerror(errno));
free_bufs:
    rb.count = 0;
    ioctl(vprev, VIDIOC_REQBUFS, &rb);
    for (int i = 0; i < NBUF; i++) { ion_put(&y[i]); ion_put(&c[i]); }
release:
    if (vprev >= 0) close(vprev);
    msmcam_hw_release();
close_ctl:
    t0 = now_s();
    close(vctl);
    logf_("closed (%.2f s)", now_s() - t0);
done:
    usleep(300 * 1000);
    g_stop = 1;
    pthread_join(th, NULL);
    close(msmcam_srv);
    close(ion);
    logf_("summary: %s, config errors %d, reply errors %d", fails ? "FAIL" : "PASS", msmcam_cfg_errs, g_reply_errs);
    return fails ? 1 : 0;
}
