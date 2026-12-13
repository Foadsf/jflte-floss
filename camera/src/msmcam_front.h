/*
 * msmcam_front.h - FLOSS server-side sequence for the jflte front camera
 * (Samsung s5k6b2yx, 10-bit raw Bayer BGGR 1936x1090, one CSI lane) through
 * the VFE 3.3 pixel pipeline: CSID1 -> ISPIF PIX0 -> CAMIF -> linearization
 * (black level) -> PCA lens rolloff -> demux -> demosaic -> WB -> colour
 * correction -> gamma -> RGB->YCbCr -> FOV crop -> main scaler -> 4:2:0 ->
 * AXI primary output (WM0 Y, WM1 CrCb).
 * Order and payload layouts: static analysis of the stock camera stack plus
 * the GPL kernel (msm-jf/vfe/msm_vfe32.c).
 * SPDX-License-Identifier: GPL-2.0-only
 */
#ifndef MSMCAM_FRONT_H
#define MSMCAM_FRONT_H
#include <stdint.h>

#define FRONT_CAM_NODE "/dev/video2"

/* VFE_MODULE_CFG bits */
#define FM_LINEARIZATION (1u << 0)
#define FM_ROLLOFF       (1u << 1)
#define FM_DEMUX         (1u << 2)
#define FM_DEMOSAIC      (1u << 4)
#define FM_FOV           (1u << 10)
#define FM_SCALER        (1u << 11)
#define FM_WB            (1u << 12)
#define FM_CC            (1u << 14)
#define FM_GAMMA         (1u << 15)
#define FM_CCONV         (1u << 18)
#define FM_BIT23         (1u << 23)    /* always set by the stock library */
#define FM_DEFAULT (FM_LINEARIZATION | FM_ROLLOFF | FM_DEMUX | FM_DEMOSAIC | FM_FOV | FM_SCALER | FM_WB | FM_CC | \
                    FM_GAMMA | FM_CCONV | FM_BIT23)

/* FLOSS HAL -> daemon front 3A controls (VIDIOC_S_CTRL, forwarded as SET_CTRL) */
#define FRONT_CID_EXP 0x08F20000u   /* value = lines << 12 | gain_reg (gain*32, 32..512); lines < 2^20 */
#define FRONT_CID_WB  0x08F21000u   /* value = R_q7 << 16 | B_q7 (G fixed 128); low 12 bits of id unused */
#define FRONT_CID_CCM 0x08F22000u   /* value = cct_K << 16 | lux_index */
#define FRONT_CID_MASK 0xFFFFF000u

extern int front_vfe_cfg;
int front_size_ok(int w, int h);
/* 1-time session setup is msmcam_hw_init(); then: */
int front_hw_stream_on(uint32_t handle, int out_w, int out_h, uint32_t modules);
void front_hw_stream_off(void);
int front_set_exposure(uint16_t gain_reg, uint32_t lines);
int front_set_wb(uint16_t r_q7, uint16_t g_q7, uint16_t b_q7);
int front_set_ccm(const float m[9]);    /* row-major RGB, rows sum to 1 */
int front_hw_version(uint32_t *ver);
#endif
