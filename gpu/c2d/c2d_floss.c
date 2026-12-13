/*
 * FLOSS libC2D2.so for APQ8064 (jflte): the C2D 2.0 subset used by
 * libc2dcolorconvert (OMX video encoder RGBA -> NV12, OMX video decoder
 * 64x32-tiled NV12 -> linear), implemented on the CPU.
 *
 * Copyright (C) 2026 Foad S. Farimani
 * SPDX-License-Identifier: LGPL-2.1-or-later
 *
 * Interface: the C2D 2.0 API as declared in CAF's BSD-licensed c2d2.h
 * (hardware/qcom/display, libcopybit). Tiled layout: VLC
 * modules/codec/omxil/qcom.c (LGPL-2.1+). Cache maintenance: ION ioctls
 * of the GPL msm kernel (drivers/gpu/ion/msm/msm_ion.c).
 *
 * Not exported on purpose: c2dGetDriverCapabilities, c2dCreateFenceFD and
 * c2dFillSurface, so copybit (a composition accelerator) keeps declining to
 * load and the HWC composes with the GPU (Mesa).
 */
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <android/log.h>

#define TAG "C2D-floss"
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, TAG, __VA_ARGS__)
#define API __attribute__((visibility("default")))

typedef uint32_t uint32;
typedef int32_t int32;
typedef void *c2d_ts_handle;

enum { C2D_STATUS_OK = 0, C2D_STATUS_NOT_SUPPORTED = 1, C2D_STATUS_OUT_OF_MEMORY = 2,
       C2D_STATUS_INVALID_PARAM = 3, C2D_STATUS_SURFACE_IN_USE = 4 };
typedef int C2D_STATUS;

#define FMT_SWAP_ENDIAN   (1u << 9)
#define FMT_DISABLE_ALPHA (1u << 13)
#define FMT_MACROTILED    (1u << 16)
#define FMT_SWAP_RB       (1u << 18)
#define FMT_BASE(f)       ((f) & 0xff)

enum { RGB565 = 11, ARGB8888 = 16, RGBA8888 = 20,
       NV12 = 152, NV21 = 162, YV12 = 172, I420 = 173 };

enum { SURF_RGB_HOST = 1, SURF_RGB_EXT = 2, SURF_YUV_HOST = 3, SURF_YUV_EXT = 4 };

#define SRC_RECT_BIT    (1u << 0)
#define MIRROR_H_BIT    (1u << 1)
#define MIRROR_V_BIT    (1u << 2)
#define SRC_TILE_BIT    (1u << 3)
#define TGT_RECT_BIT    (1u << 4)
#define ROTATE_BIT      (1u << 5)
#define SCISSOR_BIT     (1u << 6)
#define MASK_BIT        (1u << 7)
#define COLOR_KEY_BIT   (1u << 9)
#define BLEND_NONE      (1u << 25)
#define BLEND_SRC       (1u << 20)
#define BLEND_MASK      (0x1fu << 20)
#define OVERRIDE_ROT    (1u << 27)

typedef struct {
    uint32 format, width, height;
    void *buffer, *phys;
    int32 stride;
} C2D_RGB_SURFACE_DEF;

typedef struct {
    uint32 format, width, height;
    void *plane0, *phys0; int32 stride0;
    void *plane1, *phys1; int32 stride1;
    void *plane2, *phys2; int32 stride2;
} C2D_YUV_SURFACE_DEF;

typedef struct { int32 x, y, width, height; } C2D_RECT;

typedef struct C2D_OBJECT_STR {
    uint32 surface_id, fg_color, bg_color, palette_id, config_mask;
    C2D_RECT source_rect, target_rect;
    int32 rot_orig_x, rot_orig_y, rotation;
    C2D_RECT scissor_rect;
    uint32 mask_surface_id, global_alpha, color_key;
    struct C2D_OBJECT_STR *next;
} C2D_OBJECT;

