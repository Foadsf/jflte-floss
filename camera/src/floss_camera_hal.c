/*
 * floss_camera_hal.c - FLOSS camera HAL1 module for GT-I9505 (jflte) rear
 * camera (Fujitsu M10MO "jc" ISP), loaded by the LineageOS CameraWrapper as
 * camera.vendor.msm8960.so. Works with floss_camd (the FLOSS msm_camera
 * server) instead of the proprietary mm-qcamera-daemon / libmmcamera stack.
 *
 * Scope: preview (1440x1080, 1920x1080 or 1280x720 NV21, copied into the preview window's gralloc
 * buffers), preview-frame callbacks, 3A controls the jc ISP exposes as native
 * commands (focus mode, AF trigger, WB, EV, antibanding, AE/AWB lock, fps),
 * and (M3) still capture: the ISP encodes the 4128x3096 JPEG itself and sends
 * it over CSI data type 0x32 into the RDI2 instance; this HAL adds the EXIF
 * block (orientation, make/model, time, size). No proprietary JPEG library.
 * Recording: in movie mode (recording-hint) the ISP streams the video size
 * itself; frames go to the recorder as NV12 data callbacks and the open
 * OMX encoder (venus) does H.264.
 * Front camera (id 1, Samsung s5k6b2yx raw Bayer, M4): floss_camd runs the
 * VFE pixel pipeline (msmcam_front.c); this HAL runs AE/AWB (floss_3a.c) on
 * every preview frame and sends exposure, WB gains and CCM back as
 * FRONT_CID_* controls. Front stills are the next processed frame, encoded by
 * the platform's Skia JPEG encoder (NDK AndroidBitmap_compress). Not yet:
 * zoom, flash.
 * Unsupported operations return INVALID_OPERATION instead of pretending.
 *
 * Kernel contract: GPL msm-jf video node (msm.c) and jc_v4l2.c; buffers are
 * vb2 USERPTR whose "pointer" is an ION dma-buf fd (msm_mctl_buf.c).
 * SPDX-License-Identifier: GPL-2.0-only
 */
#include <dlfcn.h>
#include <math.h>
#include <errno.h>
#include <fcntl.h>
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

#include <android/log.h>
#include <sys/system_properties.h>
#include <hardware/camera.h>
#include <hardware/gralloc.h>
#include <media/msm_camera.h>
#include <android/bitmap.h>
#include <android/data_space.h>

#include "floss_3a.h"
#include "msmcam_front.h"
#include "msmcam_hw.h"

#define TAG "floss_camhal"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, TAG, __VA_ARGS__)

#define NBUF 6
#define NREC 8                    /* recording buffers the encoder may hold */
#define NCB 4                     /* preview-callback buffers */
#define NCAP 4                    /* RDI2: ping + pong, one diverted to floss_camd, one spare */
#define CANARY 0xA5
#define ALIGN4K(x) (((x) + 4095) & ~4095u)
#ifndef INVALID_OPERATION
#define INVALID_OPERATION (-ENOSYS)
#endif

/* ---- legacy (kernel 3.4 msm) ION ABI; bionic ships the new one ---------- */
struct ion3_alloc { size_t len, align; unsigned int heap_mask, flags; void *handle; };
struct ion3_fd { void *handle; int fd; };
struct ion3_handle { void *handle; };
#define ION3_IOC_ALLOC _IOWR('I', 0, struct ion3_alloc)
#define ION3_IOC_FREE _IOWR('I', 1, struct ion3_handle)
#define ION3_IOC_SHARE _IOWR('I', 4, struct ion3_fd)
#define ION3_IOMMU_HEAP_ID 25

struct ionbuf { void *h; int fd; size_t len; uint8_t *p; };

/* ---- parameters: flat "key=value;..." store ----------------------------- */
#define NPARAM 96
struct params { int n; char *k[NPARAM], *v[NPARAM]; };

static const char *p_get(const struct params *p, const char *k)
{
    for (int i = 0; i < p->n; i++) if (!strcmp(p->k[i], k)) return p->v[i];
    return NULL;
}

static void p_set(struct params *p, const char *k, const char *v)
{
    for (int i = 0; i < p->n; i++)
        if (!strcmp(p->k[i], k)) { free(p->v[i]); p->v[i] = strdup(v); return; }
    if (p->n < NPARAM) { p->k[p->n] = strdup(k); p->v[p->n] = strdup(v); p->n++; }
}

static void p_free(struct params *p)
{
    for (int i = 0; i < p->n; i++) { free(p->k[i]); free(p->v[i]); }
    p->n = 0;
}

static void p_parse(struct params *p, const char *s)
{
    char *dup = strdup(s), *save = NULL;
    for (char *t = strtok_r(dup, ";", &save); t; t = strtok_r(NULL, ";", &save)) {
        char *eq = strchr(t, '=');
        if (!eq) continue;
        *eq = 0;
        p_set(p, t, eq + 1);
    }
    free(dup);
}

static char *p_flatten(const struct params *p)
{
    size_t len = 1;
    for (int i = 0; i < p->n; i++) len += strlen(p->k[i]) + strlen(p->v[i]) + 2;
    char *s = malloc(len), *o = s;
    for (int i = 0; i < p->n; i++) o += sprintf(o, "%s%s=%s", i ? ";" : "", p->k[i], p->v[i]);
    *o = 0;
    return s;
}

static int in_list(const char *list, const char *v)
{
    size_t n = strlen(v);
    for (const char *s = list; s && *s;) {
        const char *e = strchr(s, ',');
        size_t l = e ? (size_t)(e - s) : strlen(s);
        if (l == n && !strncmp(s, v, n)) return 1;
        s = e ? e + 1 : NULL;
    }
    return 0;
}

/* Values the hardware path really supports (jc native commands in
 * jc_v4l2.c sensor_native_control). Camera geometry from the stock HAL. */
static const char *defaults[][2] = {
    { "preview-size", "1440x1080" }, { "preview-size-values", "1920x1080,1440x1080,1280x720" },
    { "video-size", "1920x1080" }, { "video-size-values", "1920x1080,1280x720" },
    { "preview-format", "yuv420sp" }, { "preview-format-values", "yuv420sp" },
    { "preview-frame-rate", "30" }, { "preview-frame-rate-values", "15,24,30" },
    { "preview-fps-range", "4000,30000" },
    { "preview-fps-range-values", "(4000,30000),(15000,15000),(24000,24000),(30000,30000)" },
    { "picture-size", "4128x3096" }, { "picture-size-values", "4128x3096" },
    { "picture-format", "jpeg" }, { "picture-format-values", "jpeg" },
    { "jpeg-quality", "96" }, { "jpeg-thumbnail-width", "0" }, { "jpeg-thumbnail-height", "0" },
    { "jpeg-thumbnail-quality", "100" }, { "jpeg-thumbnail-size-values", "0x0" }, { "rotation", "0" },
    { "focus-mode", "continuous-picture" },
    { "focus-mode-values", "auto,infinity,macro,continuous-picture,continuous-video" },
    { "focus-distances", "0.10,1.20,Infinity" },
    { "focal-length", "4.2" }, { "horizontal-view-angle", "56.6" }, { "vertical-view-angle", "44.1" },
    { "whitebalance", "auto" }, { "whitebalance-values", "auto,incandescent,fluorescent,daylight,cloudy-daylight" },
    { "antibanding", "auto" }, { "antibanding-values", "off,50hz,60hz,auto" },
    { "exposure-compensation", "0" }, { "max-exposure-compensation", "4" },
    { "min-exposure-compensation", "-4" }, { "exposure-compensation-step", "0.5" },
    { "auto-exposure-lock", "false" }, { "auto-exposure-lock-supported", "true" },
    { "auto-whitebalance-lock", "false" }, { "auto-whitebalance-lock-supported", "true" },
    { "scene-mode", "auto" }, { "scene-mode-values", "auto" },
    /* effects the jc driver implements (jc_set_effect: 0,1,2,4,12,13,14; stock HAL
     * name->value table, static); stock also listed solarize/posterize/aqua/emboss/
     * sketch/neon, which jc_set_effect ignores */
    { "effect", "none" }, { "effect-values", "none,mono,negative,sepia,vintage-warm,vintage-cold,washed" },
    { "iso", "auto" }, { "iso-values", "auto,ISO100,ISO200,ISO400,ISO800" },
    /* ISP digital zoom (JC_MON_ZOOM), jc level = index + 1 as in the stock setZoom. Ratios
     * measured on the device from stills: 1 + 0.1 * index, 1x..4x.
     * Stock advertised floor(100 * 2^(i/30)) (1x..2x), which does not match the ISP. */
    { "zoom-supported", "true" }, { "smooth-zoom-supported", "false" }, { "video-zoom-support", "true" },
    { "zoom", "0" }, { "max-zoom", "30" },
    { "zoom-ratios", "100,110,120,130,140,150,160,170,180,190,200,210,220,230,240,250,260,270,280,290,300,310,320,330,340,350,360,370,380,390,400" },
    { "focus-areas", "(0,0,0,0,0)" },
    { "max-num-detected-faces-hw", "0" }, { "max-num-detected-faces-sw", "0" },
    { "max-num-focus-areas", "1" }, { "max-num-metering-areas", "0" },
    { "video-snapshot-supported", "false" }, { "video-stabilization-supported", "false" },
    { "video-frame-format", "yuv420sp" }, { "preferred-preview-size-for-video", "1920x1080" },
    { "recording-hint", "false" },
    { "flash-mode", "off" }, { "flash-mode-values", "off,auto,on,torch" },
};

/* Front lens (s5k6b2yx module), from the stock liboemcamera s5k6b2yx_process_start
 * literal pool (static analysis): focal length 2.194 mm, pixel 1.34 um, f/2.2.
 * Stock leaves the view angles unset for this sensor; they are derived from
 * those constants for the 1920x1080 output window:
 * 2*atan(1920*1.34um / 2 / 2.194 mm) = 60.8 deg, 2*atan(1080*1.34um / 2 / 2.194 mm) = 36.5 deg.
 * Focus distances: the stock HAL's front (non-rear) literal. */
#define FRONT_FOCAL_LENGTH "2.194"
#define FRONT_HVA "60.8"
#define FRONT_VVA "36.5"
#define FRONT_FOCUS_DISTANCES "0.10,0.90,Infinity"

