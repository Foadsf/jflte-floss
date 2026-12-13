/*
 * cam_rdi.c - FLOSS camera milestone M1 for GT-I9505 (jflte).
 *
 * Streams the rear camera (Fujitsu M10MO ISP, "jc") through the APQ8064
 * VFE 3.2 RDI path into ION buffers, with no proprietary code: this one
 * process is both the msm_camera "server" (in place of mm-qcamera-daemon)
 * and the client (in place of the vendor HAL).
 *
 * Data path (GPL kernel msm-jf, vfe/msm_vfe32.c
 * vfe32_process_output_path_irq_rdi0_and_rdi1, "SOC sensor with Y on RDI0 &
 * CB on RDI1"): the ISP sends user CSI data types 0x30 (Y, CID 0) and 0x31
 * (CbCr, CID 1); ISPIF routes them to RDI0/RDI1; write masters 2 and 3 store
 * them into plane 0 / plane 1 of one NV21 buffer of the preview instance.
 *
 * Register-level values (AXI write-master table, CSI lane/settle values) come
 * from M1_RDI_RECIPE.md: black-box traces of the values the stock daemon
 * passed to the kernel. The RDI2 stream (CID 4, data type 0x32) is not used.
 *
 * Gate (FLOSS_CAMERA_PLAN.md M1): per cycle, frames of the configured size are
 * delivered (canary bytes prove every row of both planes was written and
 * nothing past them), pixel statistics are non-constant, and consecutive
 * frames differ; repeated over N open/stream/close cycles. Only statistics
 * are computed; no image data is stored or printed.
 *
 * Safety: same firmware preconditions as cam_probe (no ISP reflash path can
 * run); instance handles are validated before they reach the kernel (a bad
 * handle hits BUG_ON in msm_mctl_buf.c); the flash LED is never touched.
 *
 * Usage: cam_rdi [--external [--capture OUT.jpg] [--native M:A:V1:V2]...] [cycles] [frames]
 *        cam_rdi --selftest
 * SPDX-License-Identifier: GPL-2.0-only
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <media/msm_camera.h>
#include <media/msm_isp.h>

#include "msmcam_hw.h"

/* ---- legacy (kernel 3.4 msm) ION ABI; bionic ships the new one ---------- */
struct ion3_alloc { size_t len, align; unsigned int heap_mask, flags; void *handle; };
struct ion3_fd { void *handle; int fd; };
struct ion3_handle { void *handle; };
#define ION3_IOC_ALLOC _IOWR('I', 0, struct ion3_alloc)
#define ION3_IOC_FREE _IOWR('I', 1, struct ion3_handle)
#define ION3_IOC_SHARE _IOWR('I', 4, struct ion3_fd)
#define ION3_IOMMU_HEAP_ID 25

#define SERVER_NODE "/dev/video100"
#define CAM_NODE "/dev/video0"
#define PAYLOAD_MAX 8192
#define W 1440
#define H 1080
#define Y_SIZE (W * H)
#define C_SIZE (W * H / 2)
#define ALIGN4K(x) (((x) + 4095) & ~4095u)
#define NBUF 6
#define CANARY 0xA5

static volatile int g_stop;
static int g_stream_ok, g_reply_errs;
static int g_nnat, g_nat[8][4];   /* --native MODE:ADDR:V1:V2 (repeatable), sent via daemon S_CTRL */
static int g_external;   /* --external: floss_camd is the server */
static const char *g_capture;   /* --capture OUT.jpg (with --external): RDI2 instance + one jc snapshot */
static int g_capture_at = 30;   /* preview frame at which the snapshot is triggered */
static int g_rdi2_frames;