/* ---- ION cache maintenance (msm 3.4 ABI) ---- */
struct ion_flush_data { void *handle; int fd; void *vaddr; unsigned offset; unsigned length; };
#define ION_IOC_MSM_CLEAN      _IOWR('M', 0, struct ion_flush_data)
#define ION_IOC_MSM_INV        _IOWR('M', 1, struct ion_flush_data)
#define ION_IOC_LEGACY_CLEAN   _IOWR('I', 7, struct ion_flush_data)
#define ION_IOC_LEGACY_INV     _IOWR('I', 8, struct ion_flush_data)

/* ---- state ---- */
#define MAX_SURF 64
#define MAX_MAP  64

struct surf {
    int used, yuv;
    uint32 bits;
    union { C2D_RGB_SURFACE_DEF rgb; C2D_YUV_SURFACE_DEF yuv; } d;
};
struct map { void *token; int fd; void *host; uint32 len; };

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static struct surf surfs[MAX_SURF + 1];
static struct map maps[MAX_MAP];
static uintptr_t next_token = 0x10000000;
static int ion_fd = -2;

static void cache_op(const void *p, int clean)
{
    if (ion_fd == -2)
        ion_fd = open("/dev/ion", O_RDONLY | O_CLOEXEC);
    if (ion_fd < 0 || !p)
        return;
    for (int i = 0; i < MAX_MAP; i++) {
        struct map *m = &maps[i];
        if (!m->token || m->fd < 0)
            continue;
        if ((const uint8_t *)p < (uint8_t *)m->host || (const uint8_t *)p >= (uint8_t *)m->host + m->len)
            continue;
        struct ion_flush_data f = { NULL, m->fd, m->host, 0, m->len };
        if (ioctl(ion_fd, clean ? ION_IOC_MSM_CLEAN : ION_IOC_MSM_INV, &f) < 0 && errno == ENOTTY)
            ioctl(ion_fd, clean ? ION_IOC_LEGACY_CLEAN : ION_IOC_LEGACY_INV, &f);
        return;
    }
}

static int fmt_ok(int yuv, uint32 f)
{
    if (yuv) {
        switch (FMT_BASE(f)) {
        case NV12: case NV21: case YV12: case I420: return 1;
        }
        return 0;
    }
    if (f & FMT_MACROTILED)
        return 0;
    switch (FMT_BASE(f)) {
    case RGB565: case ARGB8888: case RGBA8888: return 1;
    }
    return 0;
}

static C2D_STATUS set_def(struct surf *s, uint32 type, const void *def)
{
    int yuv = (type & 7) == SURF_YUV_HOST || (type & 7) == SURF_YUV_EXT;
    if ((type & 7) == SURF_RGB_EXT || (type & 7) == SURF_YUV_EXT)
        return C2D_STATUS_NOT_SUPPORTED;
    if (yuv) {
        const C2D_YUV_SURFACE_DEF *y = def;
        if (!fmt_ok(1, y->format) || !y->width || !y->height)
            return C2D_STATUS_NOT_SUPPORTED;
        s->d.yuv = *y;
    } else {
        const C2D_RGB_SURFACE_DEF *r = def;
        if (!fmt_ok(0, r->format) || !r->width || !r->height)
            return C2D_STATUS_NOT_SUPPORTED;
        s->d.rgb = *r;
    }
    s->yuv = yuv;
    return C2D_STATUS_OK;
}

API C2D_STATUS c2dCreateSurface(uint32 *id, uint32 bits, uint32 type, void *def)
{
    if (!id || !def)
        return C2D_STATUS_INVALID_PARAM;
    pthread_mutex_lock(&lock);
    for (uint32 i = 1; i <= MAX_SURF; i++) {
        if (surfs[i].used)
            continue;
        C2D_STATUS st = set_def(&surfs[i], type, def);
        if (st == C2D_STATUS_OK) {
            surfs[i].used = 1;
            surfs[i].bits = bits;
            *id = i;
        }
        pthread_mutex_unlock(&lock);
        return st;
    }
    pthread_mutex_unlock(&lock);
    return C2D_STATUS_OUT_OF_MEMORY;
}

API C2D_STATUS c2dUpdateSurface(uint32 id, uint32 bits, uint32 type, void *def)
{
    (void)bits;
    if (!id || id > MAX_SURF || !def)
        return C2D_STATUS_INVALID_PARAM;
    pthread_mutex_lock(&lock);
    C2D_STATUS st = surfs[id].used ? set_def(&surfs[id], type, def) : C2D_STATUS_INVALID_PARAM;
    pthread_mutex_unlock(&lock);
    return st;
}

