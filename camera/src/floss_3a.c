/*
 * floss_3a.c - FLOSS AEC/AWB for the s5k6b2yx front camera. See floss_3a.h.
 *
 * The sensor calibration numbers (illuminant reference points, colour
 * matrices, gamma curve, AEC targets) are this module's tuning data. They are
 * not in this repository: include/s5k6b2yx_cal.h is generated from the phone's
 * own libchromatix_s5k6b2yx_preview.so by tools/gen_cal.py (extract/extract.sh).
 * SPDX-License-Identifier: GPL-2.0-only
 */
#include <math.h>
#include <string.h>

#include "floss_3a.h"
#include "s5k6b2yx_cal.h"

/* ---- calibration ------------------------------------------------------- */

/* AEC */
#define TGT_INDOOR   CAL_TGT_INDOOR      /* exposure idx >= IDX_INDOOR */
#define TGT_OUTDOOR  CAL_TGT_OUTDOOR     /* exposure idx <= IDX_OUTDOOR */
#define IDX_INDOOR   CAL_IDX_INDOOR
#define IDX_OUTDOOR  CAL_IDX_OUTDOOR
#define TOL          CAL_TOL
#define K_STEPS      CAL_K_STEPS         /* index steps per decade = 1/log10(1.03) */
#define SPEED        (243.0f / 256.0f)
#define SKIP         CAL_SKIP       /* frames to wait after an exposure change */

/* AWB reference illuminants: sensor R/G, B/G, CCT (K), gain adjust r, b */
enum { L_D65, L_D75, L_A, L_TL84, L_CW, L_H, L_D50, L_CUSTFLO, L_NOON, N_LIGHTS };
static const struct { float rg, bg; int cct; float radj, badj; } ref[N_LIGHTS] = CAL_AWB_REF;
/* zone weight per light: indoor, outdoor, mid (exposure-index dependent) */
static const float lw[N_LIGHTS][3] = CAL_AWB_WEIGHT;
static const float wb_min[3] = CAL_WB_MIN, wb_max[3] = CAL_WB_MAX;
static const float wb_init[3] = CAL_WB_INIT;

/* colour matrices, row-major RGB, rows sum to 1 */
static const float ccm_tl84[9] = CAL_CCM_TL84;
static const float ccm_d65[9]  = CAL_CCM_D65;
static const float ccm_low[9]  = CAL_CCM_LOW;
/* (the A-light matrix equals TL84 for this module) */

const uint8_t f3a_gamma_base[64] = CAL_GAMMA_BASE;

/* ---- helpers ----------------------------------------------------------- */

static float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }
static float lerp(float a, float b, float t) { return a + (b - a) * clampf(t, 0, 1); }

/* 8-bit gamma output -> linear [0,1] (inverse of the 64-segment curve) */
static float inv_gamma[256];
static void build_inv_gamma(void)
{
    if (inv_gamma[255] > 0) return;
    float fwd[1024];
    for (int x = 0; x < 1024; x++) {
        int i = x >> 4, f = x & 15;
        int nxt = i < 63 ? f3a_gamma_base[i + 1] : 255;
        fwd[x] = f3a_gamma_base[i] + (nxt - f3a_gamma_base[i]) * f / 16.0f;
    }
    int x = 0;
    for (int v = 0; v < 256; v++) {
        while (x < 1023 && fwd[x + 1] <= v) x++;
        float t = x < 1023 && fwd[x + 1] > fwd[x] ? (v - fwd[x]) / (fwd[x + 1] - fwd[x]) : 0;
        inv_gamma[v] = clampf((x + clampf(t, 0, 1)) / 1023.0f, 0, 1);
    }
}

static int inv3(const float m[9], float r[9])
{
    float d = m[0] * (m[4] * m[8] - m[5] * m[7]) - m[1] * (m[3] * m[8] - m[5] * m[6]) + m[2] * (m[3] * m[7] - m[4] * m[6]);
    if (fabsf(d) < 1e-6f) return -1;
    r[0] = (m[4] * m[8] - m[5] * m[7]) / d; r[1] = (m[2] * m[7] - m[1] * m[8]) / d; r[2] = (m[1] * m[5] - m[2] * m[4]) / d;
    r[3] = (m[5] * m[6] - m[3] * m[8]) / d; r[4] = (m[0] * m[8] - m[2] * m[6]) / d; r[5] = (m[2] * m[3] - m[0] * m[5]) / d;
    r[6] = (m[3] * m[7] - m[4] * m[6]) / d; r[7] = (m[1] * m[6] - m[0] * m[7]) / d; r[8] = (m[0] * m[4] - m[1] * m[3]) / d;
    return 0;
}