/* front camera: overrides on top of defaults[] */
static const char *front_defaults[][2] = {
    { "preview-size", "1280x720" }, { "preview-size-values", "1920x1080,1440x1080,1280x720,960x720,640x480" },
    { "video-size", "1280x720" }, { "video-size-values", "1920x1080,1280x720,640x480" },
    { "preferred-preview-size-for-video", "1280x720" },
    { "preview-fps-range", "3000,30000" }, { "preview-fps-range-values", "(3000,30000),(30000,30000)" },
    { "preview-frame-rate-values", "30" },
    { "picture-size", "1920x1080" }, { "picture-size-values", "1920x1080,1440x1080,1280x720,960x720,640x480" },
    { "jpeg-quality", "95" },
    { "focus-mode", "fixed" }, { "focus-mode-values", "fixed" },
    { "flash-mode", "off" }, { "flash-mode-values", "off" },
    { "effect-values", "none" }, { "iso-values", "auto" }, { "zoom-supported", "false" }, { "video-zoom-support", "false" },
    { "max-zoom", "0" }, { "zoom-ratios", "100" }, { "max-num-focus-areas", "0" },
    { "focus-distances", FRONT_FOCUS_DISTANCES },
    { "focal-length", FRONT_FOCAL_LENGTH }, { "horizontal-view-angle", FRONT_HVA }, { "vertical-view-angle", FRONT_VVA },
};

/* ---- device ------------------------------------------------------------ */
struct dev {
    camera_device_t base;
    pthread_mutex_t lock;
    struct params prm;
    camera_notify_callback notify_cb;
    camera_data_callback data_cb;
    camera_data_timestamp_callback dts_cb;
    camera_request_memory get_mem;
    int sw, sh, pw, ph, movie;    /* stream (ISP) size, app preview size, jc movie mode */
    camera_memory_t *rec[NREC];
    int rec_busy[NREC], recording;
    unsigned rec_sent, rec_drops;
    void *user;
    int32_t msgs;
    struct preview_stream_ops *win;
    int want_preview, previewing;
    int vctl, vprev, ion;
    struct ionbuf y[NBUF], c[NBUF];
    camera_memory_t *cbmem[NCB];
    int vcap;                     /* RDI2 (capture) instance, -1 if unavailable */
    struct ionbuf cap[NCAP];
    int cap_pending, cap_rotation, shutter_pending;
    double t_cap;
    pthread_t th;
    volatile int stop;
    /* applied jc state, to send only changes */
    int af_mode, wb, ev, ab, ae_lock, awb_lock, fps_mode, fps_min, fps_max, flash;
    int zoom, effect, iso, touch_x, touch_y;
    /* front camera: FLOSS 3A state and the control values last sent */
    int front;
    struct f3a_state s3;
    uint32_t sent_exp, sent_wb, sent_ccm;
    unsigned ctl_fail;
};

static void rec_free(struct dev *d);
static gralloc_module_t const *g_gralloc;
static int g_open;

static double now_s(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

static gralloc_module_t const *gralloc(void)
{
    if (g_gralloc) return g_gralloc;
    int (*get)(const char *, const struct hw_module_t **) = dlsym(RTLD_DEFAULT, "hw_get_module");
    if (!get) {
        void *lh = dlopen("libhardware.so", RTLD_NOW);
        if (lh) get = dlsym(lh, "hw_get_module");
    }
    const struct hw_module_t *m = NULL;
    if (get && get(GRALLOC_HARDWARE_MODULE_ID, &m) == 0) g_gralloc = (gralloc_module_t const *)m;
    LOGI("gralloc module %p (%s)", (void *)g_gralloc, g_gralloc ? g_gralloc->common.name : "none");
    return g_gralloc;
}

static int parse_size(const char *v, int *w, int *h)
{
    return v && sscanf(v, "%dx%d", w, h) == 2;
}

/* Stream size: the app's preview size, or in movie mode (recording-hint) the
 * video size, so recorded frames are full ISP output and never rescaled. */
static void choose_sizes(struct dev *d)
{
    int pw = 1440, ph = 1080, vw, vh;
    parse_size(p_get(&d->prm, "preview-size"), &pw, &ph);
    const char *rh = p_get(&d->prm, "recording-hint");
    d->movie = rh && !strcmp(rh, "true");
    d->pw = pw; d->ph = ph;
    d->sw = pw; d->sh = ph;
    int (*ok)(int, int) = d->front ? front_size_ok : msmcam_size_ok;
    if (d->movie && parse_size(p_get(&d->prm, "video-size"), &vw, &vh) && ok(vw, vh)) { d->sw = vw; d->sh = vh; }
    if (!ok(d->sw, d->sh)) { d->sw = d->front ? 1280 : 1440; d->sh = d->front ? 720 : 1080; }
}

/* jc native command through floss_camd: VIDIOC_S_CTRL on the video node */
static int native(struct dev *d, int mode, int addr, int v1, int v2)
{
    struct v4l2_control vc = { .id = MSMCAM_CID_NATIVE | (uint32_t)addr << 8 | (uint32_t)mode,
                               .value = (int)((uint32_t)v1 << 16 | (uint32_t)(v2 & 0xFFFF)) };
    int rc = ioctl(d->vctl, VIDIOC_S_CTRL, &vc);
    LOGI("native %d addr %d v1 %d v2 %d -> %d%s%s", mode, addr, v1, v2, rc, rc < 0 ? " " : "", rc < 0 ? strerror(errno) : "");
    return rc;
}

static int focus_code(const char *m)
{
    if (!m) return 3;
    if (!strcmp(m, "macro")) return 1;
    if (!strcmp(m, "auto")) return 2;
    if (!strcmp(m, "continuous-picture")) return 3;
    if (!strcmp(m, "continuous-video")) return 5;
    if (!strcmp(m, "infinity")) return 7;
    return 3;
}

static int wb_code(const char *m)
{
    if (!m || !strcmp(m, "auto")) return 1;
    if (!strcmp(m, "incandescent")) return 3;
    if (!strcmp(m, "fluorescent")) return 4;
    if (!strcmp(m, "daylight")) return 5;
    if (!strcmp(m, "cloudy-daylight")) return 6;
    return 1;
}

/* rear LED via jc_set_flash (EXT_CAM_LED): v1 0 = preview LED (torch), v2 on/off;
 * v1 1 = capture flash, v2 0 off / 1 auto / 2 on (the ISP fires it in its capture) */
static int flash_code(const char *m)
{
    if (!m || !strcmp(m, "off")) return 0;
    if (!strcmp(m, "auto")) return 1;
    if (!strcmp(m, "on")) return 2;
    if (!strcmp(m, "torch")) return 3;
    return 0;
}

static void apply_flash(struct dev *d, int fl)
{
    if (d->flash == 3 && fl != 3) native(d, EXT_CAM_LED, 0, 0, 0);   /* torch off */
    if (fl == 3) native(d, EXT_CAM_LED, 0, 0, 1);
    else native(d, EXT_CAM_LED, 0, 1, fl);
    d->flash = fl;
}

/* stock HAL tables (camera.vendor.msm8960.so, static): effect and ISO names -> jc values */
static int effect_code(const char *m)
{
    static const struct { const char *n; int v; } t[] = {
        { "none", 0 }, { "mono", 1 }, { "negative", 2 }, { "sepia", 4 },
        { "vintage-warm", 12 }, { "vintage-cold", 13 }, { "washed", 14 },
    };
    for (size_t i = 0; m && i < sizeof t / sizeof t[0]; i++) if (!strcmp(m, t[i].n)) return t[i].v;
    return 0;
}

static int iso_code(const char *m)
{
    static const struct { const char *n; int v; } t[] = {
        { "auto", 0 }, { "ISO100", 2 }, { "ISO200", 3 }, { "ISO400", 4 }, { "ISO800", 5 },
    };
    for (size_t i = 0; m && i < sizeof t / sizeof t[0]; i++) if (!strcmp(m, t[i].n)) return t[i].v;
    return 0;
}

/* Camera1 focus area (-1000..1000) -> centre in preview pixels, as the stock
 * setFocusAreas does for jc (EXT_CAM_SET_TOUCHAF_POS). 0 when none/all-zero. */
static int touch_pos(const char *a, int pw, int ph, int *x, int *y)
{
    int l, t, r, b, w;
    if (!a || sscanf(a, "(%d,%d,%d,%d,%d)", &l, &t, &r, &b, &w) != 5) return 0;
    if (!l && !t && !r && !b) return 0;
    *x = ((l + 1000) * pw / 2000 + (r + 1000) * pw / 2000) / 2;
    *y = ((t + 1000) * ph / 2000 + (b + 1000) * ph / 2000) / 2;
    return 1;
}

static int ab_code(const char *m)
{
    if (!m || !strcmp(m, "auto")) return 3;
    if (!strcmp(m, "off")) return 0;
    if (!strcmp(m, "60hz")) return 1;
    if (!strcmp(m, "50hz")) return 2;
    return 3;
}

/* ---- front camera 3A ------------------------------------------------------ */
static int front_send(struct dev *d, uint32_t id, uint32_t v)
{
    struct v4l2_control vc = { .id = id, .value = (int)v };
    int rc = ioctl(d->vctl, VIDIOC_S_CTRL, &vc);
    if (rc < 0 && ++d->ctl_fail <= 5) LOGE("front ctrl %#x = %#x: %s", id, v, strerror(errno));
    return rc;
}

/* control words for the current 3A output; only changes go out unless force */
static void front_push(struct dev *d, const struct f3a_out *o, int force)
{
    uint32_t exp = o->lines << 12 | (o->gain_reg & 0xFFF);
    uint32_t wb = (uint32_t)o->wb_q7[0] << 16 | o->wb_q7[2];
    uint32_t ccm = (uint32_t)o->cct << 16 | o->lux;
    if (force || exp != d->sent_exp) { if (front_send(d, FRONT_CID_EXP, exp) == 0) d->sent_exp = exp; }
    if (force || wb != d->sent_wb) { if (front_send(d, FRONT_CID_WB, wb) == 0) d->sent_wb = wb; }
    /* CCM follows CCT in 100 K steps and lux in 8-index steps */
    uint32_t cq = (uint32_t)(o->cct / 100) << 16 | (o->lux / 8), sq = (d->sent_ccm >> 16) / 100 << 16 | (d->sent_ccm & 0xFFFF) / 8;
    if (force || cq != sq) { if (front_send(d, FRONT_CID_CCM, ccm) == 0) d->sent_ccm = ccm; }
}

static int front_wb_preset(const char *m)
{
    if (!m || !strcmp(m, "auto")) return F3A_WB_AUTO;
    if (!strcmp(m, "incandescent")) return F3A_WB_INCANDESCENT;
    if (!strcmp(m, "fluorescent")) return F3A_WB_FLUORESCENT;
    if (!strcmp(m, "daylight")) return F3A_WB_DAYLIGHT;
    if (!strcmp(m, "cloudy-daylight")) return F3A_WB_CLOUDY;
    return F3A_WB_AUTO;
}

/* Camera.Parameters -> floss_3a controls. Antibanding "auto" means 50 Hz: the
 * GT-I9505 is the European model (50 Hz mains). */
static int front_apply_3a(struct dev *d, struct f3a_out *o)
{
    const struct params *p = &d->prm;
    const char *evs = p_get(p, "exposure-compensation"), *ab = p_get(p, "antibanding");
    const char *ael = p_get(p, "auto-exposure-lock"), *awbl = p_get(p, "auto-whitebalance-lock");
    int fmin = 3000, fmax = 30000;
    const char *fr = p_get(p, "preview-fps-range");
    if (fr) sscanf(fr, "%d,%d", &fmin, &fmax);
    struct f3a_ctl c = {
        .ev = (evs ? atoi(evs) : 0) * 3,                       /* 0.5 EV steps -> 1/6 EV */
        .ae_lock = ael && !strcmp(ael, "true"), .awb_lock = awbl && !strcmp(awbl, "true"),
        .wb_preset = front_wb_preset(p_get(p, "whitebalance")),
        .antibanding_hz = ab && !strcmp(ab, "off") ? 0 : ab && !strcmp(ab, "60hz") ? 60 : 50,
        .fixed_fps = fmin == fmax, .video = d->movie,
    };
    return f3a_set(&d->s3, &c, o);
}

/* Send the jc commands whose value changed (force: all). */
static void apply_3a(struct dev *d, int force)
{
    if (d->front) {
        struct f3a_out o;
        if (front_apply_3a(d, &o) || force) front_push(d, &o, force);
        return;
    }
    /* test hook, like debug.floss_cam.fps_range: debug.floss_cam.override=key=value;key=value
     * sets parameters as an app would (only keys listed here; listed values only) */
    char ov[PROP_VALUE_MAX] = "";
    if (__system_property_get("debug.floss_cam.override", ov) > 0) {
        static const char *keys[][2] = {
            { "flash-mode", "flash-mode-values" }, { "effect", "effect-values" }, { "iso", "iso-values" },
            { "zoom", NULL }, { "focus-areas", NULL },
        };
        char *save = NULL;
        for (char *kv = strtok_r(ov, ";", &save); kv; kv = strtok_r(NULL, ";", &save)) {
            char *eq = strchr(kv, '=');
            if (!eq) continue;
            *eq = 0;
            for (size_t i = 0; i < sizeof keys / sizeof keys[0]; i++)
                if (!strcmp(kv, keys[i][0]) && (!keys[i][1] || in_list(p_get(&d->prm, keys[i][1]), eq + 1)))
                    p_set(&d->prm, kv, eq + 1);
        }
    }
    const struct params *p = &d->prm;
    int af = focus_code(p_get(p, "focus-mode"));
    int wb = wb_code(p_get(p, "whitebalance"));
    const char *evs = p_get(p, "exposure-compensation");
    int ev = (evs ? atoi(evs) : 0) + 4;
    int ab = ab_code(p_get(p, "antibanding"));
    const char *ael = p_get(p, "auto-exposure-lock"), *awbl = p_get(p, "auto-whitebalance-lock");
    int ae_lock = ael && !strcmp(ael, "true"), awb_lock = awbl && !strcmp(awbl, "true");
    int fmin = 4000, fmax = 30000;
    const char *fr = p_get(p, "preview-fps-range");
    if (fr) sscanf(fr, "%d,%d", &fmin, &fmax);
    /* test hook: debug.floss_cam.fps_range=MIN,MAX forces a supported range
     * (apps such as Snap always ask for the auto range) */
    char prop[PROP_VALUE_MAX] = "";
    int omin, omax;
    if (__system_property_get("debug.floss_cam.fps_range", prop) > 0 && sscanf(prop, "%d,%d", &omin, &omax) == 2) {
        char want[32];
        snprintf(want, sizeof want, "(%d,%d)", omin, omax);
        if (strstr(p_get(p, "preview-fps-range-values"), want)) {
            if (force) LOGI("fps range %d,%d forced by debug.floss_cam.fps_range (app asked %d,%d)", omin, omax, fmin, fmax);
            fmin = omin; fmax = omax;
        }
    }
    int fmode = fmin == fmax ? 1 : 0;

    if (force) native(d, EXT_CAM_MOVIE_MODE, 0, d->movie, 0);   /* 1: movie (non-ZSL) */
    if (force || fmode != d->fps_mode || fmin != d->fps_min || fmax != d->fps_max)
        native(d, EXT_CAM_SET_FPS, fmode, fmin, fmax);
    if (force) native(d, EXT_CAM_METERING, 0, 1, 0);   /* center-weighted, as stock */
    if (force || wb != d->wb) native(d, EXT_CAM_WB, 0, wb, 0);
    if (force || ev != d->ev) native(d, EXT_CAM_EV, 0, ev, 0);
    if (force || ab != d->ab) native(d, EXT_CAM_SET_ANTIBANDING, 0, ab, 0);
    if (force || ae_lock != d->ae_lock || awb_lock != d->awb_lock) native(d, EXT_CAM_START_AE_AWB_LOCK, 0, ae_lock, awb_lock);
    if (force || af != d->af_mode) native(d, EXT_CAM_FOCUS_MODE, 0, af, 0);
    int fl = flash_code(p_get(p, "flash-mode"));
    if (force || fl != d->flash) apply_flash(d, fl);
    const char *zs = p_get(p, "zoom");
    int zoom = zs ? atoi(zs) : 0;
    if (zoom < 0 || zoom > 30) zoom = 0;
    if (force || zoom != d->zoom) native(d, EXT_CAM_SET_ZOOM, 0, zoom + 1, 0);
    int eff = effect_code(p_get(p, "effect"));
    if (force || eff != d->effect) native(d, EXT_CAM_EFFECT, 0, eff, 0);
    int iso = iso_code(p_get(p, "iso"));
    if (force || iso != d->iso) native(d, EXT_CAM_ISO, 0, iso, 0);
    int tx = -1, ty = -1;
    if (touch_pos(p_get(p, "focus-areas"), d->sw, d->sh, &tx, &ty) && (tx != d->touch_x || ty != d->touch_y))
        native(d, EXT_CAM_SET_TOUCHAF_POS, 0, tx, ty);
    d->zoom = zoom; d->effect = eff; d->iso = iso; d->touch_x = tx; d->touch_y = ty;
    d->af_mode = af; d->wb = wb; d->ev = ev; d->ab = ab; d->ae_lock = ae_lock; d->awb_lock = awb_lock;
    d->fps_mode = fmode; d->fps_min = fmin; d->fps_max = fmax;
}

/* ---- buffers ---------------------------------------------------------- */
static int ion_get(int ion, size_t len, struct ionbuf *b)
{
    struct ion3_alloc a = { .len = len, .align = 4096, .heap_mask = 1u << ION3_IOMMU_HEAP_ID, .flags = 0 };
    if (ioctl(ion, ION3_IOC_ALLOC, &a) < 0) { LOGE("ION alloc %zu: %s", len, strerror(errno)); return -1; }
    struct ion3_fd s = { .handle = a.handle };
    if (ioctl(ion, ION3_IOC_SHARE, &s) < 0) {
        LOGE("ION share: %s", strerror(errno));
        struct ion3_handle f = { a.handle };
        ioctl(ion, ION3_IOC_FREE, &f);
        return -1;
    }
    b->h = a.handle; b->fd = s.fd; b->len = len;
    b->p = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_SHARED, s.fd, 0);
    if (b->p == MAP_FAILED) { b->p = NULL; LOGE("ION mmap: %s", strerror(errno)); return -1; }
    return 0;
}