API C2D_STATUS c2dQuerySurface(uint32 id, uint32 *bits, uint32 *type, uint32 *w, uint32 *h, uint32 *fmt)
{
    if (!id || id > MAX_SURF || !surfs[id].used)
        return C2D_STATUS_INVALID_PARAM;
    struct surf *s = &surfs[id];
    if (bits) *bits = s->bits;
    if (type) *type = s->yuv ? SURF_YUV_HOST : SURF_RGB_HOST;
    if (w) *w = s->yuv ? s->d.yuv.width : s->d.rgb.width;
    if (h) *h = s->yuv ? s->d.yuv.height : s->d.rgb.height;
    if (fmt) *fmt = s->yuv ? s->d.yuv.format : s->d.rgb.format;
    return C2D_STATUS_OK;
}

API C2D_STATUS c2dDestroySurface(uint32 id)
{
    if (!id || id > MAX_SURF)
        return C2D_STATUS_INVALID_PARAM;
    pthread_mutex_lock(&lock);
    memset(&surfs[id], 0, sizeof surfs[id]);
    pthread_mutex_unlock(&lock);
    return C2D_STATUS_OK;
}

API C2D_STATUS c2dMapAddr(int fd, void *host, uint32 len, uint32 off, uint32 flags, void **gpuaddr)
{
    (void)off; (void)flags;
    if (!gpuaddr)
        return C2D_STATUS_INVALID_PARAM;
    pthread_mutex_lock(&lock);
    for (int i = 0; i < MAX_MAP; i++) {
        if (maps[i].token)
            continue;
        next_token += (len + 0xfff) & ~0xfffu;
        if (next_token >= 0xf0000000u)
            next_token = 0x10000000;
        maps[i] = (struct map){ (void *)next_token, fd, host, len };
        *gpuaddr = maps[i].token;
        pthread_mutex_unlock(&lock);
        return C2D_STATUS_OK;
    }
    pthread_mutex_unlock(&lock);
    return C2D_STATUS_OUT_OF_MEMORY;
}

API C2D_STATUS c2dUnMapAddr(void *gpuaddr)
{
    pthread_mutex_lock(&lock);
    for (int i = 0; i < MAX_MAP; i++) {
        if (maps[i].token == gpuaddr) {
            memset(&maps[i], 0, sizeof maps[i]);
            pthread_mutex_unlock(&lock);
            return C2D_STATUS_OK;
        }
    }
    pthread_mutex_unlock(&lock);
    return C2D_STATUS_INVALID_PARAM;
}

/* ---- pixel helpers: BT.601 limited range ---- */
static inline uint8_t clamp8(int v) { return v < 0 ? 0 : v > 255 ? 255 : v; }
static inline uint8_t rgb_y(int r, int g, int b) { return ((66 * r + 129 * g + 25 * b + 128) >> 8) + 16; }
static inline uint8_t rgb_u(int r, int g, int b) { return ((-38 * r - 74 * g + 112 * b + 128) >> 8) + 128; }
static inline uint8_t rgb_v(int r, int g, int b) { return ((112 * r - 94 * g - 18 * b + 128) >> 8) + 128; }
static inline void yuv_rgb(int y, int u, int v, uint8_t *rgb)
{
    int c = 298 * (y - 16), d = u - 128, e = v - 128;
    rgb[0] = clamp8((c + 409 * e + 128) >> 8);
    rgb[1] = clamp8((c - 100 * d - 208 * e + 128) >> 8);
    rgb[2] = clamp8((c + 516 * d + 128) >> 8);
}