static double now_s(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

static void logf_(const char *fmt, ...)
{
    va_list ap;
    printf("[%9.3f] ", now_s());
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    printf("\n");
    fflush(stdout);
}

/* ---- server thread ---------------------------------------------------- */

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
        if (ioctl(msmcam_srv, MSM_CAM_V4L2_IOCTL_GET_EVENT_PAYLOAD, &io) < 0) {
            logf_("server: GET_EVENT_PAYLOAD: %s", strerror(errno));
            continue;
        }
        struct msm_ctrl_cmd c = ie.isp_data.ctrl;
        int status = 1, reply_len = 0;
        switch (c.type) {
        case MSM_V4L2_OPEN: {
            char node[96];
            snprintf(node, sizeof node, "/dev/msm_camera/%s", payload);
            msmcam_cfg = open(node, O_RDWR);
            logf_("server: OPEN -> %s %s", node, msmcam_cfg >= 0 ? "ok" : strerror(errno));
            if (msmcam_cfg < 0) status = 0;
            break;
        }
        case MSM_V4L2_CLOSE:
            logf_("server: CLOSE");
            if (msmcam_cfg >= 0) { close(msmcam_cfg); msmcam_cfg = -1; }
            break;
        case MSM_V4L2_VID_CAP_TYPE: {
            struct img_plane_info *pi = (struct img_plane_info *)payload;
            logf_("server: VID_CAP_TYPE %ux%u fmt %.4s type %u mode %u planes %u handle %#x",
                  pi->width, pi->height, (char *)&pi->pixelformat, pi->buffer_type,
                  pi->ext_mode, pi->num_planes, pi->inst_handle);
            if (pi->width != W || pi->height != H || pi->num_planes != 2 || !msmcam_handle_ok(pi->inst_handle)) {
                status = 0;
                break;
            }
            msmcam_handle = pi->inst_handle;
            pi->plane[0].plane_id = 0; pi->plane[0].offset = 0; pi->plane[0].size = Y_SIZE;
            pi->plane[1].plane_id = 1; pi->plane[1].offset = 0; pi->plane[1].size = C_SIZE;
            pi->sp_y_offset = 0;
            reply_len = sizeof *pi;
            break;
        }
        case MSM_V4L2_STREAM_ON:
            logf_("server: STREAM_ON stream_type %u", c.stream_type);
            g_stream_ok = msmcam_hw_stream_on() == 0;
            status = g_stream_ok;
            break;
        case MSM_V4L2_STREAM_OFF:
            logf_("server: STREAM_OFF stream_type %u", c.stream_type);
            msmcam_hw_stream_off();
            break;
        default:
            logf_("server: cmd type %u (len %u) acknowledged without action", c.type, c.length);
            break;
        }
        c.status = status;
        c.length = reply_len;
        c.value = reply_len ? payload : NULL;
        io.len = sizeof c;
        io.ioctl_ptr = &c;
        if (ioctl(msmcam_srv, MSM_CAM_V4L2_IOCTL_CTRL_CMD_DONE, &io) < 0) {
            g_reply_errs++;
            logf_("server: CTRL_CMD_DONE: %s", strerror(errno));
        }
    }
    return NULL;
}

/* ---- buffers ----------------------------------------------------------- */

struct ionbuf { int ion_fd; void *h; int fd; size_t len; uint8_t *p; };
struct frame { struct ionbuf y, c; };

static int ion_get(int ion, size_t len, struct ionbuf *b)
{
    struct ion3_alloc a = { .len = len, .align = 4096, .heap_mask = 1u << ION3_IOMMU_HEAP_ID, .flags = 0 };
    memset(b, 0, sizeof *b);
    b->fd = -1;
    if (ioctl(ion, ION3_IOC_ALLOC, &a) < 0) { logf_("ION alloc %zu: %s", len, strerror(errno)); return -1; }
    struct ion3_fd f = { .handle = a.handle };
    if (ioctl(ion, ION3_IOC_SHARE, &f) < 0) { logf_("ION share: %s", strerror(errno)); return -1; }
    b->h = a.handle; b->fd = f.fd; b->len = len; b->ion_fd = ion;
    b->p = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_SHARED, f.fd, 0);
    if (b->p == MAP_FAILED) { b->p = NULL; logf_("ION mmap: %s", strerror(errno)); return -1; }
    return 0;
}

static void ion_put(struct ionbuf *b)
{
    if (b->p) munmap(b->p, b->len);
    if (b->fd >= 0) close(b->fd);
    if (b->h) { struct ion3_handle hd = { b->h }; ioctl(b->ion_fd, ION3_IOC_FREE, &hd); }
    memset(b, 0, sizeof *b);
    b->fd = -1;
}

static int qbuf(int vfd, struct frame *fr, int idx)
{
    memset(fr->y.p, CANARY, fr->y.len);
    memset(fr->c.p, CANARY, fr->c.len);
    struct v4l2_plane pl[2];
    memset(pl, 0, sizeof pl);
    pl[0].m.userptr = (unsigned long)fr->y.fd; pl[0].length = Y_SIZE;
    pl[1].m.userptr = (unsigned long)fr->c.fd; pl[1].length = C_SIZE;
    struct v4l2_buffer b;
    memset(&b, 0, sizeof b);
    b.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    b.memory = V4L2_MEMORY_USERPTR;
    b.index = idx;
    b.m.planes = pl;
    b.length = 2;
    if (ioctl(vfd, VIDIOC_QBUF, &b) < 0) { logf_("QBUF %d: %s", idx, strerror(errno)); return -1; }
    return 0;
}

