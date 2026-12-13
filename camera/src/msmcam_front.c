/*
 * msmcam_front.c - see msmcam_front.h.
 * SPDX-License-Identifier: GPL-2.0-only
 */
#include "msmcam_front.h"

#include <errno.h>
#include <math.h>
#include <string.h>
#include <sys/ioctl.h>

#include <media/msm_camera.h>
#include <media/msm_isp.h>

#include "floss_3a.h"
#include "msmcam_hw.h"
#include "s5k6b2yx_tables.h"

/* sensor mode 0: 1936x1090; active window (CAMIF) 1920x1080 at (8,4) */
#define SENS_W 1936
#define SENS_H 1090
#define WIN_X0 8
#define WIN_Y0 4
#define WIN_W 1920
#define WIN_H 1080

/* VFE_CFG[1:0] start-pixel pattern (enum VFE_START_PIXEL_PATTERN, msm_vfe32.h):
 * measured 2026-12-12 by sweeping 0..3 with the same scene: only 1 (GRGRGR)
 * gives neutral chroma (bias <4, spread ~5 vs 11..15 false colour) and lets
 * AWB converge; the kernel never sets the sensor's orientation reg 0x0101. */
int front_vfe_cfg = 1;

int front_size_ok(int w, int h)
{
    return (w == 1920 && h == 1080) || (w == 1280 && h == 720) || (w == 640 && h == 480) ||
           (w == 1440 && h == 1080) || (w == 960 && h == 720);
}

static int vfe(const char *what, int id, const void *payload, uint16_t len)
{
    struct msm_isp_cmd ic = { .id = id, .length = len, .value = (void *)payload };
    struct msm_vfe_cfg_cmd vc = { .cmd_type = CMD_GENERAL, .length = sizeof ic, .value = &ic };
    return msmcam_cfg_ioctl(what, MSM_CAM_IOCTL_CONFIG_VFE, &vc);
}

int front_hw_version(uint32_t *ver)
{
    uint32_t v = 0;
    int rc = vfe("GET_HW_VERSION", VFE_CMD_GET_HW_VERSION, &v, sizeof v);
    if (ver) *ver = v;
    return rc;
}

/* ---- payload builders --------------------------------------------------- */

static void camif(uint32_t w[8])
{
    w[0] = 0x40;                                              /* pipeline output */
    w[1] = 0;
    w[2] = (uint32_t)SENS_H << 16 | SENS_W;                   /* lines, pixels per frame */
    w[3] = (uint32_t)WIN_X0 << 16 | (WIN_X0 + WIN_W - 1);
    w[4] = (uint32_t)WIN_Y0 << 16 | (WIN_Y0 + WIN_H - 1);
    w[5] = 0xFFFFFFFF;
    w[6] = 0;
    w[7] = 0x3FFF3FFF;
}

/* centred crop with the output aspect ratio (vfe_crop_config, zoom 1x) */
static void crop(int ow, int oh, int *x0, int *y0, int *cw, int *ch)
{
    uint32_t a = ((uint32_t)ow << 12) / oh, b = ((uint32_t)WIN_W << 12) / WIN_H;
    int w, h;
    if (a < b) { h = WIN_H; w = (int)((a * (uint32_t)h) >> 12); if (w > WIN_W) w = WIN_W; }
    else { w = WIN_W; h = (int)(((uint32_t)w << 12) / a); if (h > WIN_H) h = WIN_H; }
    if (w < ow) w = ow;
    if (h < oh) h = oh;
    *cw = w; *ch = h;
    *x0 = (WIN_W - w) >> 1; *y0 = (WIN_H - h) >> 1;
}

static uint32_t scale_word(int in, int out)
{
    int k = in / out;
    if (k == 0) k = 1;
    int r = k <= 3 ? 3 : k <= 7 ? 2 : k <= 15 ? 1 : 0;
    uint32_t mult = (uint32_t)(((uint64_t)in << (13 + r)) / (uint64_t)out);
    return (uint32_t)r << 20 | (mult & 0x7FFFF);
}

/* WM i geometry inside the 66-word AXI table (words 6+6i .. 11+6i) */
static void wm(uint32_t *axi, int i, uint32_t ub, int width, int lines)
{
    axi[9 + 6 * i] = ub;
    axi[10 + 6 * i] = (uint32_t)((width + 15) / 16 - 1) << 16 | (uint32_t)(lines - 1);
    axi[11 + 6 * i] = (uint32_t)((width + 7) / 8) << 16 | (uint32_t)(lines - 1) << 4 | 3;
}

static int s12(float v) { int x = (int)lrintf(v); return x < -2048 ? -2048 : x > 2047 ? 2047 : x; }

