/* Host closed-loop test of floss_3a: simulated scene -> sensor -> pipeline
 * (WB, CCM, gamma, BT.601) -> NV21 -> f3a_frame -> new exposure/WB.
 * SPDX-License-Identifier: GPL-2.0-only */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../src/floss_3a.h"

#define W 320
#define H 240
static uint8_t frame[W * H * 3 / 2];
static float gam(float x)   /* forward gamma: linear 0..1 -> 8-bit */
{
    float v = x * 1023; if (v < 0) v = 0; if (v > 1023) v = 1023;
    int i = (int)v >> 4; float f = (v - i * 16) / 16;
    int n = i < 63 ? f3a_gamma_base[i + 1] : 255;
    return f3a_gamma_base[i] + (n - f3a_gamma_base[i]) * f;
}
static uint8_t sat(float v) { return v < 0 ? 0 : v > 255 ? 255 : (uint8_t)(v + 0.5f); }

/* scene: grey card patches of reflectance 0.05..0.9 under an illuminant with
 * sensor ratios (rg, bg); E = scene illuminance scale */
static void render(const struct f3a_state *s, float rg, float bg, float E)
{
    float expo = s->applied.gain * s->applied.lines;     /* line*gain units */
    for (int j = 0; j < H; j += 2)
        for (int i = 0; i < W; i += 2) {
            float refl = 0.05f + 0.85f * (float)((i / 40 + j / 40) % 6) / 5.0f;
            float sg = refl * E * expo / 1116.0f;   /* E=0.25: 18% grey ~ 0.045 sensor at 1 frame */
            float sr = sg * rg, sb = sg * bg;
            sr = fminf(sr, 1); sg = fminf(sg, 1); sb = fminf(sb, 1);
            float wr = sr * s->wb[0], wg = sg * s->wb[1], wb = sb * s->wb[2];
            const float *m = s->ccm;
            float R = gam(m[0] * wr + m[1] * wg + m[2] * wb), G = gam(m[3] * wr + m[4] * wg + m[5] * wb),
                  B = gam(m[6] * wr + m[7] * wg + m[8] * wb);
            float Y = 0.299f * R + 0.587f * G + 0.114f * B;
            float Cb = 128 + (B - Y) * 0.564f, Cr = 128 + (R - Y) * 0.713f;
            for (int dy = 0; dy < 2; dy++) for (int dx = 0; dx < 2; dx++) frame[(j + dy) * W + i + dx] = sat(Y);
            frame[W * H + (j / 2) * W + i] = sat(Cr);
            frame[W * H + (j / 2) * W + i + 1] = sat(Cb);
        }
}

static int run(const char *name, float rg, float bg, float E, int fixed, float want_cct_lo, float want_cct_hi)
{
    struct f3a_state s; struct f3a_out o;
    f3a_init(&s, fixed, 50);
    for (int f = 0; f < 200; f++) { render(&s, rg, bg, E); f3a_frame(&s, frame, frame + W * H, W, H, W, &o); }
    /* white balance quality: a grey patch should come out neutral */
    float wr = rg * s.wb[0], wg = 1 * s.wb[1], wb = bg * s.wb[2];
    float bal_r = wr / wg, bal_b = wb / wg;
    int ok = fabsf(s.luma - 65) <= 6 && s.cct >= want_cct_lo && s.cct <= want_cct_hi &&
             fabsf(bal_r - 1) < 0.12f && fabsf(bal_b - 1) < 0.12f;
    printf("%-22s idx %3d gain %5.2f lines %4u luma %5.1f lux %5.1f | wb %.3f %.3f %.3f cct %5.0f grey-out r/g %.3f b/g %.3f  %s\n",
           name, s.idx, s.applied.gain, s.applied.lines, s.luma, s.lux, s.wb[0], s.wb[1], s.wb[2], s.cct, bal_r, bal_b,
           ok ? "PASS" : "FAIL");
    return ok;
}

static void conv(struct f3a_state *s, float rg, float bg, float E, int n)
{
    struct f3a_out o;
    for (int f = 0; f < n; f++) { render(s, rg, bg, E); f3a_frame(s, frame, frame + W * H, W, H, W, &o); }
}