/* byte offsets of R,G,B,A inside one pixel in memory (little-endian) */
static void rgb_layout(uint32 f, int *bpp, int o[4])
{
    int swap = !!(f & FMT_SWAP_ENDIAN);
    if (FMT_BASE(f) == RGB565) {
        *bpp = 2;
        o[0] = o[1] = o[2] = o[3] = 0;
        return;
    }
    *bpp = 4;
    if (FMT_BASE(f) == RGBA8888) {          /* word MSB..LSB: R G B A */
        int le[4] = { 3, 2, 1, 0 }, be[4] = { 0, 1, 2, 3 };
        memcpy(o, swap ? be : le, sizeof le);
    } else {                                /* ARGB: A R G B */
        int le[4] = { 2, 1, 0, 3 }, be[4] = { 1, 2, 3, 0 };
        memcpy(o, swap ? be : le, sizeof le);
    }
    if (f & FMT_SWAP_RB) { int t = o[0]; o[0] = o[2]; o[2] = t; }
}

static inline void rd_rgb(const uint8_t *p, uint32 f, int bpp, const int *o, uint8_t *c)
{
    if (bpp == 2) {
        uint16_t v = p[0] | p[1] << 8;
        if (f & FMT_SWAP_ENDIAN) v = (uint16_t)(v << 8 | v >> 8);
        int r = v >> 11, g = (v >> 5) & 63, b = v & 31;
        c[0] = r << 3 | r >> 2; c[1] = g << 2 | g >> 4; c[2] = b << 3 | b >> 2; c[3] = 255;
        if (f & FMT_SWAP_RB) { uint8_t t = c[0]; c[0] = c[2]; c[2] = t; }
        return;
    }
    c[0] = p[o[0]]; c[1] = p[o[1]]; c[2] = p[o[2]];
    c[3] = (f & FMT_DISABLE_ALPHA) ? 255 : p[o[3]];
}

static inline void wr_rgb(uint8_t *p, uint32 f, int bpp, const int *o, const uint8_t *c)
{
    if (bpp == 2) {
        uint8_t r = c[0], b = c[2];
        if (f & FMT_SWAP_RB) { r = c[2]; b = c[0]; }
        uint16_t v = (r >> 3) << 11 | (c[1] >> 2) << 5 | b >> 3;
        if (f & FMT_SWAP_ENDIAN) v = (uint16_t)(v << 8 | v >> 8);
        p[0] = v; p[1] = v >> 8;
        return;
    }
    p[o[0]] = c[0]; p[o[1]] = c[1]; p[o[2]] = c[2]; p[o[3]] = c[3];
}

/* ---- planar YUV access (linear or 64x32 macrotiled NV12) ---- */
struct yuvp { uint8_t *y, *u, *v; int ys, cs, cstep; };

static void yuv_planes(const C2D_YUV_SURFACE_DEF *d, struct yuvp *p)
{
    p->y = d->plane0; p->ys = d->stride0;
    switch (FMT_BASE(d->format)) {
    case NV12: p->u = d->plane1; p->v = (uint8_t *)d->plane1 + 1; p->cs = d->stride1; p->cstep = 2; break;
    case NV21: p->v = d->plane1; p->u = (uint8_t *)d->plane1 + 1; p->cs = d->stride1; p->cstep = 2; break;
    case I420: p->u = d->plane1; p->v = d->plane2; p->cs = d->stride1; p->cstep = 1; break;
    case YV12: p->v = d->plane1; p->u = d->plane2; p->cs = d->stride1; p->cstep = 1; break;
    }
}

#define TILE_W 64
#define TILE_H 32
#define TILE_SZ (TILE_W * TILE_H)

static size_t tile_pos(size_t x, size_t y, size_t w, size_t h)
{
    size_t flim = x + (y & ~1u) * w;
    if (y & 1)
        flim += (x & ~3u) + 2;
    else if ((h & 1) == 0 || y != h - 1)
        flim += (x + 2) & ~3u;
    return flim;
}