/* CCM in the VFE's G, B, R channel order; cross terms derived so each
 * hardware row sums to 1.0 (Q7), as the stock packer does */
static void ccm_payload(const float m[9], uint32_t w[13])
{
    int C[9];
    for (int i = 0; i < 9; i++) C[i] = s12(m[i] * 128.0f);
    const int S = 128;
    int v[9] = { C[4], C[5], S - (C[4] + C[5]),     /* G_out <- G, B, R */
                 C[7], C[8], S - (C[7] + C[8]),     /* B_out <- G, B, R */
                 S - (C[0] + C[2]), C[2], C[0] };   /* R_out <- G, B, R */
    for (int i = 0; i < 9; i++) w[i] = (uint32_t)v[i] & 0xFFF;
    w[9] = w[10] = w[11] = 0;                       /* offsets */
    w[12] = 0;                                      /* Q7 */
}

static void gamma_payload(uint32_t w[33])
{
    uint16_t e[64];
    for (int k = 0; k < 64; k++) {
        int base = f3a_gamma_base[k], next = k < 63 ? f3a_gamma_base[k + 1] : 255;
        e[k] = (uint16_t)(base | ((next - base) & 0xFF) << 8);
    }
    w[0] = 0;                                       /* LUT bank 0 */
    for (int i = 0; i < 32; i++) w[1 + i] = e[2 * i] | (uint32_t)e[2 * i + 1] << 16;
}

/* RGB -> YCbCr, full-range BT.601 (the inverse floss_3a assumes) */
static void cconv_payload(uint32_t w[9])
{
    const int a = 128, b = -87, c = 128, d = -41;   /* 0.5, -0.338, 0.5, -0.162 in Q8 */
    w[0] = 77; w[1] = 150; w[2] = 29; w[3] = 0;     /* Y = .299R + .587G + .114B */
    w[4] = (uint32_t)(a & 0xFFF) | (uint32_t)(a & 0xFFF) << 16;
    w[5] = (uint32_t)(b & 0xFFF) | (uint32_t)(b & 0xFFF) << 16;
    w[6] = (uint32_t)(c & 0xFFF) | (uint32_t)(c & 0xFFF) << 16;
    w[7] = (uint32_t)(d & 0xFFF) | (uint32_t)(d & 0xFFF) << 16;
    w[8] = 128 | 128u << 16;
}

static uint32_t wb_word(uint16_t r, uint16_t g, uint16_t b)
{
    return (uint32_t)(g & 0x1FF) | (uint32_t)(b & 0x1FF) << 9 | (uint32_t)(r & 0x1FF) << 18;
}

/* ---- stream on / off ----------------------------------------------------- */

#define PIX0_MASK (PIX_0 << ISPIF_S_STREAM_SHIFT)