/* ---- statistics only ---------------------------------------------------- */

struct stats { double ymean, ysd, cmean_v, cmean_u, csd; int ymin, ymax, ylevels; double canary_lastrow_y, canary_lastrow_c; int pad_ok; };

static void frame_stats(const struct frame *fr, struct stats *s)
{
    uint32_t hist[256] = { 0 };
    double sum = 0, sq = 0;
    for (int r = 0; r < H; r += 2)
        for (int x = 0; x < W; x += 2) { uint8_t v = fr->y.p[r * W + x]; hist[v]++; sum += v; sq += (double)v * v; }
    double n = (H / 2) * (W / 2);
    s->ymean = sum / n;
    s->ysd = sqrt(sq / n - s->ymean * s->ymean);
    s->ymin = 255; s->ymax = 0; s->ylevels = 0;
    for (int i = 0; i < 256; i++) if (hist[i]) { s->ylevels++; if (i < s->ymin) s->ymin = i; if (i > s->ymax) s->ymax = i; }
    double sv = 0, su = 0, sc = 0; int nc = 0;
    for (int r = 0; r < H / 2; r += 2)
        for (int x = 0; x < W; x += 4) { uint8_t v = fr->c.p[r * W + x], u = fr->c.p[r * W + x + 1]; sv += v; su += u; sc += (v - 128.0) * (v - 128.0); nc++; }
    s->cmean_v = sv / nc; s->cmean_u = su / nc; s->csd = sqrt(sc / nc);
    int cy = 0, cc = 0;
    for (int x = 0; x < W; x++) { cy += fr->y.p[(H - 1) * W + x] == CANARY; cc += fr->c.p[(H / 2 - 1) * W + x] == CANARY; }
    s->canary_lastrow_y = (double)cy / W; s->canary_lastrow_c = (double)cc / W;
    s->pad_ok = 1;
    for (size_t i = Y_SIZE; i < fr->y.len; i++) if (fr->y.p[i] != CANARY) { s->pad_ok = 0; break; }
    for (size_t i = C_SIZE; i < fr->c.len && s->pad_ok; i++) if (fr->c.p[i] != CANARY) { s->pad_ok = 0; break; }
}

static double frame_diff(const uint8_t *a, const uint8_t *b)
{
    double d = 0; int n = 0;
    for (int i = 0; i < Y_SIZE; i += 97) { d += abs((int)a[i] - (int)b[i]); n++; }
    return d / n;
}

/* M1 per-frame gate: real image content, every row of both planes written,
 * nothing written past the planes. */
static int frame_bad(const struct stats *s)
{
    return s->ysd < 1.0 || s->ylevels < 16 || s->canary_lastrow_y > 0.5 || s->canary_lastrow_c > 0.5 || !s->pad_ok;
}

/* Negative controls for the gate on synthetic buffers (no hardware). */
static int selftest(void)
{
    struct frame f;
    size_t ly = ALIGN4K(Y_SIZE), lc = ALIGN4K(C_SIZE);
    f.y.p = malloc(ly); f.y.len = ly; f.c.p = malloc(lc); f.c.len = lc;
    struct { const char *name; int expect_bad; } t[] = {
        { "never written (all canary)", 1 }, { "constant grey", 1 }, { "last Y row missing", 1 },
        { "last CbCr row missing", 1 }, { "write past Y plane", 1 }, { "gradient + noise (good)", 0 },
    };
    int wrong = 0;
    for (unsigned k = 0; k < sizeof t / sizeof t[0]; k++) {
        memset(f.y.p, CANARY, ly); memset(f.c.p, CANARY, lc);
        if (k > 0) {
            uint32_t seed = 12345;
            for (int i = 0; i < Y_SIZE; i++) {
                seed = seed * 1103515245u + 12345u;
                f.y.p[i] = k == 1 ? 128 : (uint8_t)((i % W) * 200 / W + ((seed >> 16) & 15));
            }
            for (int i = 0; i < C_SIZE; i++) f.c.p[i] = k == 1 ? 128 : (uint8_t)(120 + (i & 7));
        }
        if (k == 2) memset(f.y.p + (H - 1) * W, CANARY, W);
        if (k == 3) memset(f.c.p + (H / 2 - 1) * W, CANARY, W);
        if (k == 4) f.y.p[Y_SIZE + 100] = 0;
        struct stats s;
        frame_stats(&f, &s);
        int bad = frame_bad(&s);
        logf_("selftest %-28s -> %s (expected %s)", t[k].name, bad ? "REJECT" : "accept", t[k].expect_bad ? "REJECT" : "accept");
        wrong += bad != t[k].expect_bad;
    }
    free(f.y.p); free(f.c.p);
    logf_("selftest: %s", wrong ? "GATE BROKEN" : "gate rejects all bad cases, accepts good");
    return wrong ? 1 : 0;
}