static float mired(int k) { return 1e6f / (float)k; }

void f3a_ccm(float cct, float lux, float out[9])
{
    float m[9];
    /* by colour temperature: D65 >= 6200 K, TL84 <= 5800 K, blend in mired */
    float t = (mired(5800) - 1e6f / clampf(cct, 1000, 20000)) / (mired(5800) - mired(6200));
    for (int i = 0; i < 9; i++) m[i] = lerp(ccm_tl84[i], ccm_d65[i], t);
    /* bright scenes (lux idx < 210) use D65, blended up to 220 */
    float o = (220.0f - lux) / 10.0f;
    for (int i = 0; i < 9; i++) m[i] = lerp(m[i], ccm_d65[i], o);
    /* low light: towards the desaturated matrix over lux idx 319..355 */
    float l = (lux - 319.0f) / (355.0f - 319.0f);
    for (int i = 0; i < 9; i++) out[i] = lerp(m[i], ccm_low[i], l);
}

/* colour temperature from rg/bg, interpolated in mired between the
 * reference lights along D75-D65-D50-TL84-A-H */
static float cct_from(float rg, float bg)
{
    static const int chain[] = { L_D75, L_D65, L_D50, L_TL84, L_A, L_H };
    float c[2];
    for (int k = 0; k < 2; k++) {
        float v = k ? bg : rg;
        float lo_v = k ? ref[L_D75].bg : ref[L_D75].rg, hi_v = k ? ref[L_H].bg : ref[L_H].rg;
        if (k ? v >= lo_v : v <= lo_v) { c[k] = 7500; continue; }
        if (k ? v <= hi_v : v >= hi_v) { c[k] = 2300; continue; }
        c[k] = 5000;
        for (int i = 0; i + 1 < 6; i++) {
            float a = k ? ref[chain[i]].bg : ref[chain[i]].rg, b = k ? ref[chain[i + 1]].bg : ref[chain[i + 1]].rg;
            if ((v - a) * (v - b) <= 0 && a != b) {
                float t = (v - a) / (b - a);
                c[k] = 1e6f / lerp(mired(ref[chain[i]].cct), mired(ref[chain[i + 1]].cct), t);
                break;
            }
        }
    }
    return 0.5f * (c[0] + c[1]);
}

/* ---- exposure table, generated from the stock policy ------------------- */
/* Entry i has exposure E = 1.03^i (lines x gain). Lines grow first at
 * gain 1 to one 30 fps frame (1116), then gain to 3.0, then lines to two
 * frames (2267, 15 fps), then gain to 15.63, then lines to 9938.
 * Fixed fps keeps 1116 lines until gain 16. */
static void build_table(struct f3a_state *s)
{
    int n = 0;
    for (int i = 0; i < F3A_TABLE_MAX; i++) {
        double e = pow(1.03, i);
        double lines, gain;
        if (s->fixed_fps) {
            if (e <= F3A_FLL_30) { lines = floor(e); gain = e / lines; }
            else if (e <= F3A_FLL_30 * 16.0) { lines = F3A_FLL_30; gain = e / lines; }
            else { gain = 16.0; lines = floor(e / gain); }
            if (lines > 9600) break;
        } else {
            if (e <= F3A_FLL_30) { lines = floor(e); gain = e / lines; }
            else if (e <= F3A_FLL_30 * 3.0) { lines = F3A_FLL_30; gain = e / lines; }
            else if (e <= 2267 * 3.0) { gain = 3.0; lines = floor(e / gain); gain = e / lines; }
            else if (e <= 2267 * 15.63) { lines = 2267; gain = e / lines; }
            else { gain = 15.63; lines = floor(e / gain); gain = e / lines; }
            if (lines > 9938) break;
        }
        s->table[n].gain = (float)(gain > 16.0 ? 16.0 : gain);
        s->table[n].lines = (uint32_t)lines;
        n++;
    }
    s->n_table = n;
    s->max_idx = n - 1;
}