static void ion_put(int ion, struct ionbuf *b)
{
    if (b->p) munmap(b->p, b->len);
    if (b->fd >= 0) close(b->fd);
    if (b->h) { struct ion3_handle f = { b->h }; ioctl(ion, ION3_IOC_FREE, &f); }
    b->p = NULL; b->fd = -1; b->h = NULL;
}

static int qbuf(struct dev *d, int i)
{
    struct v4l2_plane pl[2];
    struct v4l2_buffer b;
    memset(pl, 0, sizeof pl);
    memset(&b, 0, sizeof b);
    b.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    b.memory = V4L2_MEMORY_USERPTR;
    b.index = i;
    b.length = 2;
    b.m.planes = pl;
    pl[0].m.userptr = d->y[i].fd; pl[0].length = d->y[i].len; pl[0].reserved[0] = 0;
    pl[1].m.userptr = d->c[i].fd; pl[1].length = d->c[i].len; pl[1].reserved[0] = 0;
    if (ioctl(d->vprev, VIDIOC_QBUF, &b) < 0) { LOGE("QBUF %d: %s", i, strerror(errno)); return -1; }
    return 0;
}


/* ---- still capture (M3): RDI2 instance ---------------------------------- */

/* end of the written part of a canary-filled ION buffer. Uncached memory is
 * slow byte by byte: probe page starts first, then refine with word reads. */
static size_t written_extent(const uint8_t *p, size_t len)
{
    const uint32_t C4 = 0x01010101u * CANARY;
    size_t pg = len & ~(size_t)4095;
    if (len > (1u << 20) && *(const uint32_t *)(p + 65536) == C4 && *(const uint32_t *)(p + (1u << 20)) == C4)
        pg = 65536;      /* per-frame ISP status block (8 KiB), not a capture */
    while (pg > 0) {
        const uint32_t *w = (const uint32_t *)(p + pg - 4096);
        int all = 1;
        for (int k = 0; k < 16; k++) if (w[k] != C4) { all = 0; break; }
        if (!all) break;
        pg -= 4096;
    }
    size_t end = pg + 4096 < len ? pg + 4096 : len;
    while (end > 0 && (end & 3)) { if (p[end - 1] != CANARY) return end; end--; }
    const uint32_t *w = (const uint32_t *)p;
    while (end >= 4 && w[end / 4 - 1] == C4) end -= 4;
    while (end > 0 && p[end - 1] == CANARY) end--;
    return end;
}

static int cap_qbuf(struct dev *d, int i)
{
    struct v4l2_plane pl;
    struct v4l2_buffer b;
    memset(&pl, 0, sizeof pl);
    memset(&b, 0, sizeof b);
    pl.m.userptr = d->cap[i].fd; pl.length = MSMCAM_RDI2_SIZE;
    b.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE; b.memory = V4L2_MEMORY_USERPTR;
    b.index = i; b.m.planes = &pl; b.length = 1;
    if (ioctl(d->vcap, VIDIOC_QBUF, &b) < 0) { LOGE("RDI2 QBUF %d: %s", i, strerror(errno)); return -1; }
    return 0;
}