/* 64x32-tiled NV12 (QOMX ...64x32Tile2m8ka) -> linear NV12 in tmp */
static void detile(const C2D_YUV_SURFACE_DEF *d, uint8_t *ly, uint8_t *luv, size_t pitch)
{
    size_t width = d->width, height = d->height;
    const uint8_t *src = d->plane0, *chroma = d->plane1;
    const size_t tw = (width - 1) / TILE_W + 1, twa = (tw + 1) & ~1u;
    const size_t thl = (height - 1) / TILE_H + 1, thc = (height / 2 - 1) / TILE_H + 1;
    for (size_t y = 0; y < thl; y++) {
        size_t row_w = width;
        for (size_t x = 0; x < tw; x++) {
            const uint8_t *sl = src + tile_pos(x, y, twa, thl) * TILE_SZ;
            const uint8_t *sc = chroma + tile_pos(x, y / 2, twa, thc) * TILE_SZ;
            if (y & 1)
                sc += TILE_SZ / 2;
            size_t w = row_w > TILE_W ? TILE_W : row_w;
            size_t h = height > TILE_H ? TILE_H : height;
            size_t li = y * TILE_H * pitch + x * TILE_W;
            size_t ci = (y * TILE_H / 2) * pitch + x * TILE_W;
            for (h /= 2; h--; ) {
                memcpy(ly + li, sl, w); sl += TILE_W; li += pitch;
                memcpy(ly + li, sl, w); sl += TILE_W; li += pitch;
                memcpy(luv + ci, sc, w); sc += TILE_W; ci += pitch;
            }
            row_w -= TILE_W;
        }
        height -= TILE_H;
    }
}

/* ---- blit ---- */
struct view {                   /* a readable/writable surface */
    int yuv; uint32 fmt; int w, h;
    uint8_t *rgb; int rs, bpp, o[4];
    struct yuvp p;
};

static void make_view(const struct surf *s, struct view *v)
{
    memset(v, 0, sizeof *v);
    v->yuv = s->yuv;
    if (s->yuv) {
        v->fmt = s->d.yuv.format; v->w = s->d.yuv.width; v->h = s->d.yuv.height;
        yuv_planes(&s->d.yuv, &v->p);
    } else {
        v->fmt = s->d.rgb.format; v->w = s->d.rgb.width; v->h = s->d.rgb.height;
        v->rgb = s->d.rgb.buffer; v->rs = s->d.rgb.stride;
        rgb_layout(v->fmt, &v->bpp, v->o);
    }
}

/* fast path: same-size RGB(A) -> 4:2:0 YUV, 2x2 chroma average */
static void rgb_to_yuv420(const struct view *s, const struct view *t, int sx, int sy, int tx, int ty, int w, int h)
{
    for (int j = 0; j + 1 < h + 1; j += 2) {
        int rows = (j + 1 < h) ? 2 : 1;
        const uint8_t *r0 = s->rgb + (size_t)(sy + j) * s->rs + (size_t)sx * s->bpp;
        const uint8_t *r1 = r0 + (rows == 2 ? s->rs : 0);
        uint8_t *y0 = t->p.y + (size_t)(ty + j) * t->p.ys + tx;
        uint8_t *y1 = y0 + (rows == 2 ? t->p.ys : 0);
        size_t co = (size_t)((ty + j) / 2) * t->p.cs + (size_t)(tx / 2) * t->p.cstep;
        uint8_t *u = t->p.u + co, *v = t->p.v + co;
        for (int i = 0; i < w; i += 2) {
            uint8_t c[4][4];
            int cols = (i + 1 < w) ? 2 : 1;
            rd_rgb(r0 + i * s->bpp, s->fmt, s->bpp, s->o, c[0]);
            rd_rgb(r0 + (i + cols - 1) * s->bpp, s->fmt, s->bpp, s->o, c[1]);
            rd_rgb(r1 + i * s->bpp, s->fmt, s->bpp, s->o, c[2]);
            rd_rgb(r1 + (i + cols - 1) * s->bpp, s->fmt, s->bpp, s->o, c[3]);
            y0[i] = rgb_y(c[0][0], c[0][1], c[0][2]);
            if (cols == 2) y0[i + 1] = rgb_y(c[1][0], c[1][1], c[1][2]);
            if (rows == 2) {
                y1[i] = rgb_y(c[2][0], c[2][1], c[2][2]);
                if (cols == 2) y1[i + 1] = rgb_y(c[3][0], c[3][1], c[3][2]);
            }
            int r = (c[0][0] + c[1][0] + c[2][0] + c[3][0] + 2) >> 2;
            int g = (c[0][1] + c[1][1] + c[2][1] + c[3][1] + 2) >> 2;
            int b = (c[0][2] + c[1][2] + c[2][2] + c[3][2] + 2) >> 2;
            u[(i / 2) * t->p.cstep] = rgb_u(r, g, b);
            v[(i / 2) * t->p.cstep] = rgb_v(r, g, b);
        }
    }
}

