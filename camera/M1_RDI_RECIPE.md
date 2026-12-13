# M1 recipe: rear-camera (jc / M10MO) frames over VFE 3.2 RDI

Sources:
- the GPL kernel (`deps/kernel-jf`, msm-jf);
- two ioctl traces of the stock `mm-qcamera-daemon` during one Snap preview at 1920×1080, captured on 2026-12-12 with an LD_PRELOAD recorder of the calls into the GPL kernel driver. The recorder is not part of this repository, and the project stopped using tracing after this milestone; everything later is static analysis. The daemon was run with its init identity (uid 1006, groups 1000/1003/1004/3003, SELinux `mm-qcamerad`) via `tools/runas_camera.c`, in a clean environment.

No proprietary code was read: only the values crossing the kernel boundary.

## Trace pitfalls (learned the hard way)

- A daemon started as root, in the `su` domain, or with adb's `TMPDIR`, cannot serve the HAL. The HAL→daemon Unix socket `/data/cam_socket0` gets the wrong owner or label. The stock daemon then crashes in its own `mctl_release` (null function pointer).
- A stale `/data/cam_socket0` labelled `system_data_root_file` breaks even the init-started service until it is deleted. The correct label is `camera_socket`.

## Kernel-side sequence (config node `/dev/msm_camera/config0`), in stock order

| # | ioctl (nr) | payload |
|---|---|---|
| 1 | GET_SENSOR_INFO (1) | |
| 2 | SENSOR_IO_CFG (21) CFG_SENSOR_INIT (0x1d) | mode 0, rs 1 (word 4) |
| 3 | SET_MCTL_SDEV (58) ×3 | {rev 8, AXI_DEV 5}, {rev 9, VFE_DEV 4}, {rev 6, type 3}. rev = devnode number from media enumeration. |
| 4 | AXI_INIT (66) | `dual_enabled` byte **1** |
| 5 | SENSOR_IO_CFG CFG_GET_CSI_PARAMS (0x2e) | kernel returns 0x010f00e4 (lane_assign 0xE4, lane_mask 0xF) |
| 6 | CSIPHY_IO_CFG (64) CSIPHY_INIT (0) | params ignored |
| 7 | CSID_IO_CFG (63) CSID_INIT (0) | returns csid_version 0x02000011 |
| 8 | ISPIF_IO_CFG (54) ISPIF_INIT (0) | csid_version 0x02000011 |
| 9 | AXI_LOW_POWER_MODE (70) ×2 | value 0 |
| 10 | INTF_MCTL_MAPPING_CFG (71) | {is_bayer 0, vnode 0, num 2, modes {8, 9}} |
| 11 | ISPIF SET_CFG (1) | len 3: {RDI0 (1), cid_mask 0x1, csid 0, vfe 0}, {RDI1 (3), 0x2, 0, 0}, {RDI2 (4), 0x10, 0, 0} |
| 12 | AXI_CONFIG (16) CMD_AXI_RESET (0xe3) | isp_cmd id 0, 20 bytes: vfe_params {op_mode 0x3800, …} |
| 13 | SET_VFE_OUTPUT_TYPE (50) | uint32 0x3800 (RDI0, RDI1, RDI2) |
| 14 | ISPIF SET_OFF_IMMEDIATELY (4) | cmd 0x1a4 = ISPIF_STREAM(RDI0, RDI1, RDI2; OFF_IMM; VFE0) |
| 15 | SENSOR_IO_CFG CFG_STOP_STREAM (0x2d) | |
| 16 | SENSOR_IO_CFG CFG_SET_MODE (0) | mode 2, rs 1 |
| 17 | AXI_CONFIG cmd 0x7000 (CFG_TERT1, TERT2, TERT3) | isp_cmd id 6, 264 bytes: the table below |
| 18 | AXI_CONFIG CMD_AXI_START (0xe1) | vfe_params {op_mode 0x3800, capture_count 0xFFFFFFFF, skip_reset 0, stop_imm 0, port_info 0x1c, inst_handle 0, cmd_type 1} |
| 19 | CSID_IO_CFG CSID_CFG (1) | lane_cnt 4, lane_assign 0xE4, phy_sel 0, 3 CIDs: {0, dt 0x30, 8-bit}, {1, dt 0x31, 8-bit}, {4, dt 0x32, 8-bit} |
| 20 | CSIPHY_IO_CFG CSIPHY_CFG (1) | lane_cnt 4, settle_cnt 27, lane_mask 0xF, combo 0 |
| 21 | ISPIF SET_ON_FRAME_BOUNDARY (2) | cmd 0x1a1 |
| 22 | SENSOR_IO_CFG CFG_START_STREAM (0x2c) | |
| … | frames | config-node events (PICT_PP_DONE (20) traffic, V4L2 DQEVENT); buffers through the video node |
| stop | AXI_CONFIG CMD_AXI_STOP (0xe2) | same vfe_params |
| | ISPIF SET_OFF_FRAME_BOUNDARY (3) | cmd 0x1a2 |
| | AXI_CONFIG 0xe4 | 1-byte value 1 |

The ISP sends **user-defined CSI data types 0x30/0x31/0x32 on virtual-channel CIDs 0/1/4**, not standard YUV (0x1E).

AXI payload for the 1920×1080 preview mode (66 × u32, `vfe32_config_axi` layout):

```
[ 0] 00000000 00000000 02aaa771 c1a10000 000000e1 00000000 00000000 00000000
[ 8] 00000000 00000000 00000000 00000000 00000000 00000000 00000000 00000000
[16] 00000000 00000000 00000000 00000000 00000000 0168013f 00590437 00b44373
[24] 00000000 00000000 00000000 02a80077 0059021b 00b421b3 00000000 00000000
[32] 00000000 0320009f 00af0004 01600043 00000000 00000000 00000000 00000000
[40..47] 0
[48] 00000000 00000000 00000000 00000000 00000000 00000000 00000002 00000000
[56] 80810081 00000003 00000000 80810081 00000004 00000000 808a0082 00070007
[64] 30000014 60000044
```

How to read it:
- Write masters 2, 3 and 4 are configured: words 3–5 of each 6-word block, at [21–23], [27–29] and [33–35].
- The outputs are out2 = WM2, out3 = WM3, out4 = WM4. Each carries its video instance handle: 0x80810081 for RDI0/RDI1 and 0x808a0082 for RDI2. A FLOSS server must substitute its own handles from `MSM_V4L2_PID_INST_HANDLE`. A wrong handle hits a kernel `BUG_ON` in `msm_mctl_buf.c`.
- [63] is `PIXEL_IF_CFG`.
- [64–65] are RDI0/RDI1_CFG.

## Video-node side (done by the HAL in mediaserver, untraced; from the source map)

1. S_PARM with extendedmode RDI/RDI1/RDI2, then read back `inst_handle`.
2. S_FMT (multi-plane). The server answers `MSM_V4L2_VID_CAP_TYPE` with `img_plane_info` and non-zero plane sizes.
3. REQBUFS, then QBUF with three or more ION dma-buf fds per stream.
4. STREAMON. The kernel sends MSM_V4L2_STREAM_ON to the server, which performs steps 9–22 and replies.
5. DQBUF.