/* antibanding: whole flicker periods once exposure exceeds one period */
static struct f3a_exposure antiband(const struct f3a_state *s, struct f3a_exposure e)
{
    if (!s->antibanding_hz) return e;
    float period_lines = 1e6f / (2.0f * s->antibanding_hz) / F3A_LINE_US;   /* 340.2 @50 Hz */
    float n = e.lines / period_lines;
    if (n <= 1.0f) return e;
    float k = e.gain >= 2.0f ? roundf(n) : floorf(n);
    if (k < 1) k = 1;
    float new_lines = roundf(k * period_lines);
    e.gain = clampf(e.gain * e.lines / new_lines, 1.0f, 16.0f);
    e.lines = (uint32_t)new_lines;
    return e;
}

void f3a_init(struct f3a_state *s, int fixed_fps, int antibanding_hz)
{
    memset(s, 0, sizeof *s);
    s->fixed_fps = fixed_fps;
    s->antibanding_hz = antibanding_hz;
    build_inv_gamma();
    build_table(s);
    s->wb_preset = F3A_WB_AUTO;
    s->idx = 250;                       /* indoor start: 1116 lines, gain ~1.3 */
    s->lux = (float)s->idx;
    memcpy(s->wb, wb_init, sizeof s->wb);
    s->cct = cct_from(1.0f / wb_init[0], 1.0f / wb_init[2]);
    f3a_ccm(s->cct, s->lux, s->ccm);
    s->applied = antiband(s, s->table[s->idx]);
}

/* fixed white balance from a reference illuminant (same gain rule as AWB) */
static void wb_from_light(struct f3a_state *s, int l)
{
    float g[3] = { 1.0f / ref[l].rg, 1.0f, 1.0f / ref[l].bg };
    float mn = fminf(1.0f, fminf(g[0], g[2]));
    for (int c = 0; c < 3; c++) g[c] /= mn;
    g[0] *= ref[l].radj; g[2] *= ref[l].badj;
    for (int c = 0; c < 3; c++) s->wb[c] = clampf(g[c], wb_min[c], wb_max[c]);
    s->cct = (float)ref[l].cct;
    f3a_ccm(s->cct, s->lux, s->ccm);
}

int f3a_set(struct f3a_state *s, const struct f3a_ctl *c, struct f3a_out *o)
{
    int exp = 0, wb = 0;
    int ev = c->ev < -12 ? -12 : c->ev > 12 ? 12 : c->ev;
    if (ev != s->ev) { s->ev = ev; s->hold = 0; s->settled = 0; }
    s->ae_lock = c->ae_lock;
    s->awb_lock = c->awb_lock;
    s->video = c->video;
    if (c->fixed_fps != s->fixed_fps || c->antibanding_hz != s->antibanding_hz) {
        /* keep the exposure product: find the new table's nearest index */
        float e = s->table[s->idx].gain * (float)s->table[s->idx].lines;
        s->fixed_fps = c->fixed_fps;
        s->antibanding_hz = c->antibanding_hz;
        build_table(s);
        int i = (int)lroundf(logf(e > 1 ? e : 1) / logf(1.03f));
        s->idx = i < 0 ? 0 : i > s->max_idx ? s->max_idx : i;
        s->applied = antiband(s, s->table[s->idx]);
        s->hold = SKIP;
        exp = 1;
    }
    static const int preset_light[] = { L_A, L_TL84, L_D50, L_D65 };
    int p = c->wb_preset >= F3A_WB_INCANDESCENT && c->wb_preset <= F3A_WB_CLOUDY ? c->wb_preset : F3A_WB_AUTO;
    if (p != s->wb_preset) {
        s->wb_preset = p;
        if (p != F3A_WB_AUTO) { wb_from_light(s, preset_light[p]); wb = 1; }
    }
    f3a_current(s, o);
    o->exp_changed = exp;
    o->wb_changed = wb;
    return exp || wb;
}

void f3a_current(const struct f3a_state *s, struct f3a_out *o)
{
    memset(o, 0, sizeof *o);
    o->exp_changed = o->wb_changed = 1;
    o->gain_reg = (uint16_t)clampf(roundf(s->applied.gain * 32.0f), 32, 512);
    o->lines = s->applied.lines;
    for (int c = 0; c < 3; c++) o->wb_q7[c] = (uint16_t)clampf(roundf(s->wb[c] * 128.0f), 0, 511);
    o->cct = (uint16_t)s->cct;
    o->lux = (uint16_t)clampf(s->lux, 0, 65535);
}

/* ---- per-frame statistics ---------------------------------------------- */
/* 16x16 regions; per region the mean sensor-referred linear luma, and per
 * 8x8 zone the mean sensor-referred linear R, G, B. */