static void fetch(const struct view *s, int x, int y, uint8_t *c, int want_yuv)
{
    if (s->yuv) {
        int Y = s->p.y[(size_t)y * s->p.ys + x];
        size_t co = (size_t)(y / 2) * s->p.cs + (size_t)(x / 2) * s->p.cstep;
        int U = s->p.u[co], V = s->p.v[co];
        if (want_yuv) { c[0] = Y; c[1] = U; c[2] = V; c[3] = 255; }
        else { yuv_rgb(Y, U, V, c); c[3] = 255; }
    } else {
        rd_rgb(s->rgb + (size_t)y * s->rs + (size_t)x * s->bpp, s->fmt, s->bpp, s->o, c);
        if (want_yuv) {
            int r = c[0], g = c[1], b = c[2];
            c[0] = rgb_y(r, g, b); c[1] = rgb_u(r, g, b); c[2] = rgb_v(r, g, b);
        }
    }
}

/* generic: nearest-neighbour scaling, any supported source/target pair */
static void generic(const struct view *s, const struct view *t,
                    int sx, int sy, int sw, int sh, int tx, int ty, int tw, int th,
                    int mh, int mv)
{
    for (int j = 0; j < th; j++) {
        int yy = sy + (int)(((int64_t)(mv ? th - 1 - j : j) * sh + sh / 2) / th);
        if (yy >= sy + sh) yy = sy + sh - 1;
        for (int i = 0; i < tw; i++) {
            int xx = sx + (int)(((int64_t)(mh ? tw - 1 - i : i) * sw + sw / 2) / tw);
            if (xx >= sx + sw) xx = sx + sw - 1;
            uint8_t c[4];
            fetch(s, xx, yy, c, t->yuv);
            int X = tx + i, Y = ty + j;
            if (t->yuv) {
                t->p.y[(size_t)Y * t->p.ys + X] = c[0];
                if (!(X & 1) && !(Y & 1)) {
                    size_t co = (size_t)(Y / 2) * t->p.cs + (size_t)(X / 2) * t->p.cstep;
                    t->p.u[co] = c[1];
                    t->p.v[co] = c[2];
                }
            } else {
                wr_rgb(t->rgb + (size_t)Y * t->rs + (size_t)X * t->bpp, t->fmt, t->bpp, t->o, c);
            }
        }
    }
}

static int clip(int *a, int *len, int lo, int hi, int *b)
{
    if (*a < lo) { int d = lo - *a; *a += d; if (b) *b += d; *len -= d; }
    if (*a + *len > hi) *len = hi - *a;
    return *len > 0;
}

