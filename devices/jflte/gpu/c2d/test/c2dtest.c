/* SPDX-License-Identifier: LGPL-2.1-or-later */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <dlfcn.h>
typedef int (*cs_t)(uint32_t *, uint32_t, uint32_t, void *);
typedef int (*us_t)(uint32_t, uint32_t, uint32_t, void *);
typedef int (*draw_t)(uint32_t, uint32_t, void *, uint32_t, uint32_t, void *, uint32_t);
typedef int (*map_t)(int, void *, uint32_t, uint32_t, uint32_t, void **);
typedef int (*unmap_t)(void *);
typedef struct { uint32_t format, width, height; void *buffer, *phys; int32_t stride; } RGB;
typedef struct { uint32_t format, width, height; void *plane0, *phys0; int32_t stride0; void *plane1, *phys1; int32_t stride1; void *plane2, *phys2; int32_t stride2; } YUV;
typedef struct { int32_t x, y, w, h; } R;
typedef struct { uint32_t sid, fg, bg, pal, cfg; R s, t; int32_t rx, ry, rot; R sc; uint32_t m, ga, ck; void *next; } OBJ;
#define AL(x, a) (((x) + (a) - 1) & ~((a) - 1))
static size_t tile_pos(size_t x, size_t y, size_t w, size_t h)
{ size_t f = x + (y & ~1u) * w; if (y & 1) f += (x & ~3u) + 2; else if ((h & 1) == 0 || y != h - 1) f += (x + 2) & ~3u; return f; }
int main(int argc, char **argv)
{
    void *h = dlopen(argc > 1 ? argv[1] : "libC2D2.so", RTLD_NOW);
    if (!h) { printf("dlopen: %s\n", dlerror()); return 1; }
    cs_t cs = dlsym(h, "c2dCreateSurface"); us_t us = dlsym(h, "c2dUpdateSurface");
    draw_t draw = dlsym(h, "c2dDraw"); map_t map = dlsym(h, "c2dMapAddr"); unmap_t unmap = dlsym(h, "c2dUnMapAddr");
    int (*fin)(uint32_t) = dlsym(h, "c2dFinish");
    if (!cs || !us || !draw || !map || !unmap || !fin) { printf("missing symbols\n"); return 1; }
    printf("copybit-only symbols exported: %s\n", dlsym(h, "c2dFillSurface") || dlsym(h, "c2dCreateFenceFD") || dlsym(h, "c2dGetDriverCapabilities") ? "yes" : "no");
    int fail = 0;
    /* 1. RGBA8888 (Android byte order) -> NV12_2K, as the encoder does, w=720 h=1280 stride 736 */
    {
        int w = 718, hh = 1278, st = AL(w, 32);
        uint8_t *src = malloc((size_t)st * 4 * hh);
        for (int y = 0; y < hh; y++) for (int x = 0; x < st; x++) {
            uint8_t *p = src + ((size_t)y * st + x) * 4; p[0] = x * 7 + y; p[1] = y * 3 ^ x; p[2] = (x * y) >> 4; p[3] = 255; }
        int ys = AL(w, 16); size_t ysz = AL((size_t)ys * hh, 2048);
        uint8_t *dst = calloc(1, ysz + ysz / 2 + 4096);
        RGB sd = { 20 | (1 << 9), w, hh, src, NULL, st * 4 };
        YUV dd = { 152, w, hh, dst, NULL, ys, dst + ysz, NULL, ys, NULL, NULL, 0 };
        uint32_t s, d; void *g1, *g2;
        if (cs(&s, 1, 1 | 8 | 16, &sd) || cs(&d, 2, 3 | 8 | 16, &dd)) { printf("create failed\n"); return 1; }
        map(-1, src, st * 4 * hh, 0, 3, &g1); map(-1, dst, ysz * 2, 0, 3, &g2);
        sd.phys = g1; dd.phys0 = g2; us(s, 1, 1 | 8, &sd); us(d, 2, 3 | 8, &dd);
        OBJ o; memset(&o, 0, sizeof o); o.sid = s; o.cfg = (1u << 25) | (1u << 4);
        o.s = (R){ 0, 0, w << 16, hh << 16 }; o.t = (R){ 0, 0, w << 16, hh << 16 };
        int r = draw(d, 0, NULL, 0, 0, &o, 1); fin(d); unmap(g1); unmap(g2);
        int bad = 0, maxd = 0;
        for (int y = 0; y < hh; y++) for (int x = 0; x < w; x++) {
            uint8_t *p = src + ((size_t)y * st + x) * 4;
            int Y = ((66 * p[0] + 129 * p[1] + 25 * p[2] + 128) >> 8) + 16;
            int dlt = abs(Y - dst[(size_t)y * ys + x]); if (dlt > maxd) maxd = dlt; if (dlt) bad++; }
        int cbad = 0;
        for (int y = 0; y < hh / 2; y++) for (int x = 0; x < w / 2; x++) {
            int rr = 0, gg = 0, bb = 0;
            for (int k = 0; k < 4; k++) { uint8_t *p = src + ((size_t)(2 * y + k / 2) * st + 2 * x + k % 2) * 4; rr += p[0]; gg += p[1]; bb += p[2]; }
            rr = (rr + 2) >> 2; gg = (gg + 2) >> 2; bb = (bb + 2) >> 2;
            int U = ((-38 * rr - 74 * gg + 112 * bb + 128) >> 8) + 128, V = ((112 * rr - 94 * gg - 18 * bb + 128) >> 8) + 128;
            uint8_t *c = dst + ysz + (size_t)y * ys + 2 * x; if (c[0] != U || c[1] != V) cbad++; }
        printf("RGBA->NV12_2K: draw %d, luma mismatches %d (max %d), chroma mismatches %d\n", r, bad, maxd, cbad);
        fail |= r || bad || cbad;
    }
    /* 2. 64x32-tiled NV12 -> linear NV12 (decoder path): build tiled from known linear */
    {
        int w = 1280, hh = 720;   /* also odd tile counts: try 854x480 */
        for (int pass = 0; pass < 2; pass++) {
            if (pass) { w = 854; hh = 480; }
            size_t tw = (w - 1) / 64 + 1, twa = (tw + 1) & ~1u, thl = (hh - 1) / 32 + 1, thc = (hh / 2 - 1) / 32 + 1;
            size_t lsz = AL(AL(w, 128) * AL(hh, 32), 8192);
            size_t csz = AL(AL(w, 128) * AL(hh / 2, 32), 8192);
            uint8_t *tile = calloc(1, lsz + csz), *ref = malloc((size_t)w * hh * 3 / 2);
            for (size_t i = 0; i < (size_t)w * hh * 3 / 2; i++) ref[i] = (uint8_t)(i * 2654435761u >> 24);
            for (size_t ty = 0; ty < thl; ty++) for (size_t tx = 0; tx < tw; tx++)
                for (int y = 0; y < 32; y++) for (int x = 0; x < 64; x++) {
                    size_t X = tx * 64 + x, Y = ty * 32 + y;
                    if (X < (size_t)w && Y < (size_t)hh) tile[tile_pos(tx, ty, twa, thl) * 2048 + y * 64 + x] = ref[Y * w + X]; }
            for (size_t ty = 0; ty < thc; ty++) for (size_t tx = 0; tx < tw; tx++)
                for (int y = 0; y < 32; y++) for (int x = 0; x < 64; x++) {
                    size_t X = tx * 64 + x, Y = ty * 32 + y;
                    if (X < (size_t)w && Y < (size_t)hh / 2) tile[lsz + tile_pos(tx, ty, twa, thc) * 2048 + y * 64 + x] = ref[(size_t)w * hh + Y * w + X]; }
            int ys = AL(w, 16); size_t dy = (size_t)ys * hh;
            uint8_t *dst = calloc(1, dy * 3 / 2 + 4096);
            YUV sd = { 152 | (1 << 16), w, hh, tile, NULL, AL(w, 128), tile + lsz, NULL, AL(w, 128), NULL, NULL, 0 };
            YUV dd = { 152, w, hh, dst, NULL, ys, dst + dy, NULL, ys, NULL, NULL, 0 };
            uint32_t s, d;
            cs(&s, 1, 3 | 8, &sd); cs(&d, 2, 3 | 8, &dd);
            OBJ o; memset(&o, 0, sizeof o); o.sid = s; o.cfg = (1u << 25) | (1u << 4);
            o.s = (R){ 0, 0, w << 16, hh << 16 }; o.t = (R){ 0, 0, w << 16, hh << 16 };
            int r = draw(d, 0, NULL, 0, 0, &o, 1);
            int bad = 0;
            for (int y = 0; y < hh; y++) for (int x = 0; x < w; x++) if (dst[(size_t)y * ys + x] != ref[(size_t)y * w + x]) bad++;
            for (int y = 0; y < hh / 2; y++) for (int x = 0; x < w; x++) if (dst[dy + (size_t)y * ys + x] != ref[(size_t)w * hh + (size_t)y * w + x]) bad++;
            printf("Tile->NV12 %dx%d: draw %d, mismatches %d\n", w, hh, r, bad);
            fail |= r || bad;
        }
    }
    printf("RESULT %s\n", fail ? "FAIL" : "PASS");
    return fail;
}