static void cap_teardown(struct dev *d)
{
    if (d->vcap >= 0) {
        enum v4l2_buf_type bt = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
        ioctl(d->vcap, VIDIOC_STREAMOFF, &bt);
        struct v4l2_requestbuffers rb = { .count = 0, .type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE, .memory = V4L2_MEMORY_USERPTR };
        ioctl(d->vcap, VIDIOC_REQBUFS, &rb);
        close(d->vcap);
        d->vcap = -1;
    }
    for (int i = 0; i < NCAP; i++) ion_put(d->ion, &d->cap[i]);
    d->cap_pending = 0;
}

/* RDI2 instance; must stream before the preview STREAMON (floss_camd adds
 * RDI2 to the VFE session only if it is there). Failure leaves preview only. */
static int cap_setup(struct dev *d)
{
    d->vcap = open(MSMCAM_CAM_NODE, O_RDWR | O_NONBLOCK);
    if (d->vcap < 0) { LOGE("open capture instance: %s", strerror(errno)); return -1; }
    struct v4l2_streamparm sp;
    memset(&sp, 0, sizeof sp);
    sp.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    sp.parm.capture.extendedmode = MSM_V4L2_EXT_CAPTURE_MODE_RDI2;
    uint32_t h = 0;
    struct msm_camera_v4l2_ioctl_t gio = { .id = MSM_V4L2_PID_INST_HANDLE, .len = sizeof h, .ioctl_ptr = &h };
    if (ioctl(d->vcap, VIDIOC_S_PARM, &sp) < 0 || ioctl(d->vcap, MSM_CAM_V4L2_IOCTL_PRIVATE_G_CTRL, &gio) < 0 ||
        !msmcam_handle_rdi2_ok(h)) {
        LOGE("capture instance handle %#x unusable (%s)", h, strerror(errno));
        return -1;
    }
    struct v4l2_format f;
    memset(&f, 0, sizeof f);
    f.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    f.fmt.pix_mp.width = MSMCAM_RDI2_W; f.fmt.pix_mp.height = MSMCAM_RDI2_H;
    f.fmt.pix_mp.pixelformat = V4L2_PIX_FMT_YUYV;
    f.fmt.pix_mp.num_planes = 1;
    f.fmt.pix_mp.plane_fmt[0].sizeimage = MSMCAM_RDI2_SIZE; f.fmt.pix_mp.plane_fmt[0].bytesperline = MSMCAM_RDI2_W;
    if (ioctl(d->vcap, VIDIOC_S_FMT, &f) < 0) { LOGE("capture S_FMT: %s (floss_camd too old?)", strerror(errno)); return -1; }
    struct v4l2_requestbuffers rb = { .count = NCAP, .type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE, .memory = V4L2_MEMORY_USERPTR };
    if (ioctl(d->vcap, VIDIOC_REQBUFS, &rb) < 0 || rb.count != NCAP) { LOGE("capture REQBUFS: %s", strerror(errno)); return -1; }
    for (int i = 0; i < NCAP; i++) {
        if (ion_get(d->ion, ALIGN4K(MSMCAM_RDI2_SIZE), &d->cap[i])) return -1;
        memset(d->cap[i].p, CANARY, d->cap[i].len);
        if (cap_qbuf(d, i)) return -1;
    }
    enum v4l2_buf_type bt = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    if (ioctl(d->vcap, VIDIOC_STREAMON, &bt) < 0) { LOGE("capture STREAMON: %s", strerror(errno)); return -1; }
    LOGI("capture instance ready (handle %#x)", h);
    return 0;
}

/* ---- EXIF (APP1) for the ISP's JPEG ------------------------------------- */
struct tiff { uint8_t b[1024]; int n; };
static void t16(uint8_t *p, unsigned v) { p[0] = v; p[1] = v >> 8; }
static void t32(uint8_t *p, uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }

/* entries: tag, type (2 ASCII, 3 SHORT, 4 LONG, 5 RATIONAL), count, value or
 * pointer to out-of-line data (ASCII > 4 bytes, RATIONAL) */
struct ent { uint16_t tag, type; uint32_t count, val; const void *data; int dlen; };

static int ifd_write(struct tiff *t, int at, const struct ent *e, int n, int next)
{
    uint8_t *p = t->b + at;
    t16(p, n);
    int data = at + 2 + 12 * n + 4;
    for (int i = 0; i < n; i++) {
        uint8_t *q = p + 2 + 12 * i;
        t16(q, e[i].tag); t16(q + 2, e[i].type); t32(q + 4, e[i].count);
        if (e[i].data) {
            if (data + e[i].dlen > (int)sizeof t->b) return -1;
            memcpy(t->b + data, e[i].data, e[i].dlen);
            t32(q + 8, data);
            data += (e[i].dlen + 1) & ~1;
        } else if (e[i].type == 3) {
            t16(q + 8, e[i].val); t16(q + 10, 0);
        } else {
            t32(q + 8, e[i].val);
        }
    }
    t32(p + 2 + 12 * n, next);
    return data;
}

/* returns APP1 length (marker included) written to out */
static int make_exif(uint8_t *out, int rotation, uint32_t w, uint32_t h, int front)
{
    struct tiff t;
    memset(&t, 0, sizeof t);
    memcpy(t.b, "II\x2a\x00\x08\x00\x00\x00", 8);
    char make[PROP_VALUE_MAX] = "", model[PROP_VALUE_MAX] = "", when[20];
    __system_property_get("ro.product.manufacturer", make);
    __system_property_get("ro.product.model", model);
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    strftime(when, sizeof when, "%Y:%m:%d %H:%M:%S", &tm);
    unsigned orient = rotation == 90 ? 6 : rotation == 180 ? 3 : rotation == 270 ? 8 : 1;
    uint32_t fl = (uint32_t)lroundf(strtof(front ? FRONT_FOCAL_LENGTH : "4.2", NULL) * 100);
    uint8_t flen[8] = { fl, fl >> 8, fl >> 16, fl >> 24, 0x64, 0, 0, 0 };   /* focal length / 100 mm */
    struct ent ifd0[] = {
        { 0x010F, 2, strlen(make) + 1, 0, make, strlen(make) + 1 },
        { 0x0110, 2, strlen(model) + 1, 0, model, strlen(model) + 1 },
        { 0x0112, 3, 1, orient, NULL, 0 },
        { 0x0131, 2, 16, 0, "FLOSS camera HAL", 16 },
        { 0x0132, 2, 20, 0, when, 20 },
        { 0x8769, 4, 1, 0, NULL, 0 },          /* Exif IFD offset, patched below */
    };
    int n0 = sizeof ifd0 / sizeof ifd0[0];
    /* size of IFD0 incl. its data, to place the Exif IFD after it */
    int exif_at = ifd_write(&t, 8, ifd0, n0, 0);
    if (exif_at < 0) return -1;
    ifd0[n0 - 1].val = exif_at;
    ifd_write(&t, 8, ifd0, n0, 0);
    struct ent exif[] = {
        { 0x9003, 2, 20, 0, when, 20 },
        { 0x920A, 5, 1, 0, flen, 8 },
        { 0xA002, 4, 1, w, NULL, 0 },
        { 0xA003, 4, 1, h, NULL, 0 },
    };
    int end = ifd_write(&t, exif_at, exif, sizeof exif / sizeof exif[0], 0);
    if (end < 0) return -1;
    int len = 2 + 6 + end;                     /* length field counts itself */
    out[0] = 0xFF; out[1] = 0xE1; out[2] = len >> 8; out[3] = len;
    memcpy(out + 4, "Exif\0\0", 6);
    memcpy(out + 10, t.b, end);
    return 2 + len;
}

/* JPEG inside a capture frame: SOI, marker segments, SOS, entropy-coded data
 * up to the first marker that is neither a stuffed 0xFF00 nor RSTn = EOI */
static size_t jfail_at; static int jfail_marker;    /* diagnostics: where the walk stopped */
static int find_jpeg(const uint8_t *p, size_t w, size_t *soi_out, size_t *eoi_out)
{
    jfail_at = 0; jfail_marker = -1;
    size_t lim = w < 262144 ? w : 262144, i, soi = (size_t)-1;
    for (i = 0; i + 2 < lim; i++)
        if (p[i] == 0xFF && p[i + 1] == 0xD8 && p[i + 2] == 0xFF) { soi = i; break; }
    if (soi == (size_t)-1) return -1;
    i = soi + 2;
    for (;;) {                                  /* segments until SOS */
        if (i + 4 > w || p[i] != 0xFF) { jfail_at = i; jfail_marker = i + 1 < w ? p[i + 1] : -1; return -1; }
        uint8_t m = p[i + 1];
        size_t len = (size_t)p[i + 2] << 8 | p[i + 3];
        i += 2 + len;
        if (m == 0xDA) break;
    }
    for (; i + 1 < w; i++)
        if (p[i] == 0xFF && p[i + 1] != 0x00 && (p[i + 1] < 0xD0 || p[i + 1] > 0xD7)) {
            if (p[i + 1] != 0xD9) { jfail_at = i; jfail_marker = p[i + 1]; return -1; }
            *soi_out = soi; *eoi_out = i + 2;
            return 0;
        }
    return -1;
}

static void capture_failed(struct dev *d, const char *why)
{
    LOGE("still capture failed: %s", why);
    camera_notify_callback n = d->notify_cb;
    if (n && (d->msgs & CAMERA_MSG_ERROR)) n(CAMERA_MSG_ERROR, CAMERA_ERROR_UNKNOWN, 0, d->user);
}

/* deliver a complete JPEG (SOI..EOI) with our EXIF block after SOI */
static void deliver_jpeg_buf(struct dev *d, const uint8_t *jpg, size_t jlen, uint32_t w, uint32_t h)
{
    camera_notify_callback n = d->notify_cb;
    camera_data_callback dcb = d->data_cb;
    void *user = d->user;
    uint8_t app1[1100];
    int alen = make_exif(app1, d->cap_rotation, w, h, d->front);
    if (alen < 0) alen = 0;
    size_t total = jlen + alen;
    if (n && (d->msgs & CAMERA_MSG_RAW_IMAGE_NOTIFY)) n(CAMERA_MSG_RAW_IMAGE_NOTIFY, 0, 0, user);
    camera_memory_t *m = d->get_mem ? d->get_mem(-1, total, 1, user) : NULL;
    if (!m || !m->data) { LOGE("no memory for a %zu-byte JPEG", total); return; }
    uint8_t *o = m->data;
    memcpy(o, jpg, 2);                         /* SOI */
    memcpy(o + 2, app1, alen);
    memcpy(o + 2 + alen, jpg + 2, jlen - 2);
    LOGI("JPEG %ux%u %zu bytes (+%d EXIF, rotation %d) %.2f s after the request", w, h, jlen, alen, d->cap_rotation,
         now_s() - d->t_cap);
    if (dcb && (d->msgs & CAMERA_MSG_COMPRESSED_IMAGE)) dcb(CAMERA_MSG_COMPRESSED_IMAGE, m, 0, NULL, user);
    m->release(m);
}