/* ---- one open/stream/close cycle --------------------------------------- */

/* ---- M3: RDI2 capture instance ------------------------------------------ */

#define NCAP 4   /* ping + pong at AXI config, one diverted to the server, one spare */
static int cap_open(int ion, struct ionbuf *cb, int *vcap_out)
{
    int vcap = open(CAM_NODE, O_RDWR | O_NONBLOCK);
    if (vcap < 0) { logf_("capture: open: %s", strerror(errno)); return -1; }
    *vcap_out = vcap;
    struct v4l2_streamparm sp;
    memset(&sp, 0, sizeof sp);
    sp.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    sp.parm.capture.extendedmode = MSM_V4L2_EXT_CAPTURE_MODE_RDI2;
    if (ioctl(vcap, VIDIOC_S_PARM, &sp) < 0) { logf_("capture: S_PARM: %s", strerror(errno)); return -1; }
    uint32_t h = 0;
    struct msm_camera_v4l2_ioctl_t gio = { .id = MSM_V4L2_PID_INST_HANDLE, .len = sizeof h, .ioctl_ptr = &h };
    if (ioctl(vcap, MSM_CAM_V4L2_IOCTL_PRIVATE_G_CTRL, &gio) < 0 || !msmcam_handle_rdi2_ok(h)) {
        logf_("capture: instance handle %#x not usable", h); return -1;
    }
    logf_("capture: RDI2 instance handle %#x", h);
    struct v4l2_format f;
    memset(&f, 0, sizeof f);
    f.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    f.fmt.pix_mp.width = MSMCAM_RDI2_W; f.fmt.pix_mp.height = MSMCAM_RDI2_H;
    f.fmt.pix_mp.pixelformat = V4L2_PIX_FMT_YUYV;
    f.fmt.pix_mp.num_planes = 1;
    f.fmt.pix_mp.plane_fmt[0].sizeimage = MSMCAM_RDI2_SIZE; f.fmt.pix_mp.plane_fmt[0].bytesperline = MSMCAM_RDI2_W;
    if (ioctl(vcap, VIDIOC_S_FMT, &f) < 0) { logf_("capture: S_FMT: %s", strerror(errno)); return -1; }
    struct v4l2_requestbuffers rb = { .count = NCAP, .type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE, .memory = V4L2_MEMORY_USERPTR };
    if (ioctl(vcap, VIDIOC_REQBUFS, &rb) < 0 || rb.count != NCAP) { logf_("capture: REQBUFS: %s", strerror(errno)); return -1; }
    for (int i = 0; i < NCAP; i++) {
        if (ion_get(ion, ALIGN4K(MSMCAM_RDI2_SIZE), &cb[i])) return -1;
        memset(cb[i].p, CANARY, cb[i].len);
        struct v4l2_plane pl = { .length = MSMCAM_RDI2_SIZE };
        pl.m.userptr = (unsigned long)cb[i].fd;
        struct v4l2_buffer b;
        memset(&b, 0, sizeof b);
        b.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE; b.memory = V4L2_MEMORY_USERPTR;
        b.index = i; b.m.planes = &pl; b.length = 1;
        if (ioctl(vcap, VIDIOC_QBUF, &b) < 0) { logf_("capture: QBUF: %s", strerror(errno)); return -1; }
    }
    enum v4l2_buf_type bt = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    if (ioctl(vcap, VIDIOC_STREAMON, &bt) < 0) { logf_("capture: STREAMON: %s", strerror(errno)); return -1; }
    return 0;
}

/* end of the written part of a canary-filled buffer: word reads, page stride
 * first (uncached ION memory is slow byte by byte) */