int front_hw_stream_on(uint32_t h, int ow, int oh, uint32_t modules)
{
    int e0 = msmcam_cfg_errs;
    if (!msmcam_handle_ok(h)) { msmcam_log("REFUSE: instance handle %#x invalid", h); return -1; }
    if (!front_size_ok(ow, oh)) { msmcam_log("REFUSE: output %dx%d unsupported", ow, oh); return -1; }
    uint32_t ver = 0;
    front_hw_version(&ver);
    if ((modules & FM_ROLLOFF) && ver != 0x30408 && ver != 0x3040F) {
        msmcam_log("VFE hw version %#x is not VFE 3.3: PCA rolloff disabled", ver);
        modules &= ~FM_ROLLOFF;
    }
    msmcam_log("front stream on: %dx%d, modules %#x, VFE %#x", ow, oh, modules, ver);

    struct ispif_cfg_data ic;
    memset(&ic, 0, sizeof ic);

    struct msm_camera_vfe_params_t vp;
    memset(&vp, 0, sizeof vp);
    vp.operation_mode = VFE_OUTPUTS_PREVIEW;
    msmcam_axi_cmd("AXI_RESET", CMD_AXI_RESET, &vp, sizeof vp, 0);
    vfe("VFE_RESET", VFE_CMD_RESET, NULL, 0);
    uint32_t outmode = VFE_OUTPUTS_PREVIEW;
    msmcam_cfg_ioctl("SET_VFE_OUTPUT_TYPE", MSM_CAM_IOCTL_SET_VFE_OUTPUT_TYPE, &outmode);
    msmcam_ispif("ISPIF_OFF_IMMEDIATELY", ISPIF_SET_OFF_IMMEDIATELY, PIX0_MASK | ISPIF_OFF_IMMEDIATELY);
    ic.cfgtype = ISPIF_SET_CFG;
    ic.cfg.ispif_params.len = 1;
    ic.cfg.ispif_params.params[0] = (struct msm_ispif_params){ .intftype = PIX0, .cid_mask = 1 << 0, .csid = 1, .vfe_intf = VFE0 };
    msmcam_cfg_ioctl("ISPIF_SET_CFG", MSM_CAM_IOCTL_ISPIF_IO_CFG, &ic);
    msmcam_sensor_cfg("CFG_STOP_STREAM", CFG_STOP_STREAM, 0, 0);
    /* rs indexes s5k6b2yx_dimensions[] (msm_sensor.c CFG_SET_MODE): 0 = 1936x1090
     * preview/snapshot (1 is the 176x104 "vision" mode, 2 the 24 fps PIP mode) */
    msmcam_sensor_cfg("CFG_SET_MODE", CFG_SET_MODE, 0, 0);
    struct sensor_cfg_data s;
    memset(&s, 0, sizeof s);
    s.cfgtype = CFG_SET_FPS;
    s.cfg.fps.fps_div = 1024;
    s.cfg.fps.f_mult = 1024;
    msmcam_cfg_ioctl("CFG_SET_FPS", MSM_CAM_IOCTL_SENSOR_IO_CFG, &s);

    uint32_t w[64];
    camif(w);
    vfe("CAMIF_CFG", VFE_CMD_CAMIF_CFG, w, 32);
    int x0, y0, cw, ch;
    crop(ow, oh, &x0, &y0, &cw, &ch);
    uint32_t fov[2] = { (uint32_t)x0 << 16 | (uint32_t)(x0 + cw - 1), (uint32_t)y0 << 16 | (uint32_t)(y0 + ch - 1) };
    vfe("FOV_CFG", VFE_CMD_FOV_CFG, fov, sizeof fov);
    uint32_t sc[7] = { 3, (uint32_t)ow << 16 | (uint32_t)cw, scale_word(cw, ow), 0,
                       (uint32_t)oh << 16 | (uint32_t)ch, scale_word(ch, oh), 0 };
    vfe("MAIN_SCALER_CFG", VFE_CMD_MAIN_SCALER_CFG, sc, sizeof sc);
    if (modules & FM_LINEARIZATION) vfe("LINEARIZATION_CFG", VFE_CMD_LINEARIZATION_CFG, tab_linearization, sizeof tab_linearization);
    if (modules & FM_DEMOSAIC) vfe("DEMOSAICV3", VFE_CMD_DEMOSAICV3, tab_demosaic, sizeof tab_demosaic);
    cconv_payload(w);
    vfe("CHROMA_EN_CFG", VFE_CMD_CHROMA_EN_CFG, w, 36);
    if (modules & FM_ROLLOFF) vfe("PCA_ROLL_OFF_CFG", VFE_CMD_PCA_ROLL_OFF_CFG, tab_pca_rolloff, sizeof tab_pca_rolloff);
    vfe("DEMUX_CFG", VFE_CMD_DEMUX_CFG, tab_demux, sizeof tab_demux);

    struct f3a_state st;
    f3a_init(&st, 0, 50);
    struct f3a_out o;
    f3a_current(&st, &o);
    uint32_t wbw = wb_word(o.wb_q7[0], o.wb_q7[1], o.wb_q7[2]);
    vfe("WB_CFG", VFE_CMD_WB_CFG, &wbw, 4);
    ccm_payload(st.ccm, w);
    vfe("COLOR_COR_CFG", VFE_CMD_COLOR_COR_CFG, w, 52);
    gamma_payload(w);
    vfe("RGB_G_CFG", VFE_CMD_RGB_G_CFG, w, 132);
    uint32_t clamp[2] = { 0x00FFFFFF, 0 };
    vfe("OUT_CLAMP_CFG", VFE_CMD_OUT_CLAMP_CFG, clamp, sizeof clamp);
    uint32_t subs[3] = { 0x30, 0, 0 };
    vfe("CHROMA_SUBS_CFG", VFE_CMD_CHROMA_SUBS_CFG, subs, sizeof subs);
    uint32_t op[8] = { 0, 0 /* stats_comp */, 1 /* HFR off */, (uint32_t)front_vfe_cfg, modules, 0, 0, 1 /* Bayer */ };
    vfe("OPERATION_CFG", VFE_CMD_OPERATION_CFG, op, sizeof op);

    uint32_t axi[66];
    memset(axi, 0, sizeof axi);
    axi[2] = 0x02AAA771;
    axi[3] = 0x00000200;                    /* XBAR: WM1 carries CrCb (NV21) */
    wm(axi, 0, 0x000000EF, ow, oh);         /* WM0: Y */
    wm(axi, 1, 0x00F00077, ow, oh / 2);     /* WM1: CrCb */
    axi[48] = 0x00010000;                   /* out0 = WM0 | WM1 << 16 */
    axi[50] = h;
    axi[63] = 3;                            /* pixel interface on */
    msmcam_axi_cmd("AXI_CFG_PRIM", CMD_AXI_CFG_PRIM, axi, sizeof axi, VFE_CMD_AXI_OUT_CFG);

    front_set_exposure(o.gain_reg, o.lines);

    memset(&vp, 0, sizeof vp);
    vp.operation_mode = VFE_OUTPUTS_PREVIEW;
    vp.capture_count = 0xFFFFFFFF;
    vp.port_info = 1;
    vp.cmd_type = AXI_CMD_PREVIEW;
    msmcam_axi_cmd("AXI_START", CMD_AXI_START, &vp, sizeof vp, 0);
    vfe("VFE_START", VFE_CMD_START, &vp, sizeof vp);

    struct msm_camera_csid_vc_cfg vc = { .cid = 0, .dt = 0x2B, .decode_format = CSI_DECODE_10BIT };
    struct msm_camera_csid_params cp = { .lane_cnt = 1, .lane_assign = 0xE4, .phy_sel = 0,
                                         .lut_params = { .num_cid = 1, .vc_cfg = &vc } };
    struct csid_cfg_data cs = { .cfgtype = CSID_CFG };
    cs.cfg.csid_params = &cp;
    msmcam_cfg_ioctl("CSID_CFG", MSM_CAM_IOCTL_CSID_IO_CFG, &cs);
    struct msm_camera_csiphy_params pp = { .lane_cnt = 1, .settle_cnt = 27, .lane_mask = 0x1, .combo_mode = 0 };
    struct csiphy_cfg_data phy = { .cfgtype = CSIPHY_CFG, .csiphy_params = &pp };
    msmcam_cfg_ioctl("CSIPHY_CFG", MSM_CAM_IOCTL_CSIPHY_IO_CFG, &phy);
    msmcam_ispif("ISPIF_ON_FRAME_BOUNDARY", ISPIF_SET_ON_FRAME_BOUNDARY, PIX0_MASK | ISPIF_ON_FRAME_BOUNDARY);
    msmcam_sensor_cfg("CFG_START_STREAM", CFG_START_STREAM, 0, 0);
    msmcam_log("front stream on: %d config errors", msmcam_cfg_errs - e0);
    return msmcam_cfg_errs > e0 ? -1 : 0;
}