static C2D_STATUS draw_one(struct surf *ts, uint32 tcfg, C2D_RECT *tscissor, const C2D_OBJECT *ob)
{
    uint32 cfg = ob->config_mask;
    if (!ob->surface_id || ob->surface_id > MAX_SURF || !surfs[ob->surface_id].used)
        return C2D_STATUS_INVALID_PARAM;
    if (cfg & (ROTATE_BIT | MASK_BIT | SRC_TILE_BIT | COLOR_KEY_BIT | OVERRIDE_ROT))
        return C2D_STATUS_NOT_SUPPORTED;
    if (tcfg & 0xfc)            /* rotation, masks, colour key on the target */
        return C2D_STATUS_NOT_SUPPORTED;
    uint32 blend = cfg & BLEND_MASK;
    if (!(cfg & BLEND_NONE) && blend != BLEND_SRC) {
        /* blending: only allowed when the source has no alpha to blend */
        const struct surf *ss = &surfs[ob->surface_id];
        if (!ss->yuv && FMT_BASE(ss->d.rgb.format) != RGB565 && !(ss->d.rgb.format & FMT_DISABLE_ALPHA))
            return C2D_STATUS_NOT_SUPPORTED;
    }

    struct surf *ss = &surfs[ob->surface_id];
    struct view s, t;
    make_view(ss, &s);
    make_view(ts, &t);

    uint8_t *tmp = NULL;
    if (ss->yuv && (ss->d.yuv.format & FMT_MACROTILED)) {
        size_t pitch = (s.w + 15) & ~15u, ysz = pitch * (size_t)((s.h + 31) & ~31u);
        tmp = malloc(ysz + ysz / 2);
        if (!tmp)
            return C2D_STATUS_OUT_OF_MEMORY;
        cache_op(ss->d.yuv.plane0, 0);
        detile(&ss->d.yuv, tmp, tmp + ysz, pitch);
        s.fmt = NV12;
        s.p = (struct yuvp){ tmp, tmp + ysz, tmp + ysz + 1, (int)pitch, (int)pitch, 2 };
    } else {
        cache_op(ss->yuv ? ss->d.yuv.plane0 : ss->d.rgb.buffer, 0);
    }

    int sx = 0, sy = 0, sw = s.w, sh = s.h;
    if (cfg & SRC_RECT_BIT) {
        sx = ob->source_rect.x >> 16; sy = ob->source_rect.y >> 16;
        sw = ob->source_rect.width >> 16; sh = ob->source_rect.height >> 16;
    }
    int tx = 0, ty = 0, tw = t.w, th = t.h;
    if (cfg & TGT_RECT_BIT) {
        tx = ob->target_rect.x >> 16; ty = ob->target_rect.y >> 16;
        tw = ob->target_rect.width >> 16; th = ob->target_rect.height >> 16;
    }
    int mh = !!(cfg & MIRROR_H_BIT) ^ !!(tcfg & 1), mv = !!(cfg & MIRROR_V_BIT) ^ !!(tcfg & 2);

    int ok = clip(&sx, &sw, 0, s.w, NULL) && clip(&sy, &sh, 0, s.h, NULL);
    int sc_x0 = 0, sc_y0 = 0, sc_x1 = t.w, sc_y1 = t.h;
    C2D_RECT *sc = (cfg & SCISSOR_BIT) ? (C2D_RECT *)&ob->scissor_rect : tscissor;
    if (sc) {
        sc_x0 = sc->x; sc_y0 = sc->y; sc_x1 = sc->x + sc->width; sc_y1 = sc->y + sc->height;
        if (sc_x0 < 0) sc_x0 = 0;
        if (sc_y0 < 0) sc_y0 = 0;
        if (sc_x1 > t.w) sc_x1 = t.w;
        if (sc_y1 > t.h) sc_y1 = t.h;
    }

    if (ok && tw > 0 && th > 0) {
        int same = sw == tw && sh == th && !mh && !mv;
        int ctx = tx, cty = ty, ctw = tw, cth = th;
        int inside = ctx >= sc_x0 && cty >= sc_y0 && ctx + ctw <= sc_x1 && cty + cth <= sc_y1;
        if (same && inside && !s.yuv && t.yuv && !(tx & 1) && !(ty & 1)) {
            rgb_to_yuv420(&s, &t, sx, sy, tx, ty, tw, th);
        } else if (same && inside && s.yuv && t.yuv && !(sx & 1) && !(sy & 1) && !(tx & 1) && !(ty & 1)) {
            for (int j = 0; j < th; j++)
                memcpy(t.p.y + (size_t)(ty + j) * t.p.ys + tx, s.p.y + (size_t)(sy + j) * s.p.ys + sx, tw);
            for (int j = 0; j < (th + 1) / 2; j++) {
                const uint8_t *su = s.p.u + (size_t)(sy / 2 + j) * s.p.cs + (size_t)(sx / 2) * s.p.cstep;
                const uint8_t *sv = s.p.v + (size_t)(sy / 2 + j) * s.p.cs + (size_t)(sx / 2) * s.p.cstep;
                uint8_t *tu = t.p.u + (size_t)(ty / 2 + j) * t.p.cs + (size_t)(tx / 2) * t.p.cstep;
                uint8_t *tv = t.p.v + (size_t)(ty / 2 + j) * t.p.cs + (size_t)(tx / 2) * t.p.cstep;
                if (s.p.cstep == 2 && t.p.cstep == 2 && su + 1 == sv && tu + 1 == tv) {
                    memcpy(tu, su, (size_t)((tw + 1) / 2) * 2);
                } else {
                    for (int i = 0; i < (tw + 1) / 2; i++) {
                        tu[i * t.p.cstep] = su[i * s.p.cstep];
                        tv[i * t.p.cstep] = sv[i * s.p.cstep];
                    }
                }
            }
        } else {
            /* clip the target rect to the scissor, keeping the scale */
            int x0 = tx > sc_x0 ? tx : sc_x0, y0 = ty > sc_y0 ? ty : sc_y0;
            int x1 = tx + tw < sc_x1 ? tx + tw : sc_x1, y1 = ty + th < sc_y1 ? ty + th : sc_y1;
            if (x1 > x0 && y1 > y0) {
                if (x0 == tx && y0 == ty && x1 == tx + tw && y1 == ty + th) {
                    generic(&s, &t, sx, sy, sw, sh, tx, ty, tw, th, mh, mv);
                } else {
                    /* walk the full rect but only write inside the clip */
                    for (int j = y0; j < y1; j++) {
                        int jj = j - ty;
                        int yy = sy + (int)(((int64_t)(mv ? th - 1 - jj : jj) * sh + sh / 2) / th);
                        if (yy >= sy + sh) yy = sy + sh - 1;
                        for (int i = x0; i < x1; i++) {
                            int ii = i - tx;
                            int xx = sx + (int)(((int64_t)(mh ? tw - 1 - ii : ii) * sw + sw / 2) / tw);
                            if (xx >= sx + sw) xx = sx + sw - 1;
                            uint8_t c[4];
                            fetch(&s, xx, yy, c, t.yuv);
                            if (t.yuv) {
                                t.p.y[(size_t)j * t.p.ys + i] = c[0];
                                if (!(i & 1) && !(j & 1)) {
                                    size_t co = (size_t)(j / 2) * t.p.cs + (size_t)(i / 2) * t.p.cstep;
                                    t.p.u[co] = c[1];
                                    t.p.v[co] = c[2];
                                }
                            } else {
                                wr_rgb(t.rgb + (size_t)j * t.rs + (size_t)i * t.bpp, t.fmt, t.bpp, t.o, c);
                            }
                        }
                    }
                }
            }
        }
    }
    free(tmp);
    cache_op(ts->yuv ? ts->d.yuv.plane0 : ts->d.rgb.buffer, 1);
    return C2D_STATUS_OK;
}