static size_t written_extent(const uint8_t *p, size_t len)
{
    const uint32_t C4 = 0x01010101u * CANARY;
    size_t pg = len & ~(size_t)4095;
    while (pg > 0) {   /* last page whose first 64 bytes are not all canary */
        const uint32_t *w = (const uint32_t *)(p + pg - 4096);
        int all = 1;
        for (int k = 0; k < 16; k++) if (w[k] != C4) { all = 0; break; }
        if (!all) break;
        pg -= 4096;
    }
    size_t end = pg + 4096 < len ? pg + 4096 : len;   /* data may spill into the next page */
    while (end > 0 && (end & 3)) { if (p[end - 1] != CANARY) return end; end--; }
    const uint32_t *w = (const uint32_t *)p;
    while (end >= 4 && w[end / 4 - 1] == C4) end -= 4;
    while (end > 0 && p[end - 1] == CANARY) end--;
    return end;
}

/* statistics on the RDI2 frame; the JPEG (if any) goes to g_capture only */
static int cap_analyse(const uint8_t *p, size_t len, uint32_t bytesused)
{
    size_t written = written_extent(p, len);
    size_t soi = (size_t)-1, eoi = (size_t)-1;
    for (size_t i = 0; i + 2 < written; i++)
        if (p[i] == 0xFF && p[i + 1] == 0xD8 && p[i + 2] == 0xFF) { soi = i; break; }
    if (soi != (size_t)-1)
        for (size_t i = soi + 2; i + 1 < written; i++)
            if (p[i] == 0xFF && p[i + 1] == 0xD9) eoi = i + 2;   /* last EOI */
    logf_("capture: bytesused %u, written extent %zu bytes (%.1f lines), SOI at %zd, last EOI at %zd",
          bytesused, written, written / (double)MSMCAM_RDI2_W, soi == (size_t)-1 ? -1 : (ssize_t)soi,
          eoi == (size_t)-1 ? -1 : (ssize_t)eoi);
    char hx[3 * 16 + 1] = "";
    for (int i = 0; i < 16 && (size_t)i < written; i++) sprintf(hx + 3 * i, "%02x ", p[i]);
    logf_("capture: first 16 bytes: %s", hx);
    if (soi == (size_t)-1 || eoi == (size_t)-1) return -1;
    FILE *o = fopen(g_capture, "wb");
    if (!o) { logf_("capture: %s: %s", g_capture, strerror(errno)); return -1; }
    fwrite(p + soi, 1, eoi - soi, o);
    fclose(o);
    logf_("capture: JPEG %zu bytes -> %s", eoi - soi, g_capture);
    return 0;
}