struct stats { float y[256]; float r[64], g[64], b[64]; int n[64]; };

static void collect(const struct f3a_state *s, const uint8_t *yp, const uint8_t *vu, int w, int h, int stride,
                    struct stats *st)
{
    float ci[9];
    if (inv3(s->ccm, ci)) memcpy(ci, (float[9]){ 1, 0, 0, 0, 1, 0, 0, 0, 1 }, sizeof ci);
    double ys[256] = { 0 }, rs[64] = { 0 }, gs[64] = { 0 }, bs[64] = { 0 };
    int yn[256] = { 0 };
    memset(st, 0, sizeof *st);
    /* sample every STEP-th pixel on even rows/cols (chroma is 2x2): at 1080p
     * that is ~127 samples per AWB zone and ~32 per AE region. Frames sit in
     * uncached ION memory: copy each sampled row in one burst first, sparse
     * single-byte reads there cost ~0.25 us each (18 ms/frame at 1080p). */
    uint8_t rowy[2048], rowc[2048];
    int buffered = w <= (int)sizeof rowy;
    const int step = w >= 1280 ? 16 : 8;
    for (int j = 0; j < h; j += step) {
        int ry = j * 16 / h;
        const uint8_t *yr = yp + (size_t)j * stride, *cr = vu + (size_t)(j / 2) * stride;
        if (buffered) { memcpy(rowy, yr, w); memcpy(rowc, cr, w); yr = rowy; cr = rowc; }
        for (int i = 0; i < w; i += step) {
            int rx = i * 16 / w;
            float Y = yr[i];
            const uint8_t *c = cr + (i & ~1);
            float Cr = c[0] - 128.0f, Cb = c[1] - 128.0f;
            /* BT.601 full-range inverse (the VFE conversion programmed by floss_camd) */
            float R = Y + 1.402f * Cr, G = Y - 0.344f * Cb - 0.714f * Cr, B = Y + 1.772f * Cb;
            float lr = inv_gamma[(int)clampf(R, 0, 255)], lg = inv_gamma[(int)clampf(G, 0, 255)],
                  lb = inv_gamma[(int)clampf(B, 0, 255)];
            /* undo CCM and WB: back to the sensor's own RGB */
            float sr = (ci[0] * lr + ci[1] * lg + ci[2] * lb) / s->wb[0];
            float sg = (ci[3] * lr + ci[4] * lg + ci[5] * lb) / s->wb[1];
            float sb = (ci[6] * lr + ci[7] * lg + ci[8] * lb) / s->wb[2];
            if (sr < 0) sr = 0;
            if (sg < 0) sg = 0;
            if (sb < 0) sb = 0;
            int r = ry * 16 + rx;
            ys[r] += 255.0 * (0.299 * sr + 0.587 * sg + 0.114 * sb);
            yn[r]++;
            int z = (ry / 2) * 8 + rx / 2;
            /* AWB zones use only mid-tones: skip clipped and very dark samples */
            if (Y >= 10 && Y <= 235 && R < 250 && G < 250 && B < 250) {
                rs[z] += sr; gs[z] += sg; bs[z] += sb; st->n[z]++;
            }
        }
    }
    for (int r = 0; r < 256; r++) st->y[r] = yn[r] ? (float)(ys[r] / yn[r]) : 0;
    for (int z = 0; z < 64; z++)
        if (st->n[z]) { st->r[z] = (float)(rs[z] / st->n[z]); st->g[z] = (float)(gs[z] / st->n[z]); st->b[z] = (float)(bs[z] / st->n[z]); }
}

/* frame-average luma with the bright-region discount */
static float aec_luma(const struct f3a_state *s, const struct stats *st)
{
    float thr;
    if (s->lux < 70) thr = 125;
    else if (s->lux < 125) thr = lerp(125, 200, (s->lux - 70) / 55.0f);
    else if (s->lux < 155) thr = lerp(200, 256, (s->lux - 125) / 30.0f);
    else thr = 256;
    double sum = 0, wsum = 0;
    int discounted = 0;
    for (int r = 0; r < 256; r++) {
        float w = 1.0f;
        if (st->y[r] > thr && discounted < 128) { w = 0.25f; discounted++; }
        sum += w * st->y[r];
        wsum += w;
    }
    return wsum > 0 ? (float)(sum / wsum) : 0;
}