/* a capture frame: [ISP header][JPEG]; deliver the JPEG with an EXIF block.
 * Returns 0 when delivered, -1 when the frame holds no complete JPEG (with
 * flash the ISP sends other frames first: the caller keeps waiting). */
static int deliver_jpeg(struct dev *d, const uint8_t *ion_p, size_t w)
{
    uint8_t *p = malloc(w);                    /* parse in cached memory */
    size_t soi = (size_t)-1, eoi = 0;
    int found = -1;
    if (p) { memcpy(p, ion_p, w); found = find_jpeg(p, w, &soi, &eoi); }
    if (found || soi == (size_t)-1 || !eoi) {
        size_t s0 = (size_t)-1;
        if (p) for (size_t i = 0; i + 2 < w && i < 262144; i++) if (p[i] == 0xFF && p[i + 1] == 0xD8 && p[i + 2] == 0xFF) { s0 = i; break; }
        LOGI("capture frame %zu bytes: no complete JPEG (SOI at %zd, walk stopped at %zu on marker %#x, head %02x%02x%02x%02x); "
             "waiting for the next", w, s0 == (size_t)-1 ? (ssize_t)-1 : (ssize_t)s0, jfail_at, jfail_marker,
             p ? p[0] : 0, p ? p[1] : 0, p ? p[2] : 0, p ? p[3] : 0);
        free(p);
        return -1;
    }
    deliver_jpeg_buf(d, p + soi, eoi - soi, 4128, 3096);
    free(p);
    return 0;
}

/* ---- front stills: NV21 frame -> RGBA -> platform JPEG encoder ---------------- */
struct grow { uint8_t *p; size_t n, cap; };
static bool grow_write(void *ctx, const void *data, size_t size)
{
    struct grow *g = ctx;
    if (g->n + size > g->cap) {
        size_t c = (g->n + size) * 2;
        uint8_t *q = realloc(g->p, c);
        if (!q) return false;
        g->p = q; g->cap = c;
    }
    memcpy(g->p + g->n, data, size);
    g->n += size;
    return true;
}

typedef int (*bitmap_compress_fn)(const AndroidBitmapInfo *, int32_t, const void *, int32_t, int32_t, void *,
                                  AndroidBitmap_CompressWriteFunc);

static uint8_t clip8(int v) { return v < 0 ? 0 : v > 255 ? 255 : (uint8_t)v; }

/* full-range BT.601, the inverse of the VFE colour conversion msmcam_front.c
 * programs; nearest-neighbour when the picture size differs from the stream */
static void nv21_to_rgba(uint8_t *dst, int dw, int dh, const uint8_t *y, const uint8_t *vu, int sw, int sh)
{
    for (int r = 0; r < dh; r++) {
        int sr = r * sh / dh;
        const uint8_t *yr = y + (size_t)sr * sw, *cr = vu + (size_t)(sr / 2) * sw;
        uint8_t *o = dst + (size_t)r * dw * 4;
        for (int x = 0; x < dw; x++) {
            int sx = x * sw / dw, Y = yr[sx], V = cr[sx & ~1] - 128, U = cr[(sx & ~1) + 1] - 128;
            o[4 * x] = clip8(Y + ((359 * V) >> 8));
            o[4 * x + 1] = clip8(Y - ((88 * U + 183 * V) >> 8));
            o[4 * x + 2] = clip8(Y + ((454 * U) >> 8));
            o[4 * x + 3] = 255;
        }
    }
}

static void front_still(struct dev *d, const uint8_t *y, const uint8_t *vu)
{
    static bitmap_compress_fn compress;
    if (!compress) {
        void *lh = dlopen("libjnigraphics.so", RTLD_NOW);
        if (lh) compress = (bitmap_compress_fn)dlsym(lh, "AndroidBitmap_compress");
        if (!compress) { capture_failed(d, "AndroidBitmap_compress unavailable"); return; }
    }
    int pw = d->sw, ph = d->sh;
    parse_size(p_get(&d->prm, "picture-size"), &pw, &ph);
    if (!front_size_ok(pw, ph)) { pw = d->sw; ph = d->sh; }
    const char *q = p_get(&d->prm, "jpeg-quality");
    int qv = q ? atoi(q) : 95;
    qv = qv < 1 ? 1 : qv > 100 ? 100 : qv;
    uint8_t *rgba = malloc((size_t)pw * ph * 4);
    if (!rgba) { capture_failed(d, "no memory for RGBA"); return; }
    nv21_to_rgba(rgba, pw, ph, y, vu, d->sw, d->sh);
    AndroidBitmapInfo bi = { .width = pw, .height = ph, .stride = pw * 4, .format = ANDROID_BITMAP_FORMAT_RGBA_8888,
                             .flags = ANDROID_BITMAP_FLAGS_ALPHA_OPAQUE };
    struct grow g = { 0 };
    int rc = compress(&bi, ADATASPACE_SRGB, rgba, ANDROID_BITMAP_COMPRESS_FORMAT_JPEG, qv, &g, grow_write);
    free(rgba);
    if (rc != ANDROID_BITMAP_RESULT_SUCCESS || g.n < 4 || g.p[0] != 0xFF || g.p[1] != 0xD8)
        capture_failed(d, "JPEG encoder failed");
    else
        deliver_jpeg_buf(d, g.p, g.n, pw, ph);
    free(g.p);
}

/* one RDI2 frame: requeue status blocks; deliver the JPEG of a pending shot */
static void cap_frame(struct dev *d)
{
    struct v4l2_plane pl;
    struct v4l2_buffer b;
    memset(&pl, 0, sizeof pl);
    memset(&b, 0, sizeof b);
    b.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE; b.memory = V4L2_MEMORY_USERPTR;
    b.m.planes = &pl; b.length = 1;
    if (ioctl(d->vcap, VIDIOC_DQBUF, &b) < 0 || b.index >= NCAP) return;
    struct ionbuf *ib = &d->cap[b.index];
    size_t w = written_extent(ib->p, ib->len);
    if (d->cap_pending && w > 65536 && deliver_jpeg(d, ib->p, w) == 0) d->cap_pending = 0;
    memset(ib->p, CANARY, w);
    cap_qbuf(d, b.index);
}

/* NV21 -> NV21 nearest-neighbour resize, for preview callbacks when the app's
 * preview size differs from the stream (movie mode streams the video size) */
static void scale_nv21(uint8_t *dst, int dw, int dh, const uint8_t *y, const uint8_t *c, int sw, int sh)
{
    for (int r = 0; r < dh; r++) {
        const uint8_t *sr = y + (size_t)(r * sh / dh) * sw;
        uint8_t *dr = dst + (size_t)r * dw;
        for (int x = 0; x < dw; x++) dr[x] = sr[x * sw / dw];
    }
    uint8_t *dc = dst + (size_t)dw * dh;
    for (int r = 0; r < dh / 2; r++) {
        const uint8_t *sr = c + (size_t)(r * sh / dh) * sw;
        uint8_t *dr = dc + (size_t)r * dw;
        for (int x = 0; x < dw / 2; x++) { int sx = (x * sw / dw) * 2; dr[2 * x] = sr[sx]; dr[2 * x + 1] = sr[sx + 1]; }
    }
}

/* CrCb -> CbCr in place (yuv420sp video-frame-format = OMX YUV420SemiPlanar, NV12) */
static void swap_chroma(uint8_t *c, size_t n)
{
    uint32_t *w = (uint32_t *)c;
    for (size_t i = 0; i < n / 4; i++) { uint32_t x = w[i]; w[i] = (x & 0x00FF00FFu) << 8 | (x >> 8 & 0x00FF00FFu); }
}

/* ---- preview thread ---------------------------------------------------- */
static int to_window(struct dev *d, const uint8_t *y, const uint8_t *c, int64_t ts)
{
    const int W = d->sw, H = d->sh;
    struct preview_stream_ops *w = d->win;
    if (!w) return 0;
    buffer_handle_t *bh = NULL;
    int stride = 0;
    if (w->dequeue_buffer(w, &bh, &stride) || !bh) return -1;
    gralloc_module_t const *g = gralloc();
    void *vaddr = NULL;
    struct android_ycbcr yc;
    memset(&yc, 0, sizeof yc);
    int ok = 0;
    if (g && g->lock_ycbcr &&
        g->lock_ycbcr(g, *bh, GRALLOC_USAGE_SW_WRITE_OFTEN, 0, 0, W, H, &yc) == 0) {
        uint8_t *dy = yc.y, *dc = (uint8_t *)yc.cr < (uint8_t *)yc.cb ? yc.cr : yc.cb;
        for (int r = 0; r < H; r++) memcpy(dy + (size_t)r * yc.ystride, y + (size_t)r * W, W);
        for (int r = 0; r < H / 2; r++) memcpy(dc + (size_t)r * yc.cstride, c + (size_t)r * W, W);
        g->unlock(g, *bh);
        ok = 1;
    } else if (g && g->lock(g, *bh, GRALLOC_USAGE_SW_WRITE_OFTEN, 0, 0, W, H, &vaddr) == 0 && vaddr) {
        uint8_t *dy = vaddr, *dc = dy + (size_t)stride * H;
        for (int r = 0; r < H; r++) memcpy(dy + (size_t)r * stride, y + (size_t)r * W, W);
        for (int r = 0; r < H / 2; r++) memcpy(dc + (size_t)r * stride, c + (size_t)r * W, W);
        g->unlock(g, *bh);
        ok = 1;
    }
    if (!ok) { w->cancel_buffer(w, bh); return -1; }
    w->set_timestamp(w, ts);
    return w->enqueue_buffer(w, bh) ? -1 : 0;
}

