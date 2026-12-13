/*
 * floss_3a.h - FLOSS auto-exposure / auto-white-balance for the GT-I9505 front
 * camera (Samsung s5k6b2yx, raw Bayer through the VFE 3.2 pixel pipeline).
 *
 * Behaviour follows the stock algorithm as analysed statically (frame-average AEC with bright-region discount, 3 %
 * exposure-index steps, grey-world AWB constrained to the sensor's reference
 * illuminants, CCM chosen by colour temperature and lux). No vendor code or
 * vendor tables: the exposure table is generated from the same policy and
 * the sensor calibration numbers come from include/s5k6b2yx_cal.h, generated
 * from the phone's own tuning library (tools/gen_cal.py).
 *
 * Statistics are computed on the CPU from the processed NV21 output, undone
 * back to sensor-referred linear RGB with the inverse of the pipeline this
 * module itself chose (YCbCr -> RGB, gamma^-1, CCM^-1, WB^-1).
 * SPDX-License-Identifier: GPL-2.0-only
 */
#ifndef FLOSS_3A_H
#define FLOSS_3A_H
#include <stdint.h>

#define F3A_LINE_US      29.40f     /* 2152 pclk / 73.2 MHz (s5k6b2yx.c) */
#define F3A_FLL_30       1116       /* frame_length_lines at 30.48 fps */
#define F3A_TABLE_MAX    420

struct f3a_exposure { float gain; uint32_t lines; };

struct f3a_state {
    /* configuration */
    int fixed_fps;          /* 1: hold one frame time until gain 16 (video) */
    int antibanding_hz;     /* 0 off, 50, 60 */
    int ev;                 /* exposure compensation in 1/6 EV, -12..12 */
    int video;              /* AWB smoothing 0.025 instead of 0.1 */
    int ae_lock, awb_lock;  /* hold the current exposure / white balance */
    int wb_preset;          /* F3A_WB_AUTO or a fixed illuminant */
    /* exposure table */
    struct f3a_exposure table[F3A_TABLE_MAX];
    int n_table, max_idx;
    /* AEC */
    int idx, frame, hold;
    float luma, lux;
    int settled;
    /* AWB: gains relative to G (R, G, B) and colour temperature */
    float wb[3];
    float cct;
    int awb_frame;
    /* outputs actually applied (the pipeline state to invert) */
    struct f3a_exposure applied;
    float ccm[9];           /* row-major, RGB order */
};

struct f3a_out {
    int exp_changed, wb_changed;
    uint16_t gain_reg;      /* sensor 0x0204, gain * 32, 32..512 */
    uint32_t lines;         /* sensor 0x0202 */
    uint16_t wb_q7[3];      /* R, G, B, x128 (VFE WB is 9-bit Q7) */
    uint16_t cct, lux;
};

enum { F3A_WB_AUTO = -1, F3A_WB_INCANDESCENT, F3A_WB_FLUORESCENT, F3A_WB_DAYLIGHT, F3A_WB_CLOUDY };

/* user controls (Camera.Parameters); ev in 1/6 EV */
struct f3a_ctl { int ev, ae_lock, awb_lock, wb_preset, antibanding_hz, fixed_fps, video; };

void f3a_init(struct f3a_state *s, int fixed_fps, int antibanding_hz);
/* Apply user controls; fills o and returns 1 when the pipeline must be updated. */
int f3a_set(struct f3a_state *s, const struct f3a_ctl *c, struct f3a_out *o);
/* Feed one NV21 output frame (Y plane + interleaved VU plane). Returns 1 when
 * the out values should be applied. */
int f3a_frame(struct f3a_state *s, const uint8_t *y, const uint8_t *vu, int w, int h, int stride,
              struct f3a_out *o);
/* CCM for a colour temperature and lux index (also used by the daemon). */
void f3a_ccm(float cct, float lux, float out[9]);
/* Fill o for the current state (initial programming). */
void f3a_current(const struct f3a_state *s, struct f3a_out *o);

/* gamma: 64 entries, 10-bit input (16 codes per segment), 8-bit output */
extern const uint8_t f3a_gamma_base[64];
#endif