static int aec(struct f3a_state *s, const struct stats *st)
{
    float luma = aec_luma(s, st);
    s->luma = luma;
    float base = lerp(TGT_OUTDOOR, TGT_INDOOR, (float)(s->idx - IDX_OUTDOOR) / (IDX_INDOOR - IDX_OUTDOOR));
    float target = clampf(roundf(base * powf(2.0f, s->ev / 6.0f)), TOL, 220);
    s->lux = clampf(s->idx + K_STEPS * log10f(target / clampf(luma, 1, 255)), 0, 1000);
    if (s->hold > 0) { s->hold--; return 0; }
    if (fabsf(luma - target) <= TOL) { s->settled = 1; return 0; }
    s->settled = 0;
    int d = (int)(SPEED * K_STEPS * log10f(target / clampf(luma, 0.5f, 255)));
    if (d == 0) d = luma < target ? 1 : -1;
    int ni = s->idx + d;
    if (ni < 0) ni = 0;
    if (ni > s->max_idx) ni = s->max_idx;
    if (ni == s->idx) { s->settled = luma < target; return 0; }
    s->idx = ni;
    s->applied = antiband(s, s->table[ni]);
    s->hold = SKIP;
    return 1;
}

static int nearest_light(float rg, float bg, float *d2)
{
    int best = 0;
    float bd = 1e9f;
    for (int l = 0; l < N_LIGHTS; l++) {
        float dr = rg - ref[l].rg, db = bg - ref[l].bg, dd = dr * dr + db * db;
        if (dd < bd) { bd = dd; best = l; }
    }
    *d2 = bd;
    return best;
}

static float light_weight(int l, float idx)
{
    /* indoor >= 240, mid at 200, outdoor <= 160 (monotone, no stock jump at 160) */
    if (idx >= 240) return lw[l][0];
    if (idx >= 200) return lerp(lw[l][2], lw[l][0], (idx - 200) / 40.0f);
    if (idx >= 160) return lerp(lw[l][1], lw[l][2], (idx - 160) / 40.0f);
    return lw[l][1];
}

static int awb(struct f3a_state *s, const struct stats *st)
{
    if (++s->awb_frame & 1) return 0;            /* every second frame */
    double sw = 0, swr = 0, swb = 0;
    int used = 0;
    for (int z = 0; z < 64; z++) {
        if (st->n[z] < 4 || st->g[z] < 0.01f) continue;
        float rg = st->r[z] / st->g[z], bg = st->b[z] / st->g[z];
        if (rg > 3.9f || bg > 3.9f) continue;
        float d2;
        int l = nearest_light(rg, bg, &d2);
        if (d2 > 0.15f * 0.15f) continue;
        if (rg > ref[L_H].rg * 1.05f || bg < ref[L_H].bg * 0.95f || bg > ref[L_D75].bg * 1.05f) continue;
        float w = light_weight(l, (float)s->idx);
        sw += w; swr += w * rg; swb += w * bg;
        used++;
    }
    if (used < 3 || sw <= 0) return 0;           /* hold the previous gains */
    float rg = (float)(swr / sw), bg = (float)(swb / sw);
    float d2;
    int l = nearest_light(rg, bg, &d2);
    float g[3] = { 1.0f / rg, 1.0f, 1.0f / bg };
    float mn = fminf(1.0f, fminf(g[0], g[2]));
    for (int c = 0; c < 3; c++) g[c] /= mn;
    g[0] *= ref[l].radj; g[2] *= ref[l].badj;
    float a = s->video ? 0.025f : 0.10f;
    float prev[3];
    memcpy(prev, s->wb, sizeof prev);
    for (int c = 0; c < 3; c++) s->wb[c] = clampf(a * g[c] + (1 - a) * s->wb[c], wb_min[c], wb_max[c]);
    s->cct = cct_from(rg, bg);
    f3a_ccm(s->cct, s->lux, s->ccm);
    for (int c = 0; c < 3; c++)
        if (fabsf(s->wb[c] - prev[c]) * 128.0f >= 1.0f) return 1;
    return 0;
}

int f3a_frame(struct f3a_state *s, const uint8_t *y, const uint8_t *vu, int w, int h, int stride, struct f3a_out *o)
{
    struct stats st;
    s->frame++;
    collect(s, y, vu, w, h, stride, &st);
    int e = s->ae_lock ? 0 : aec(s, &st);
    int b = s->awb_lock || s->wb_preset != F3A_WB_AUTO ? 0 : awb(s, &st);
    f3a_current(s, o);
    o->exp_changed = e;
    o->wb_changed = b;
    return e || b;
}