API C2D_STATUS c2dDraw(uint32 target, uint32 tcfg, C2D_RECT *scissor, uint32 mask, uint32 ckey,
                       C2D_OBJECT *objs, uint32 n)
{
    (void)ckey;
    if (!target || target > MAX_SURF || mask)
        return mask ? C2D_STATUS_NOT_SUPPORTED : C2D_STATUS_INVALID_PARAM;
    pthread_mutex_lock(&lock);
    C2D_STATUS st = surfs[target].used ? C2D_STATUS_OK : C2D_STATUS_INVALID_PARAM;
    for (uint32 i = 0; st == C2D_STATUS_OK && objs && i < n; i++)
        st = draw_one(&surfs[target], tcfg, scissor, &objs[i]);
    pthread_mutex_unlock(&lock);
    if (st != C2D_STATUS_OK)
        LOGE("c2dDraw: status %d", st);
    return st;
}

/* drawing is synchronous: everything is complete when c2dDraw returns */
API C2D_STATUS c2dFlush(uint32 target, c2d_ts_handle *ts) { (void)target; if (ts) *ts = (c2d_ts_handle)1; return C2D_STATUS_OK; }
API C2D_STATUS c2dFinish(uint32 target) { (void)target; return C2D_STATUS_OK; }
API C2D_STATUS c2dWaitTimestamp(c2d_ts_handle ts) { (void)ts; return C2D_STATUS_OK; }

API C2D_STATUS c2dReadSurface(uint32 id, uint32 type, void *def, int32 x, int32 y)
{
    (void)type; (void)def; (void)x; (void)y;
    if (!id || id > MAX_SURF)
        return C2D_STATUS_INVALID_PARAM;
    return C2D_STATUS_NOT_SUPPORTED;
}