static int run_cycle(int cyc, int nframes, int ion)
{
    int fails = 0, got = 0, vctl = -1, vprev = -1, vcap = -1, cap_done = 0, after_cap = 0;
    struct ionbuf cb[NCAP];
    memset(cb, 0, sizeof cb);
    for (int i = 0; i < NCAP; i++) cb[i].fd = -1;
    double tcap = 0;
    struct frame fr[NBUF];
    uint8_t *prev_y = malloc(Y_SIZE);
    int have_prev = 0;
    double maxdiff = 0, t0;
    memset(fr, 0, sizeof fr);
    for (int i = 0; i < NBUF; i++) fr[i].y.fd = fr[i].c.fd = -1;
    msmcam_cfg_errs = 0; g_stream_ok = 0; msmcam_handle = 0;

    t0 = now_s();
    vctl = open(CAM_NODE, O_RDWR);
    if (vctl < 0) { logf_("cycle %d: open control: %s", cyc, strerror(errno)); return 1; }
    logf_("cycle %d: ISP powered (%.2f s)", cyc, now_s() - t0);
    if (!g_external) {
        if (msmcam_cfg < 0) { logf_("cycle %d: no config node", cyc); fails++; goto out; }
        msmcam_native(EXT_CAM_SET_PREVIEW_SIZE, 0, W, H);
        msmcam_native(EXT_CAM_SET_CAPTURE_SIZE, 0, 4128, 3096);
        if (msmcam_hw_init()) { fails++; goto release; }
    }

    vprev = open(CAM_NODE, O_RDWR | O_NONBLOCK);
    if (vprev < 0) { logf_("open preview: %s", strerror(errno)); fails++; goto release; }
    struct v4l2_streamparm sp;
    memset(&sp, 0, sizeof sp);
    sp.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    sp.parm.capture.extendedmode = MSM_V4L2_EXT_CAPTURE_MODE_PREVIEW;
    if (ioctl(vprev, VIDIOC_S_PARM, &sp) < 0) { logf_("S_PARM: %s", strerror(errno)); fails++; goto close_prev; }
    uint32_t h = 0;
    struct msm_camera_v4l2_ioctl_t gio = { .id = MSM_V4L2_PID_INST_HANDLE, .len = sizeof h, .ioctl_ptr = &h };
    if (ioctl(vprev, MSM_CAM_V4L2_IOCTL_PRIVATE_G_CTRL, &gio) < 0 || !msmcam_handle_ok(h)) {
        logf_("instance handle %#x not usable (%s)", h, strerror(errno)); fails++; goto close_prev;
    }
    logf_("cycle %d: preview instance handle %#x", cyc, h);
    for (int i = 0; g_external && i < g_nnat; i++) {
        struct v4l2_control vc = { .id = MSMCAM_CID_NATIVE | (uint32_t)g_nat[i][1] << 8 | (uint32_t)g_nat[i][0],
                                   .value = g_nat[i][2] << 16 | g_nat[i][3] };
        int rc = ioctl(vprev, VIDIOC_S_CTRL, &vc);
        logf_("cycle %d: S_CTRL native %d:%d:%d:%d -> %d %s", cyc, g_nat[i][0], g_nat[i][1], g_nat[i][2], g_nat[i][3], rc,
              rc < 0 ? strerror(errno) : "");
    }

    struct v4l2_format f;
    memset(&f, 0, sizeof f);
    f.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    f.fmt.pix_mp.width = W; f.fmt.pix_mp.height = H;
    f.fmt.pix_mp.pixelformat = V4L2_PIX_FMT_NV21;
    f.fmt.pix_mp.num_planes = 2;
    f.fmt.pix_mp.plane_fmt[0].sizeimage = Y_SIZE; f.fmt.pix_mp.plane_fmt[0].bytesperline = W;
    f.fmt.pix_mp.plane_fmt[1].sizeimage = C_SIZE; f.fmt.pix_mp.plane_fmt[1].bytesperline = W;
    if (ioctl(vprev, VIDIOC_S_FMT, &f) < 0) { logf_("S_FMT: %s", strerror(errno)); fails++; goto close_prev; }
    if (!g_external && msmcam_handle != h) { logf_("handle mismatch: S_FMT %#x vs G_CTRL %#x", msmcam_handle, h); fails++; goto close_prev; }

    struct v4l2_requestbuffers rb = { .count = NBUF, .type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE, .memory = V4L2_MEMORY_USERPTR };
    if (ioctl(vprev, VIDIOC_REQBUFS, &rb) < 0 || rb.count != NBUF) { logf_("REQBUFS: %s (%u)", strerror(errno), rb.count); fails++; goto close_prev; }
    for (int i = 0; i < NBUF; i++) {
        if (ion_get(ion, ALIGN4K(Y_SIZE), &fr[i].y) || ion_get(ion, ALIGN4K(C_SIZE), &fr[i].c) || qbuf(vprev, &fr[i], i)) {
            fails++; goto free_bufs;
        }
    }
    if (g_capture && cap_open(ion, cb, &vcap)) { fails++; goto free_bufs; }
    enum v4l2_buf_type bt = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    t0 = now_s();
    if (ioctl(vprev, VIDIOC_STREAMON, &bt) < 0 || (!g_external && !g_stream_ok)) {
        logf_("STREAMON: %s (server ok %d)", strerror(errno), g_stream_ok); fails++; goto stream_off;
    }
    logf_("cycle %d: streaming (%.2f s)", cyc, now_s() - t0);

    double tfirst = 0, tlast = 0;
    while (got < nframes) {
        struct v4l2_plane pl[2];
        struct v4l2_buffer b;
        memset(pl, 0, sizeof pl);
        memset(&b, 0, sizeof b);
        b.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE; b.memory = V4L2_MEMORY_USERPTR;
        b.m.planes = pl; b.length = 2;
        double tw = now_s();
        int rc;
        while ((rc = ioctl(vprev, VIDIOC_DQBUF, &b)) < 0 && errno == EAGAIN && now_s() - tw < 3.0) usleep(2000);
        if (rc < 0) { logf_("cycle %d: DQBUF after %d frames: %s", cyc, got, strerror(errno)); fails++; break; }
        double t = now_s();
        if (!got) tfirst = t;
        tlast = t;
        got++;
        struct frame *cur = &fr[b.index];
        struct stats s;
        frame_stats(cur, &s);
        double d = have_prev ? frame_diff(prev_y, cur->y.p) : 0;
        if (d > maxdiff) maxdiff = d;
        int bad = frame_bad(&s);
        if (got <= 3 || got == nframes || bad)
            logf_("cycle %d frame %d idx %u seq %u: Y mean %.1f sd %.1f min %d max %d levels %d | V %.1f U %.1f csd %.1f | "
                  "canary last row Y %.2f C %.2f pad %s | diff %.2f%s",
                  cyc, got, b.index, b.sequence, s.ymean, s.ysd, s.ymin, s.ymax, s.ylevels, s.cmean_v, s.cmean_u, s.csd,
                  s.canary_lastrow_y, s.canary_lastrow_c, s.pad_ok ? "intact" : "OVERWRITTEN", d, bad ? "  <-- FAIL" : "");
        if (bad) fails++;
        memcpy(prev_y, cur->y.p, Y_SIZE);
        have_prev = 1;
        if (qbuf(vprev, cur, b.index)) { fails++; break; }
        if (vcap >= 0 && got == g_capture_at && !tcap) {
            struct v4l2_control vc = { .id = MSMCAM_CID_NATIVE | EXT_CAM_SNAPSHOT_MODE, .value = 0 };
            int rc = ioctl(vprev, VIDIOC_S_CTRL, &vc);
            tcap = now_s();
            logf_("cycle %d: snapshot requested at preview frame %d: %s", cyc, got, rc < 0 ? strerror(errno) : "ok");
            if (rc < 0) { fails++; break; }
        }
        while (vcap >= 0 && cap_done <= 0) {   /* drain RDI2 every preview frame */
            struct v4l2_plane cp;
            struct v4l2_buffer cb2;
            memset(&cp, 0, sizeof cp); memset(&cb2, 0, sizeof cb2);
            cb2.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE; cb2.memory = V4L2_MEMORY_USERPTR;
            cb2.m.planes = &cp; cb2.length = 1;
            if (ioctl(vcap, VIDIOC_DQBUF, &cb2) < 0) {
                if (errno != EAGAIN) { logf_("cycle %d: RDI2 DQBUF: %s", cyc, strerror(errno)); fails++; cap_done = -1; }
                break;
            }
            g_rdi2_frames++;
            if (cb2.index >= NCAP) { fails++; cap_done = -1; break; }
            struct ionbuf *ib = &cb[cb2.index];
            size_t w = written_extent(ib->p, ib->len);
            int soi = w > 2 && memmem(ib->p, w < 65536 ? w : 65536, "\xff\xd8\xff", 3) != NULL;
            if (g_rdi2_frames <= 3 || soi || tcap)
                logf_("cycle %d: RDI2 frame %d (seq %u, preview frame %d%s): written extent %zu bytes%s", cyc, g_rdi2_frames,
                      cb2.sequence, got, tcap ? ", after snapshot" : "", w, soi ? ", JPEG SOI in first 64 KiB" : "");
            if (soi && tcap) {
                cap_done = 1;
                logf_("cycle %d: capture frame %.2f s after the snapshot request", cyc, now_s() - tcap);
                if (cap_analyse(ib->p, ib->len, cp.bytesused)) fails++;
                break;
            }
            memset(ib->p, CANARY, w);
            struct v4l2_plane pl = { .length = MSMCAM_RDI2_SIZE };
            pl.m.userptr = (unsigned long)ib->fd;
            cb2.m.planes = &pl;
            if (ioctl(vcap, VIDIOC_QBUF, &cb2) < 0) { logf_("cycle %d: RDI2 QBUF: %s", cyc, strerror(errno)); fails++; cap_done = -1; break; }
        }
        if (tcap && !cap_done && now_s() - tcap > 8.0) { logf_("cycle %d: no capture frame within 8 s", cyc); fails++; cap_done = -1; }
        if (cap_done) after_cap++;
        if (cap_done && got >= nframes) break;
        if (tcap && !cap_done && got >= nframes) nframes++;   /* keep preview running until the capture arrives */
    }
    if (vcap >= 0) logf_("cycle %d: preview frames after capture: %d", cyc, after_cap);
    if (got > 1) logf_("cycle %d: %d frames, %.1f fps, max inter-frame Y diff %.2f", cyc, got, (got - 1) / (tlast - tfirst), maxdiff);
    if (got < nframes || maxdiff < 0.5) { if (maxdiff < 0.5 && got >= nframes) logf_("cycle %d: frames identical", cyc); fails++; }

stream_off:
    if (ioctl(vprev, VIDIOC_STREAMOFF, &bt) < 0) logf_("STREAMOFF: %s", strerror(errno));
    if (vcap >= 0) {
        if (ioctl(vcap, VIDIOC_STREAMOFF, &bt) < 0) logf_("capture STREAMOFF: %s", strerror(errno));
        struct v4l2_requestbuffers rb0 = { .count = 0, .type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE, .memory = V4L2_MEMORY_USERPTR };
        ioctl(vcap, VIDIOC_REQBUFS, &rb0);
    }
free_bufs:
    rb.count = 0;
    ioctl(vprev, VIDIOC_REQBUFS, &rb);
    for (int i = 0; i < NBUF; i++) { ion_put(&fr[i].y); ion_put(&fr[i].c); }
close_prev:
    if (vcap >= 0) close(vcap);
    for (int i = 0; i < NCAP; i++) if (cb[i].fd >= 0 || cb[i].p) ion_put(&cb[i]);
    close(vprev);
release:
    if (!g_external) msmcam_hw_release();
out:
    t0 = now_s();
    close(vctl);
    logf_("cycle %d: closed (%.2f s), cfg errors %d, %s", cyc, now_s() - t0, msmcam_cfg_errs, fails ? "FAIL" : "PASS");
    free(prev_y);
    return fails;
}