void front_hw_stream_off(void)
{
    struct msm_camera_vfe_params_t vp;
    memset(&vp, 0, sizeof vp);
    vp.operation_mode = VFE_OUTPUTS_PREVIEW;
    vp.port_info = 1;
    vp.cmd_type = AXI_CMD_PREVIEW;
    msmcam_axi_cmd("AXI_STOP", CMD_AXI_STOP, &vp, sizeof vp, 0);
    msmcam_ispif("ISPIF_OFF_FRAME_BOUNDARY", ISPIF_SET_OFF_FRAME_BOUNDARY, PIX0_MASK | ISPIF_OFF_FRAME_BOUNDARY);
    msmcam_sensor_cfg("CFG_STOP_STREAM", CFG_STOP_STREAM, 0, 0);
    uint8_t sync_abort = 1;
    msmcam_axi_cmd("AXI_ABORT", CMD_AXI_ABORT, &sync_abort, 1, 0);
}

/* ---- runtime 3A updates -------------------------------------------------- */

int front_set_exposure(uint16_t gain_reg, uint32_t lines)
{
    if (gain_reg < 32) gain_reg = 32;
    if (gain_reg > 512) gain_reg = 512;
    if (lines < 1) lines = 1;
    if (lines > 65000) lines = 65000;
    struct sensor_cfg_data s;
    memset(&s, 0, sizeof s);
    s.cfgtype = CFG_SET_EXP_GAIN;
    s.cfg.exp_gain.gain = gain_reg;
    s.cfg.exp_gain.line = lines;
    return msmcam_cfg_ioctl("CFG_SET_EXP_GAIN", MSM_CAM_IOCTL_SENSOR_IO_CFG, &s);
}

int front_set_wb(uint16_t r, uint16_t g, uint16_t b)
{
    uint32_t wbw = wb_word(r, g, b);
    int rc = vfe("WB_UPDATE", VFE_CMD_WB_UPDATE, &wbw, 4);
    if (rc == 0) rc = vfe("UPDATE", VFE_CMD_UPDATE, NULL, 0);
    return rc;
}

int front_set_ccm(const float m[9])
{
    uint32_t w[13];
    ccm_payload(m, w);
    int rc = vfe("COLOR_COR_UPDATE", VFE_CMD_COLOR_COR_UPDATE, w, 52);
    if (rc == 0) rc = vfe("UPDATE", VFE_CMD_UPDATE, NULL, 0);
    return rc;
}
