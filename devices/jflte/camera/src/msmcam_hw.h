/*
 * msmcam_hw.h - FLOSS msm_camera (kernel 3.4, msm-jf) server-side hardware
 * sequence for the jflte rear camera (Fujitsu M10MO "jc") over VFE 3.2
 * RDI0+RDI1. Shared by cam_rdi (M1 test) and floss_camd (M2 daemon).
 * Values and order: M1_RDI_RECIPE.md.
 * SPDX-License-Identifier: GPL-2.0-only
 */
#ifndef MSMCAM_HW_H
#define MSMCAM_HW_H
#include <stdint.h>

#define MSMCAM_SERVER_NODE "/dev/video100"
#define MSMCAM_CAM_NODE "/dev/video0"
#define MSMCAM_W 1440
#define MSMCAM_H 1080
#define MSMCAM_Y_SIZE (MSMCAM_W * MSMCAM_H)
#define MSMCAM_C_SIZE (MSMCAM_W * MSMCAM_H / 2)
/* stream size actually configured (jc preview/movie sizes the RDI path
 * carries unscaled; set from the preview instance's S_FMT) */
extern int msmcam_w, msmcam_h;
int msmcam_size_ok(int w, int h);
/* RDI2 capture frame as the stock stack sized it: 2816-byte lines x 4101 */
#define MSMCAM_RDI2_W 2816
#define MSMCAM_RDI2_H 4101
#define MSMCAM_RDI2_SIZE (MSMCAM_RDI2_W * MSMCAM_RDI2_H)

/* FLOSS HAL -> daemon control channel: VIDIOC_S_CTRL on the video node is
 * forwarded by the kernel to the server as MSM_V4L2_SET_CTRL {id, value}.
 * id = MSMCAM_CID_NATIVE | address << 8 | jc native mode,
 * value = value_1 << 16 | value_2. The daemon executes only whitelisted
 * modes (never firmware, flash or factory commands). */
#define MSMCAM_CID_NATIVE 0x08F10000u   /* V4L2_CID_PRIVATE_BASE + 0xF10000 */
#define MSMCAM_CID_MASK 0xFFFF0000u

extern int msmcam_srv, msmcam_cfg;      /* server node, config node fds */
extern int msmcam_cfg_errs;
extern volatile uint32_t msmcam_handle; /* validated preview instance handle */
extern volatile uint32_t msmcam_handle_rdi2; /* validated RDI2 (capture) instance handle, or 0 */
extern void (*msmcam_log)(const char *fmt, ...);

int msmcam_firmware_safe(int require_checked, char *fw, int fwn);
int msmcam_node_held_by_other(const char *node);
void msmcam_find_subdev_revisions(void);
int msmcam_handle_ok(uint32_t h);
int msmcam_handle_rdi2_ok(uint32_t h);
int msmcam_native(uint16_t mode, uint16_t address, uint16_t v1, uint16_t v2);
int msmcam_native_allowed(uint16_t mode);
int msmcam_hw_init(void);
int msmcam_hw_stream_on(void);
void msmcam_hw_stream_off(void);
void msmcam_hw_release(void);
int msmcam_read_line(const char *path, char *buf, int n);

/* config-node primitives (shared with the front-camera path, msmcam_front.c) */
int msmcam_cfg_ioctl(const char *what, unsigned long req, void *arg);
int msmcam_sensor_cfg(const char *what, int type, int mode, int rs);
int msmcam_axi_cmd(const char *what, int cmd_type, void *val, uint16_t len, int id);
int msmcam_ispif(const char *what, int type, uint32_t cmd_or_ver);

#endif