int main(int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "--selftest")) return selftest();
    if (argc > 1 && !strcmp(argv[1], "--external")) { g_external = 1; argc--; argv++; }
    if (g_external && argc > 2 && !strcmp(argv[1], "--capture")) { g_capture = argv[2]; argc -= 2; argv += 2; }
    while (argc > 2 && !strcmp(argv[1], "--native") && g_nnat < 8) {
        int *n = g_nat[g_nnat++];
        if (sscanf(argv[2], "%d:%d:%d:%d", &n[0], &n[1], &n[2], &n[3]) != 4) return 2;
        argc -= 2; argv += 2;
    }
    int cycles = argc > 1 ? atoi(argv[1]) : 1;
    int nframes = argc > 2 ? atoi(argv[2]) : 30;
    char fw[64] = "", fw2[64] = "";
    int failed_cycles = 0;
    logf_("cam_rdi M1: %d cycle(s) x %d frames, %dx%d NV21 via RDI0+RDI1", cycles, nframes, W, H);
    msmcam_log = logf_;
    if (!msmcam_firmware_safe(1, fw, sizeof fw)) return 2;
    int holder = msmcam_node_held_by_other(SERVER_NODE);
    if (!g_external && holder) { logf_("ABORT: %s held by pid %d", SERVER_NODE, holder); return 2; }
    if (g_external && holder <= 0) { logf_("ABORT: --external but no server holds %s", SERVER_NODE); return 2; }
    if (g_external) logf_("external server: pid %d", holder);
    else msmcam_find_subdev_revisions();
    int ion = open("/dev/ion", O_RDONLY);
    if (ion < 0) { logf_("open /dev/ion: %s", strerror(errno)); return 1; }
    pthread_t th;
    if (g_external) goto run;
    msmcam_srv = open(SERVER_NODE, O_RDWR | O_NONBLOCK);
    if (msmcam_srv < 0) { logf_("open %s: %s", SERVER_NODE, strerror(errno)); return 1; }
    struct v4l2_event_subscription sub = { .type = V4L2_EVENT_ALL };
    if (ioctl(msmcam_srv, VIDIOC_SUBSCRIBE_EVENT, &sub) < 0) { logf_("subscribe: %s", strerror(errno)); return 1; }
    pthread_create(&th, NULL, server_thread, NULL);
run:
    for (int c = 1; c <= cycles; c++) {
        if (run_cycle(c, nframes, ion)) failed_cycles++;
        usleep(500 * 1000);
    }
    g_stop = 1;
    if (!g_external) { pthread_join(th, NULL); close(msmcam_srv); }
    close(ion);
    msmcam_read_line("/sys/class/camera/rear/rear_camfw", fw2, sizeof fw2);
    logf_("summary: %d/%d cycles passed, reply errors %d, rear_camfw '%s' (%s)", cycles - failed_cycles, cycles,
          g_reply_errs, fw2, strcmp(fw, fw2) ? "CHANGED" : "unchanged");
    return (failed_cycles || g_reply_errs || strcmp(fw, fw2)) ? 1 : 0;
}