/* user controls: EV, AE lock, WB preset, antibanding / fixed-fps switch */
static int controls(void)
{
    struct f3a_state s; struct f3a_out o;
    const float rg = 0.83305f, bg = 0.49316f, E = 0.3f;        /* TL84 office */
    f3a_init(&s, 0, 50);
    conv(&s, rg, bg, E, 150);
    float l0 = s.luma, e0 = s.applied.gain * s.applied.lines;
    struct f3a_ctl c = { .ev = 6, .wb_preset = F3A_WB_AUTO, .antibanding_hz = 50 };
    f3a_set(&s, &c, &o);
    conv(&s, rg, bg, E, 150);
    float e1 = s.applied.gain * s.applied.lines;
    int ok_ev = s.luma > l0 * 1.3f && e1 > e0 * 1.6f;           /* +1 EV: ~2x exposure */
    c.ae_lock = 1;
    f3a_set(&s, &c, &o);
    struct f3a_exposure held = s.applied;
    conv(&s, rg, bg, E * 4, 60);                               /* scene 4x brighter */
    int ok_lock = s.applied.lines == held.lines && s.applied.gain == held.gain;
    c.ae_lock = 0; c.wb_preset = F3A_WB_INCANDESCENT;
    int upd = f3a_set(&s, &c, &o);
    float wr = s.wb[0];
    conv(&s, rg, bg, E, 60);
    int ok_wb = upd && o.wb_changed && s.wb[0] == wr && s.cct > 2600 && s.cct < 3100;
    c.wb_preset = F3A_WB_AUTO; c.antibanding_hz = 60; c.fixed_fps = 1;
    float e2 = s.applied.gain * s.applied.lines;
    upd = f3a_set(&s, &c, &o);
    float e3 = s.table[s.idx].gain * s.table[s.idx].lines;
    int ok_tab = upd && o.exp_changed && fabsf(e3 / e2 - 1) < 0.1f;
    conv(&s, rg, bg, E, 150);
    int ok_auto = fabsf(s.luma - 65 * 2) < 20 && s.cct > 3800 && s.cct < 4600;   /* AWB back, EV +1 still on */
    printf("controls: EV+1 luma %.1f->%.1f exposure x%.2f %s | AE lock %s | WB preset cct %.0f %s | "
           "table switch %s | back to auto luma %.1f cct %.0f %s\n", l0, s.luma, e1 / e0, ok_ev ? "PASS" : "FAIL",
           ok_lock ? "PASS" : "FAIL", s.cct, ok_wb ? "PASS" : "FAIL", ok_tab ? "PASS" : "FAIL", s.luma, s.cct,
           ok_auto ? "PASS" : "FAIL");
    return ok_ev && ok_lock && ok_wb && ok_tab && ok_auto;
}

int main(void)
{
    struct f3a_state s; f3a_init(&s, 0, 50);
    printf("table %d entries: [0] %.3f x %u  [240] %.3f x %u  [275] %.3f x %u  [300] %.3f x %u  [355] %.3f x %u  [%d] %.3f x %u\n",
           s.n_table, s.table[0].gain, s.table[0].lines, s.table[240].gain, s.table[240].lines, s.table[275].gain, s.table[275].lines,
           s.table[300].gain, s.table[300].lines, s.table[355].gain, s.table[355].lines, s.n_table - 1,
           s.table[s.n_table - 1].gain, s.table[s.n_table - 1].lines);
    int ok = 1;
    ok &= run("D65 bright", 0.64844f, 0.77441f, 40.0f, 0, 5800, 7500);
    ok &= run("D65 indoor", 0.64844f, 0.77441f, 0.5f, 0, 5800, 7500);
    ok &= run("TL84 office", 0.83305f, 0.49316f, 0.3f, 0, 3800, 4600);
    ok &= run("A tungsten dim", 0.97461f, 0.42969f, 0.05f, 0, 2500, 3200);
    ok &= run("A dim fixed-fps", 0.97461f, 0.42969f, 0.05f, 1, 2500, 3200);
    ok &= controls();
    /* negative control: the gate must reject a run that cannot converge */
    int neg = run("NEG: pitch dark", 0.64844f, 0.77441f, 0.00001f, 0, 5800, 7500);
    printf("negative control %s\n", neg ? "WRONGLY PASSED" : "failed as expected");
    ok &= !neg;
    printf("%s\n", ok ? "ALL PASS" : "SOME FAILED");
    return !ok;
}