static void *preview_thread(void *arg)
{
    struct dev *d = arg;
    unsigned frames = 0, shown = 0, win_fail = 0, drops = 0, last_seq = 0, cbn = 0;
    double t_win = now_s(), copy_s = 0, t_last_frame = now_s(), t3a = 0;
    LOGI("preview thread running");
    while (!d->stop) {
        struct pollfd p[2] = { { .fd = d->vprev, .events = POLLIN }, { .fd = d->vcap, .events = POLLIN } };
        int pr = poll(p, d->vcap >= 0 ? 2 : 1, 200);
        if (d->shutter_pending) {
            d->shutter_pending = 0;
            camera_notify_callback n = d->notify_cb;
            if (n && (d->msgs & CAMERA_MSG_SHUTTER)) n(CAMERA_MSG_SHUTTER, 0, 0, d->user);
        }
        if (d->vcap >= 0 && (p[1].revents & POLLIN)) cap_frame(d);
        if (d->cap_pending && now_s() - d->t_cap > 8.0) {   /* flash: pre-flash metering first */
            d->cap_pending = 0;
            LOGE("no JPEG within 8 s of the request");
            camera_notify_callback n = d->notify_cb;
            if (n && (d->msgs & CAMERA_MSG_ERROR)) n(CAMERA_MSG_ERROR, CAMERA_ERROR_UNKNOWN, 0, d->user);
        }
        if (pr > 0 && !(p[0].revents & POLLIN)) continue;
        if (pr <= 0) {
            if (now_s() - t_last_frame > 3.0) {
                LOGE("no frame for 3 s");
                camera_notify_callback n = d->notify_cb;
                if (n && (d->msgs & CAMERA_MSG_ERROR)) n(CAMERA_MSG_ERROR, CAMERA_ERROR_UNKNOWN, 0, d->user);
                t_last_frame = now_s();
            }
            continue;
        }
        struct v4l2_plane pl[2];
        struct v4l2_buffer b;
        memset(pl, 0, sizeof pl);
        memset(&b, 0, sizeof b);
        b.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
        b.memory = V4L2_MEMORY_USERPTR;
        b.m.planes = pl;
        b.length = 2;
        if (ioctl(d->vprev, VIDIOC_DQBUF, &b) < 0) continue;
        if (b.index >= NBUF) continue;
        t_last_frame = now_s();
        frames++;
        if (last_seq && b.sequence > last_seq + 1) drops += b.sequence - last_seq - 1;
        last_seq = b.sequence;
        struct timespec ts;
        clock_gettime(CLOCK_MONOTONIC, &ts);
        int64_t tns = (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec;
        double t0 = now_s();
        size_t ysz = (size_t)d->sw * d->sh, csz = ysz / 2;
        const uint8_t *sy = d->y[b.index].p, *sc = d->c[b.index].p;
        pthread_mutex_lock(&d->lock);
        /* recording: one read of the uncached ION frame into a cached recorder
         * buffer, preview from that copy, then CrCb -> CbCr for the encoder */
        camera_memory_t *vm = NULL;
        if (d->recording && (d->msgs & CAMERA_MSG_VIDEO_FRAME) && d->dts_cb) {
            int slot = -1;
            for (int i = 0; i < NREC; i++) if (d->rec[i] && !d->rec_busy[i]) { slot = i; break; }
            if (slot < 0) d->rec_drops++;
            else {
                vm = d->rec[slot];
                d->rec_busy[slot] = 1;
                memcpy(vm->data, sy, ysz);
                memcpy((uint8_t *)vm->data + ysz, sc, csz);
                sy = vm->data; sc = (uint8_t *)vm->data + ysz;
            }
        }
        if (to_window(d, sy, sc, tns) == 0 && d->win) shown++;
        else if (d->win) win_fail++;
        camera_memory_t *m = NULL;
        camera_data_callback dcb = d->data_cb;
        camera_data_timestamp_callback dts = d->dts_cb;
        void *user = d->user;
        if ((d->msgs & CAMERA_MSG_PREVIEW_FRAME) && dcb && d->cbmem[cbn % NCB]) {
            m = d->cbmem[cbn++ % NCB];
            if (d->pw == d->sw && d->ph == d->sh) {
                memcpy(m->data, sy, ysz);
                memcpy((uint8_t *)m->data + ysz, sc, csz);
            } else scale_nv21(m->data, d->pw, d->ph, sy, sc, d->sw, d->sh);
        }
        struct f3a_out o3;
        int upd3 = 0, still = 0;
        if (d->front) {
            double ta = now_s();
            upd3 = f3a_frame(&d->s3, sy, sc, d->sw, d->sh, d->sw, &o3);
            t3a += now_s() - ta;
            if (d->cap_pending) { d->cap_pending = 0; still = 1; }
        }
        if (still) front_still(d, sy, sc);    /* before the recording copy turns to NV12 */
        if (vm) { swap_chroma((uint8_t *)vm->data + ysz, csz); d->rec_sent++; }
        pthread_mutex_unlock(&d->lock);
        if (upd3) front_push(d, &o3, 0);
        if (m) dcb(CAMERA_MSG_PREVIEW_FRAME, m, 0, NULL, user);   /* outside the lock */
        if (vm) dts(tns, CAMERA_MSG_VIDEO_FRAME, vm, 0, user);
        copy_s += now_s() - t0;
        qbuf(d, b.index);
        double t = now_s();
        if (t - t_win >= 5.0) {
            LOGI("stats %dx%d%s: %.1f fps from VFE, %.1f fps to window, %u window failures, %u sequence gaps, copy %.2f ms/frame",
                 d->sw, d->sh, d->movie ? " movie" : "", frames / (t - t_win), shown / (t - t_win), win_fail, drops,
                 frames ? copy_s * 1e3 / frames : 0);
            if (d->recording) LOGI("recording: %u frames to encoder, %u dropped (encoder held all buffers)", d->rec_sent, d->rec_drops);
            if (d->front)
                LOGI("front 3A %.1f ms/frame: idx %d gain %.2f lines %u luma %.1f lux %.0f settled %d | wb %.3f %.3f %.3f %.0f K",
                     frames ? t3a * 1e3 / frames : 0, d->s3.idx, d->s3.applied.gain, d->s3.applied.lines, d->s3.luma,
                     d->s3.lux, d->s3.settled, d->s3.wb[0], d->s3.wb[1], d->s3.wb[2], d->s3.cct);
            frames = shown = win_fail = drops = 0;
            copy_s = t3a = 0;
            t_win = t;
        }
    }
    LOGI("preview thread exits");
    return NULL;
}

/* ---- preview start/stop -------------------------------------------------- */
static void preview_teardown(struct dev *d)
{
    if (d->previewing) {
        d->stop = 1;
        pthread_mutex_unlock(&d->lock);
        pthread_join(d->th, NULL);
        pthread_mutex_lock(&d->lock);
        enum v4l2_buf_type bt = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
        if (ioctl(d->vprev, VIDIOC_STREAMOFF, &bt) < 0) LOGE("STREAMOFF: %s", strerror(errno));
        d->previewing = 0;
    }
    if (d->vprev >= 0) {
        struct v4l2_requestbuffers rb = { .count = 0, .type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE, .memory = V4L2_MEMORY_USERPTR };
        ioctl(d->vprev, VIDIOC_REQBUFS, &rb);
        close(d->vprev);
        d->vprev = -1;
    }
    cap_teardown(d);
    d->recording = 0;
    rec_free(d);
    for (int i = 0; i < NBUF; i++) { ion_put(d->ion, &d->y[i]); ion_put(d->ion, &d->c[i]); }
    for (int i = 0; i < NCB; i++) if (d->cbmem[i]) { d->cbmem[i]->release(d->cbmem[i]); d->cbmem[i] = NULL; }
}

static int preview_setup(struct dev *d)
{
    double t0 = now_s();
    choose_sizes(d);
    const int W = d->sw, H = d->sh;
    const size_t ysz = (size_t)W * H, csz = ysz / 2;
    struct preview_stream_ops *w = d->win;
    if (w) {
        int minund = 2;
        w->get_min_undequeued_buffer_count(w, &minund);
        w->set_buffer_count(w, minund + 3);
        w->set_buffers_geometry(w, W, H, HAL_PIXEL_FORMAT_YCrCb_420_SP);
        w->set_usage(w, GRALLOC_USAGE_SW_WRITE_OFTEN);
        w->set_crop(w, 0, 0, W, H);
    }
    d->vprev = open(d->front ? FRONT_CAM_NODE : MSMCAM_CAM_NODE, O_RDWR | O_NONBLOCK);
    if (d->vprev < 0) { LOGE("open preview instance: %s", strerror(errno)); return -1; }
    struct v4l2_streamparm sp;
    memset(&sp, 0, sizeof sp);
    sp.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    sp.parm.capture.extendedmode = MSM_V4L2_EXT_CAPTURE_MODE_PREVIEW;
    if (ioctl(d->vprev, VIDIOC_S_PARM, &sp) < 0) { LOGE("S_PARM: %s", strerror(errno)); return -1; }
    uint32_t h = 0;
    struct msm_camera_v4l2_ioctl_t gio = { .id = MSM_V4L2_PID_INST_HANDLE, .len = sizeof h, .ioctl_ptr = &h };
    if (ioctl(d->vprev, MSM_CAM_V4L2_IOCTL_PRIVATE_G_CTRL, &gio) < 0 || !msmcam_handle_ok(h)) {
        LOGE("instance handle %#x unusable (%s)", h, strerror(errno));
        return -1;
    }
    if (!d->front) {
        apply_3a(d, 1);
        native(d, EXT_CAM_SET_PREVIEW_SIZE, 0, W, H);   /* jc applies it at CFG_SET_MODE (stream on) */
    }
    struct v4l2_format f;
    memset(&f, 0, sizeof f);
    f.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    f.fmt.pix_mp.width = W; f.fmt.pix_mp.height = H;
    f.fmt.pix_mp.pixelformat = V4L2_PIX_FMT_NV21;
    f.fmt.pix_mp.num_planes = 2;
    f.fmt.pix_mp.plane_fmt[0].sizeimage = ysz; f.fmt.pix_mp.plane_fmt[0].bytesperline = W;
    f.fmt.pix_mp.plane_fmt[1].sizeimage = csz; f.fmt.pix_mp.plane_fmt[1].bytesperline = W;
    if (ioctl(d->vprev, VIDIOC_S_FMT, &f) < 0) { LOGE("S_FMT: %s (is floss_camd running?)", strerror(errno)); return -1; }
    struct v4l2_requestbuffers rb = { .count = NBUF, .type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE, .memory = V4L2_MEMORY_USERPTR };
    if (ioctl(d->vprev, VIDIOC_REQBUFS, &rb) < 0 || rb.count != NBUF) { LOGE("REQBUFS: %s (%u)", strerror(errno), rb.count); return -1; }
    for (int i = 0; i < NBUF; i++)
        if (ion_get(d->ion, ALIGN4K(ysz), &d->y[i]) || ion_get(d->ion, ALIGN4K(csz), &d->c[i]) || qbuf(d, i))
            return -1;
    if (d->get_mem)
        for (int i = 0; i < NCB; i++) d->cbmem[i] = d->get_mem(-1, (size_t)d->pw * d->ph * 3 / 2, 1, d->user);
    if (!d->front && cap_setup(d)) { LOGE("still capture unavailable; preview only"); cap_teardown(d); }
    enum v4l2_buf_type bt = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    if (ioctl(d->vprev, VIDIOC_STREAMON, &bt) < 0) { LOGE("STREAMON: %s", strerror(errno)); return -1; }
    if (d->front) apply_3a(d, 1);   /* the daemon programs init values at stream on: restore ours */
    d->stop = 0;
    d->previewing = 1;
    pthread_create(&d->th, NULL, preview_thread, d);
    LOGI("preview started in %.2f s: %dx%d%s (app preview %dx%d), handle %#x, window %p", now_s() - t0, W, H,
         d->movie ? " movie mode" : "", d->pw, d->ph, h, (void *)w);
    return 0;
}

/* ---- camera_device_ops --------------------------------------------------- */
#define DEV(x) ((struct dev *)(x))

static int set_preview_window(struct camera_device *cd, struct preview_stream_ops *w)
{
    struct dev *d = DEV(cd);
    int rc = 0;
    pthread_mutex_lock(&d->lock);
    LOGI("set_preview_window %p (previewing %d)", (void *)w, d->previewing);
    if (d->previewing && w != d->win) {
        preview_teardown(d);
        d->win = w;
        if (w) { rc = preview_setup(d); if (rc) preview_teardown(d); }
    }
    else {
        d->win = w;
        if (w && d->want_preview && !d->previewing) { rc = preview_setup(d); if (rc) preview_teardown(d); }
    }
    pthread_mutex_unlock(&d->lock);
    return rc;
}

static void set_callbacks(struct camera_device *cd, camera_notify_callback n, camera_data_callback dcb,
                          camera_data_timestamp_callback dts, camera_request_memory gm, void *user)
{
    struct dev *d = DEV(cd);
    pthread_mutex_lock(&d->lock);
    d->notify_cb = n; d->data_cb = dcb; d->dts_cb = dts; d->get_mem = gm; d->user = user;
    pthread_mutex_unlock(&d->lock);
}

static void enable_msg_type(struct camera_device *cd, int32_t m) { DEV(cd)->msgs |= m; }
static void disable_msg_type(struct camera_device *cd, int32_t m) { DEV(cd)->msgs &= ~m; }
static int msg_type_enabled(struct camera_device *cd, int32_t m) { return (DEV(cd)->msgs & m) == m; }

static int start_preview(struct camera_device *cd)
{
    struct dev *d = DEV(cd);
    int rc = 0;
    pthread_mutex_lock(&d->lock);
    d->want_preview = 1;
    if (!d->previewing && d->win) { rc = preview_setup(d); if (rc) { preview_teardown(d); d->want_preview = 0; } }
    pthread_mutex_unlock(&d->lock);
    return rc;
}

static void stop_preview(struct camera_device *cd)
{
    struct dev *d = DEV(cd);
    pthread_mutex_lock(&d->lock);
    d->want_preview = 0;
    preview_teardown(d);
    pthread_mutex_unlock(&d->lock);
    LOGI("preview stopped");
}

static int preview_enabled(struct camera_device *cd) { return DEV(cd)->want_preview; }
/* frames are real YUV data (CameraSource VIDEO_BUFFER_MODE_DATA_CALLBACK_YUV) */
static int store_meta_data_in_buffers(struct camera_device *cd, int e) { (void)cd; return e ? INVALID_OPERATION : 0; }

static void rec_free(struct dev *d)
{
    for (int i = 0; i < NREC; i++) {
        if (d->rec[i]) d->rec[i]->release(d->rec[i]);
        d->rec[i] = NULL; d->rec_busy[i] = 0;
    }
}

static int start_recording(struct camera_device *cd)
{
    struct dev *d = DEV(cd);
    int vw = 0, vh = 0, rc = 0;
    pthread_mutex_lock(&d->lock);
    parse_size(p_get(&d->prm, "video-size"), &vw, &vh);
    if (!d->previewing || !d->get_mem || vw != d->sw || vh != d->sh) {
        LOGE("start_recording: %s (video %dx%d, stream %dx%d; set recording-hint before preview)",
             !d->previewing ? "preview not running" : "video size differs from the stream", vw, vh, d->sw, d->sh);
        rc = INVALID_OPERATION;
    } else {
        rec_free(d);
        for (int i = 0; i < NREC && rc == 0; i++) {
            d->rec[i] = d->get_mem(-1, (size_t)vw * vh * 3 / 2, 1, d->user);
            if (!d->rec[i] || !d->rec[i]->data) { LOGE("recording buffer %d: no memory", i); rc = -ENOMEM; }
        }
        if (rc) rec_free(d);
        else { d->rec_sent = d->rec_drops = 0; d->recording = 1; }
    }
    pthread_mutex_unlock(&d->lock);
    if (!rc) LOGI("recording started: %dx%d NV12, %d buffers", vw, vh, NREC);
    return rc;
}

static void stop_recording(struct camera_device *cd)
{
    struct dev *d = DEV(cd);
    pthread_mutex_lock(&d->lock);
    if (d->recording) LOGI("recording stopped: %u frames to encoder, %u dropped", d->rec_sent, d->rec_drops);
    d->recording = 0;
    rec_free(d);
    pthread_mutex_unlock(&d->lock);
}

static int recording_enabled(struct camera_device *cd) { return DEV(cd)->recording; }

static void release_recording_frame(struct camera_device *cd, const void *o)
{
    struct dev *d = DEV(cd);
    pthread_mutex_lock(&d->lock);
    for (int i = 0; i < NREC; i++) if (d->rec[i] && d->rec[i]->data == o) d->rec_busy[i] = 0;
    pthread_mutex_unlock(&d->lock);
}

struct af_job { struct dev *d; int wait_ms; };

static void *af_done(void *arg)
{
    struct af_job *j = arg;
    usleep(j->wait_ms * 1000);
    camera_notify_callback n = j->d->notify_cb;
    if (n && (j->d->msgs & CAMERA_MSG_FOCUS)) n(CAMERA_MSG_FOCUS, 1, 0, j->d->user);
    free(j);
    return NULL;
}

/* The jc driver offers no AF-result readback to userspace, so the focus
 * callback reports completion after the scan time, not a measured lock. */
static int auto_focus(struct camera_device *cd)
{
    struct dev *d = DEV(cd);
    int wait = 0;
    pthread_mutex_lock(&d->lock);
    if (d->af_mode == 1 || d->af_mode == 2) { native(d, EXT_CAM_AF, 0, 1, 0); wait = 800; }
    pthread_mutex_unlock(&d->lock);
    struct af_job *j = malloc(sizeof *j);
    j->d = d; j->wait_ms = wait;
    pthread_t t;
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    pthread_create(&t, &a, af_done, j);
    pthread_attr_destroy(&a);
    return 0;
}

static int cancel_auto_focus(struct camera_device *cd)
{
    struct dev *d = DEV(cd);
    pthread_mutex_lock(&d->lock);
    if (d->af_mode == 1 || d->af_mode == 2) native(d, EXT_CAM_AF, 0, 0, 0);
    pthread_mutex_unlock(&d->lock);
    return 0;
}

/* ZSL-style: preview keeps running; the ISP captures at the configured
 * 4128x3096 and encodes the JPEG (quality: jc super fine / fine / normal). */
static int take_picture(struct camera_device *cd)
{
    struct dev *d = DEV(cd);
    pthread_mutex_lock(&d->lock);
    if (d->front && d->previewing && !d->cap_pending) {
        const char *r = p_get(&d->prm, "rotation");
        d->cap_rotation = r ? ((atoi(r) % 360) + 360) % 360 : 0;
        d->t_cap = now_s();
        d->cap_pending = 1;       /* the preview thread encodes the next frame */
        d->shutter_pending = 1;
        pthread_mutex_unlock(&d->lock);
        LOGI("front snapshot requested (rotation %d)", d->cap_rotation);
        return 0;
    }
    if (!d->previewing || d->vcap < 0 || d->cap_pending) {
        LOGE("take_picture: %s", !d->previewing ? "preview not running" : d->vcap < 0 ? "no capture instance" : "busy");
        pthread_mutex_unlock(&d->lock);
        return INVALID_OPERATION;
    }
    const char *q = p_get(&d->prm, "jpeg-quality"), *r = p_get(&d->prm, "rotation");
    int qv = q ? atoi(q) : 96;
    native(d, EXT_CAM_QUALITY, 0, qv >= 90 ? 0 : qv >= 75 ? 1 : 2, 0);
    d->cap_rotation = r ? ((atoi(r) % 360) + 360) % 360 : 0;
    d->t_cap = now_s();
    d->cap_pending = 1;
    int rc = native(d, EXT_CAM_SNAPSHOT_MODE, 0, 0, 0);
    if (rc < 0) d->cap_pending = 0;
    else d->shutter_pending = 1;     /* sent by the preview thread: the caller holds the
                                        camera service's client lock, so no callback here */
    pthread_mutex_unlock(&d->lock);
    if (rc < 0) { LOGE("snapshot request refused"); return -EIO; }
    LOGI("snapshot requested (quality %d, rotation %d)", qv, d->cap_rotation);
    return 0;
}

static int cancel_picture(struct camera_device *cd)
{
    struct dev *d = DEV(cd);
    pthread_mutex_lock(&d->lock);
    d->cap_pending = d->shutter_pending = 0;
    pthread_mutex_unlock(&d->lock);
    return 0;
}

static int set_parameters(struct camera_device *cd, const char *s)
{
    struct dev *d = DEV(cd);
    struct params in = { 0 };
    p_parse(&in, s);
    int rc = 0;
    pthread_mutex_lock(&d->lock);
    const char *ps = p_get(&in, "preview-size");
    if (ps && !in_list(p_get(&d->prm, "preview-size-values"), ps)) { LOGE("preview-size %s unsupported", ps); rc = -EINVAL; }
    const char *vs = p_get(&in, "video-size");
    if (vs && !in_list(p_get(&d->prm, "video-size-values"), vs)) { LOGE("video-size %s unsupported", vs); rc = -EINVAL; }
    const char *pf = p_get(&in, "preview-format");
    if (pf && strcmp(pf, "yuv420sp")) { LOGE("preview-format %s unsupported", pf); rc = -EINVAL; }
    const char *fr = p_get(&in, "preview-fps-range");
    if (fr) {
        char want[32];
        int a = 0, b = 0;
        sscanf(fr, "%d,%d", &a, &b);
        snprintf(want, sizeof want, "(%d,%d)", a, b);
        if (!strstr(p_get(&d->prm, "preview-fps-range-values"), want)) { LOGE("fps range %s unsupported", fr); rc = -EINVAL; }
    }
    static const char *checked[][2] = {
        { "focus-mode", "focus-mode-values" }, { "whitebalance", "whitebalance-values" },
        { "flash-mode", "flash-mode-values" }, { "effect", "effect-values" }, { "iso", "iso-values" },
        { "antibanding", "antibanding-values" },
    };
    for (size_t i = 0; i < sizeof checked / sizeof checked[0]; i++) {
        const char *v = p_get(&in, checked[i][0]);
        if (v && !in_list(p_get(&d->prm, checked[i][1]), v)) { LOGE("%s %s unsupported", checked[i][0], v); rc = -EINVAL; }
    }
    const char *pic = p_get(&in, "picture-size");
    if (pic && !in_list(p_get(&d->prm, "picture-size-values"), pic)) { LOGE("picture-size %s unsupported", pic); rc = -EINVAL; }
    const char *pfm = p_get(&in, "picture-format");
    if (pfm && strcmp(pfm, "jpeg")) { LOGE("picture-format %s unsupported", pfm); rc = -EINVAL; }
    const char *zm = p_get(&in, "zoom"), *mz = p_get(&d->prm, "max-zoom");
    if (zm && (atoi(zm) < 0 || atoi(zm) > (mz ? atoi(mz) : 0))) { LOGE("zoom %s out of range", zm); rc = -EINVAL; }
    const char *ev = p_get(&in, "exposure-compensation");
    if (ev && (atoi(ev) < -4 || atoi(ev) > 4)) { LOGE("exposure-compensation %s out of range", ev); rc = -EINVAL; }
    if (rc == 0) {
        /* keep our capability lists authoritative; take the app's settings */
        for (int i = 0; i < in.n; i++)
            if (!strstr(in.k[i], "-values") && !strstr(in.k[i], "-supported") && strncmp(in.k[i], "max-", 4) &&
                strncmp(in.k[i], "min-", 4))
                p_set(&d->prm, in.k[i], in.v[i]);
        if (d->vctl >= 0) apply_3a(d, 0);
    }
    pthread_mutex_unlock(&d->lock);
    p_free(&in);
    return rc;
}

static char *get_parameters(struct camera_device *cd)
{
    struct dev *d = DEV(cd);
    pthread_mutex_lock(&d->lock);
    char *s = p_flatten(&d->prm);
    pthread_mutex_unlock(&d->lock);
    return s;
}

static void put_parameters(struct camera_device *cd, char *s) { (void)cd; free(s); }

static int send_command(struct camera_device *cd, int32_t cmd, int32_t a1, int32_t a2)
{
    (void)cd; (void)a2;
    switch (cmd) {
    case CAMERA_CMD_START_FACE_DETECTION:
    case CAMERA_CMD_STOP_FACE_DETECTION:
        return -EINVAL;     /* max-num-detected-faces-hw = 0 */
    default:
        LOGI("send_command %d (%d) accepted without action", cmd, a1);
        return 0;
    }
}

static int dump(struct camera_device *cd, int fd)
{
    struct dev *d = DEV(cd);
    dprintf(fd, "floss_camera_hal: previewing %d, msgs %#x, af %d wb %d ev %d ab %d fps %d %d-%d\n", d->previewing, d->msgs,
            d->af_mode, d->wb, d->ev, d->ab, d->fps_mode, d->fps_min, d->fps_max);
    return 0;
}

static void release(struct camera_device *cd)
{
    struct dev *d = DEV(cd);
    pthread_mutex_lock(&d->lock);
    d->want_preview = 0;
    preview_teardown(d);
    pthread_mutex_unlock(&d->lock);
}

/* ---- system torch (module API 2.4 set_torch_mode) ----------------------
 * The flashlight drives the max77693 torch LED directly, not the ISP: the HAL
 * sets camera.floss.torch (camera_prop, which mediaserver may set) and an init
 * trigger (/system/etc/init/floss_torch.rc) writes
 * /sys/class/leds/torch-sec1/brightness (sysfs_leds, which init may write).
 * While the rear camera is open, torch requests fail with -EBUSY and the
 * status is NOT_AVAILABLE (camera_common.h set_torch_mode contract). */
static const camera_module_callbacks_t *g_cbs;
static int g_torch, g_rear_open;

static void torch_write(int on)
{
    if (__system_property_set("camera.floss.torch", on ? "1" : "0")) LOGE("set camera.floss.torch failed");
    g_torch = on;
}

static void torch_status(int st)
{
    if (g_cbs && g_cbs->torch_mode_status_change) g_cbs->torch_mode_status_change(g_cbs, "0", st);
}

static int set_torch_mode(const char *id, bool enabled)
{
    if (!id || strcmp(id, "0")) return id && !strcmp(id, "1") ? -ENOSYS : -EINVAL;
    if (g_rear_open) return -EBUSY;
    torch_write(enabled);
    LOGI("torch %s", enabled ? "on" : "off");
    torch_status(enabled ? TORCH_MODE_STATUS_AVAILABLE_ON : TORCH_MODE_STATUS_AVAILABLE_OFF);
    return 0;
}

static int set_module_callbacks(const camera_module_callbacks_t *cbs)
{
    g_cbs = cbs;
    return 0;
}

static int module_init(void)
{
    torch_write(0);    /* a previous mediaserver may have left it on */
    return 0;
}

static int device_close(hw_device_t *hd)
{
    struct dev *d = (struct dev *)hd;
    release(&d->base);
    if (!d->front && d->flash == 3 && d->vctl >= 0) native(d, EXT_CAM_LED, 0, 0, 0);   /* torch off */
    if (d->vctl >= 0) close(d->vctl);      /* kernel: CLOSE -> floss_camd releases */
    if (d->ion >= 0) close(d->ion);
    p_free(&d->prm);
    pthread_mutex_destroy(&d->lock);
    free(d->base.ops);
    free(d);
    g_open = 0;
    if (!d->front) { g_rear_open = 0; torch_status(TORCH_MODE_STATUS_AVAILABLE_OFF); }
    LOGI("device closed");
    return 0;
}

static int device_open(const hw_module_t *mod, const char *name, hw_device_t **out)
{
    if (!name || (strcmp(name, "0") && strcmp(name, "1"))) return -EINVAL;
    if (g_open) return -EUSERS;
    if (!strcmp(name, "0") && g_torch) { torch_write(0); torch_status(TORCH_MODE_STATUS_AVAILABLE_OFF); }
    struct dev *d = calloc(1, sizeof *d);
    camera_device_ops_t *ops = calloc(1, sizeof *ops);
    if (!d || !ops) { free(d); free(ops); return -ENOMEM; }
    *ops = (camera_device_ops_t){
        .set_preview_window = set_preview_window, .set_callbacks = set_callbacks,
        .enable_msg_type = enable_msg_type, .disable_msg_type = disable_msg_type,
        .msg_type_enabled = msg_type_enabled, .start_preview = start_preview, .stop_preview = stop_preview,
        .preview_enabled = preview_enabled, .store_meta_data_in_buffers = store_meta_data_in_buffers,
        .start_recording = start_recording, .stop_recording = stop_recording,
        .recording_enabled = recording_enabled, .release_recording_frame = release_recording_frame,
        .auto_focus = auto_focus, .cancel_auto_focus = cancel_auto_focus, .take_picture = take_picture,
        .cancel_picture = cancel_picture, .set_parameters = set_parameters, .get_parameters = get_parameters,
        .put_parameters = put_parameters, .send_command = send_command, .release = release, .dump = dump,
    };
    d->base.common.tag = HARDWARE_DEVICE_TAG;
    d->base.common.version = CAMERA_DEVICE_API_VERSION_1_0;
    d->base.common.module = (hw_module_t *)mod;
    d->base.common.close = device_close;
    d->base.ops = ops;
    pthread_mutex_init(&d->lock, NULL);
    d->vprev = d->vcap = -1;
    for (int i = 0; i < NBUF; i++) d->y[i].fd = d->c[i].fd = -1;
    for (int i = 0; i < NCAP; i++) d->cap[i].fd = -1;
    d->front = !strcmp(name, "1");
    const char *node = d->front ? FRONT_CAM_NODE : MSMCAM_CAM_NODE;
    for (size_t i = 0; i < sizeof defaults / sizeof defaults[0]; i++) p_set(&d->prm, defaults[i][0], defaults[i][1]);
    if (d->front) {
        for (size_t i = 0; i < sizeof front_defaults / sizeof front_defaults[0]; i++)
            p_set(&d->prm, front_defaults[i][0], front_defaults[i][1]);
        f3a_init(&d->s3, 0, 50);
    }
    d->af_mode = d->wb = d->ev = d->ab = d->fps_mode = d->flash = -1;
    d->zoom = d->effect = d->iso = d->touch_x = d->touch_y = -1;
    double t0 = now_s();
    d->ion = open("/dev/ion", O_RDONLY);
    d->vctl = open(node, O_RDWR);     /* kernel: sensor power-up, OPEN -> floss_camd */
    if (d->ion < 0 || d->vctl < 0) {
        LOGE("open: ion %d (%s), %s %d", d->ion, d->ion < 0 ? strerror(errno) : "ok", node, d->vctl);
        if (d->ion >= 0) close(d->ion);
        if (d->vctl >= 0) close(d->vctl);
        p_free(&d->prm);
        free(ops);
        free(d);
        return -ENODEV;
    }
    g_open = 1;
    if (!d->front) { g_rear_open = 1; torch_status(TORCH_MODE_STATUS_NOT_AVAILABLE); }
    LOGI("camera %s opened in %.2f s (FLOSS HAL: preview, %s stills, recording)", name, now_s() - t0,
         d->front ? "FLOSS 3A + Skia JPEG" : "ISP JPEG");
    *out = &d->base.common;
    return 0;
}

/* ---- module ------------------------------------------------------------ */
static int get_number_of_cameras(void) { return 2; }

static int get_camera_info(int id, struct camera_info *info)
{
    if (id != 0 && id != 1) return -EINVAL;
    memset(info, 0, sizeof *info);
    info->facing = id ? CAMERA_FACING_FRONT : CAMERA_FACING_BACK;
    info->orientation = id ? 270 : 90;   /* stock HAL reports 90 / 270 (dumpsys media.camera) */
    info->device_version = CAMERA_DEVICE_API_VERSION_1_0;
    info->resource_cost = 100;
    return 0;
}

static struct hw_module_methods_t methods = { .open = device_open };

__attribute__((visibility("default"))) camera_module_t HAL_MODULE_INFO_SYM = {
    .common = {
        .tag = HARDWARE_MODULE_TAG,
        .module_api_version = CAMERA_MODULE_API_VERSION_2_4,
        .hal_api_version = HARDWARE_HAL_API_VERSION,
        .id = CAMERA_HARDWARE_MODULE_ID,
        .name = "FLOSS jflte camera HAL (floss_camd)",
        .author = "cleanroom, GPL-2.0-only",
        .methods = &methods,
    },
    .get_number_of_cameras = get_number_of_cameras,
    .get_camera_info = get_camera_info,
    .set_callbacks = set_module_callbacks,
    .set_torch_mode = set_torch_mode,
    .init = module_init,
};
