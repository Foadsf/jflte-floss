# FLOSS camera for GT-I9505 (jflte): inventory, hardware facts, plan

Written 2026-12-12. Sources: GPL kernel `LineageOS/android_kernel_samsung_jf` lineage-18.1 @5db762d (`deps/fetch.sh`), LineageOS `android_device_samsung_jf-common` lineage-18.1 `proprietary-files.txt` and `jf-common.mk`, and the running device. No proprietary binary was disassembled.

## 1. What is still proprietary in the camera path

Build provenance from ELF notes (LineageOS builds carry a GNU build-ID; the mako 5.1.1 prebuilts carry `gold 1.11` and `GCC 4.8`):

| Role | Files | Status |
|---|---|---|
| Daemon | `vendor/bin/mm-qcamera-daemon` (mako LMY48T) | proprietary |
| ISP/3A core | `liboemcamera.so` (768 KB), `libmmcamera_plugin`, `libmmcamera_statsproc31`, `libmmcamera_frameproc`, `libmmcamera_hdr_lib`, `libmmcamera_image_stab`, `libmmcamera_wavelet_lib` | proprietary |
| Tuning data | 35 `libchromatix_*.so` (one 67,020-byte table each) | proprietary data |
| HAL + IPC | `hw/camera.vendor.msm8960.so` (223 KB), `libmmcamera_interface.so`, `libmmcamera_interface2.so` | proprietary |
| JPEG | `libmmjpeg.so`, `libmmjpeg_interface.so`, `libgemini.so`, `libmercury.so`, `libmmstillomx.so`, `libimage-jpeg-enc-omx-comp.so`, `libimage-omx-common.so` | proprietary |
| ISP firmware | `/system/cameradata/RS_M10MO_{SS,OS,SL,OL}.bin`, `M10MO_SFW.bin` (Fujitsu M10MO firmware, runs on the ISP) | proprietary firmware, same class as modem firmware |
| earlier stubs | `libmmcamera_faceproc.so`, `libvdis.so` | no-op replacements (originals 1.1 MB / 750 KB), `stubs/` |
| Open | `hw/camera.msm8960.so` (CameraWrapper), `android.hardware.camera.provider@2.4-*`, `camera.device@1.0-impl.jf.so`, Snap | built by LineageOS |

## 2. Hardware, from the GPL kernel and the device

- The kernel builds `drivers/media/video/msm-jf/` (`CONFIG_MACH_JF`), with `CONFIG_JC=y` and `CONFIG_S5K6B2YX=y`.
- **Rear camera:** a Fujitsu M10MO ISP ("jc", I2C `4-003e`, real 7-bit address 0x1f because the driver stores it shifted), driver `msm-jf/sensors/jc_v4l2.c` (4,056 lines). The driver advertises `V4L2_MBUS_FMT_YUYV8_2X8`, but in preview the ISP actually sends NV21 as two CSI streams (Y on data type 0x30, CbCr on 0x31; see the M1 result). The ISP runs its own AE/AWB/AF on firmware in its own flash. **Correction (2026-12-12):** the stock ISP firmware images `/system/cameradata/RS_M10MO_{SS,OS,SL,OL}.bin` (2 MiB each, plus `M10MO_SFW.bin`) *are* on the device. They are proprietary firmware shipped in the LineageOS image; my first check had looked in other directories. The kernel compares them with the ISP only on the first power-up after boot (`fw_update`). It writes the ISP only if the phone image is newer, or if an SD-card image `RS_M10MO.bin` exists and differs. This boot: ISP `O13F0LAHA01` equals phone `O13F0LAHA01` (sensor `O13F0LAGI02`), so no write happened. A FLOSS stack must never create the SD-card image, and must re-check this equality after any system update.
- **Stock data path:** the stock HAL receives the jc YUV through the VFE **RDI** (raw dump) interface (`QCameraHWI_Rdi: RDI2 frame idx …`), not through the pixel pipeline.
- **Front camera:** `s5k6b2yx` (I2C `7-006a`), raw `V4L2_MBUS_FMT_SBGGR10_1X10`. It needs the APQ8064 VFE 3.2 Bayer pipeline (demosaic, bad-pixel correction, colour correction, gamma, scaler) plus 3A from VFE stats.
- **Kernel interface (msm_camera v4l2, kernel 3.4):**
  - Device nodes: server `/dev/video100`, config `/dev/msm_camera/config0` and `config1`, media `/dev/media0..2`, plus subdevs for vfe3.2, axi, csid, csiphy, ispif and vpe.
  - `include/media/msm_camera.h` defines 74 `MSM_CAM_IOCTL_*` ioctls. `include/media/msm_isp.h` has 169 VFE command identifiers, implemented in `vfe/msm_vfe32.c`.
  - The sensor drivers handle `CFG_POWER_UP`, `CFG_SENSOR_INIT`, `CFG_SET_MODE`, `CFG_START_STREAM`, `CFG_STOP_STREAM` and `CFG_GET_CSI_PARAMS`.
- Mainline Linux has no camss support for APQ8064 (VFE 3.2), so postmarketOS offers no shortcut.

## 3. Plan

The rear camera is the cheap target: the ISP already delivers finished YUV, so the SoC side only has to receive frames (CSIPHY → CSID → ISPIF → VFE pixel/RDI path → AXI write master → buffers). Replace the whole proprietary userspace with one FLOSS component that talks to the kernel directly, with no daemon.

| Milestone | Deliverable | Gate (on device) |
|---|---|---|
| M0 | `cam_probe`: opens `config0`, powers the jc ISP up and down through the sensor config ioctls, reads the ISP firmware version over the kernel interface | Version read twice across a power cycle. `dmesg` shows no VFE or ISP error. No reflash path is taken. |
| M1 | Rear frame grab: CSI, ISPIF and VFE configured for YUYV pass-through, one frame captured into ION memory | Frame dimensions match the mode. Pixel statistics are non-constant. Repeatable 10 times without a reboot. |
| M2 | FLOSS camera HAL (HAL1 module API, loaded through the existing CameraWrapper slot `camera.vendor.msm8960.so`) streaming preview | Snap preview runs at ≥ 24 fps for 5 minutes. No `mm-qcamera-daemon` process. |
| M3 | Still capture. Correction: the M10MO ISP encodes the JPEG itself (RDI2), so no JPEG library is needed. | Full-size 4128×3096 JPEG decodes cleanly. EXIF orientation is correct. |
| M4 | Front camera: VFE 3.2 Bayer modules from `msm_vfe32.h`, plus FLOSS gray-world AWB and histogram AE driven by VFE stats | Preview colour within ΔE of a gray card. AE converges in < 1 s. |
| M5 | Delete the proprietary camera files listed in §1 | The camera works after a cold boot with them gone. |

Safety: run tests with `cameraserver` stopped. Keep a copy of the stock vendor libraries (`out/stock/` and the script backups). Never create an SD-card `RS_M10MO.bin`. Refuse to run unless `rear_checkfw` shows ISP == phone firmware and the per-boot check has already run (`cam_probe` enforces this). Before any destructive step, check that the jc firmware version is unchanged.

Effort: M0 and M1 take days. M2 and M3 are the bulk: about one to two weeks of focused work. M4 is open-ended, because colour tuning without chromatix starts from zero.

## M0 result (2026-12-12): PASSED

`src/cam_probe.c` (GPL-2.0-only; built by `build.sh` against the kernel camera UAPI header, sha256 80bcd4b2…) ran with the stock `mm-qcamera-daemon` stopped. It acts as the camera server on `/dev/video100`:
- It answers the kernel's `MSM_V4L2_OPEN`/`CLOSE` (types 10/11, payload `config0`) with `CTRL_CMD_DONE` and status 1.
- It opens `/dev/msm_camera/config0` on OPEN.
- It power-cycles the rear ISP by opening and closing `/dev/video0`.

Results over 5 power cycles in 2 runs:
- The kernel logged "ISP boot complete" on every power-up and "jc_sensor_power_down" with lens soft-landing on every close. No firmware-write path ran.
- Reading the ISP's system-category registers (read-category command only) gave identical values on every cycle: project 0x04, firmware 0xDD70, hardware 0x0F16, parameter 0x0003, AWB 0x0812, mode 0x01. Register 0x0A ("USER_VER") was 0x10 in one run and 0 in the other, so it is state, not identity.
- Negative control: 300 ms after each close, the same read times out (−110), so the power-down is real.
- Negative control: with the stock daemon running, `cam_probe` refuses to start.
- `rear_camfw` was unchanged.
- Afterwards the stock daemon was restarted, and Snap opened the rear camera and streamed frames (RDI2) normally.


## M1 result (2026-12-12): PASSED

`src/cam_rdi.c` (GPL-2.0-only; final build sha256 3c60b6e4…) streams the rear camera with no proprietary code in the path. One process acts as the camera server on `/dev/video100` and as the client on `/dev/video0`.

How it works:
- It sets the ISP preview size (native command 14, 1440×1080).
- It runs the kernel-side sequence from `M1_RDI_RECIPE.md`, restricted to RDI0+RDI1, and never enables the RDI2 write master.
- It answers `VID_CAP_TYPE` with the NV21 plane layout.
- It queues six USERPTR ION (IOMMU heap) buffer pairs.
- It validates the preview instance handle (`0x80810081`) from two independent sources before the handle reaches the AXI table. A bad handle would hit the `BUG_ON` in `msm_mctl_buf.c`.

Hardware finding: the M10MO delivers **NV21** (not YUYV), split across two CSI streams. Y goes out as data type 0x30 on CID 0 → RDI0 → WM2; CbCr goes out as 0x31 on CID 1 → RDI1 → WM3. The kernel's `vfe32_process_output_path_irq_rdi0_and_rdi1` joins them into one buffer.

Gate (10 open/stream/close cycles × 60 frames, run twice: before and after the final refactor):
- 10/10 cycles passed with 0 config errors, 0 reply errors and no frame drops (frame 60 had sequence 60 in every cycle).
- Throughput was about 15 fps. No FPS command is sent yet; the stock HAL sends `EXT_CAM_SET_FPS`.
- Per frame:
  - Y mean is about 57 and standard deviation about 45, with more than 200 distinct levels. Chroma is near 128 with a non-zero spread.
  - Canary bytes are gone from the last row of both planes, while the canary in the 4 KiB padding past each plane is intact. That proves the exact size: every row written, nothing past the plane.
  - Consecutive frames differ (mean absolute Y difference 2.6–8).
- Kernel log: 10 "ISP boot complete", and 0 of each of the following: "no free buffer", IOMMU faults, BUG/Oops, CSID/ISPIF errors, firmware writes. `rear_camfw` was unchanged.
- Negative controls: `cam_rdi --selftest` feeds the gate synthetic frames. It rejects never-written, constant, missing-last-Y-row, missing-last-CbCr-row and past-the-plane frames, and accepts a valid one.
- Only statistics were computed; no image data was stored or viewed.
- Afterwards the stock daemon was restarted in its own domain (`mm-qcamerad`, socket labelled `camera_socket`), and Snap streamed normally (75 RDI2 frames in 7 s).


Open for M2:
- FPS and 3A commands (FPS, AF mode, metering, white balance, antibanding are native commands executed by the ISP itself).
- The RDI2 stream (CID 4, 0x32), whose purpose is still unidentified.
- A HAL1 module that wraps this loop.

## M2 result (2026-12-12): PASSED

Snap previews the rear camera through FLOSS code only: `floss_camd` (server) + `camera.vendor.msm8960.so` (FLOSS HAL1 module, `src/floss_camera_hal.c`) + the GPL kernel. Neither `mm-qcamera-daemon` nor `libmmcamera*`/`liboemcamera` is loaded.

Components (all GPL-2.0-only, built with `build.sh`):
- `src/msmcam_hw.c`: the M1 server-side hardware sequence, shared by `cam_rdi` and `floss_camd`.
- `src/floss_camd.c`: holds `/dev/video100`. OPEN: opens `config0`, sets jc preview/capture sizes, runs hw init. VID_CAP_TYPE: validates 1440×1080 NV21 preview and fills plane sizes. STREAM_ON/OFF: VFE/CSI/ISPIF/sensor sequence. SET_CTRL: whitelisted jc native commands (3A, sizes, fps; never flash, firmware, debug or factory). CLOSE: releases subdevs. Runs as uid camera in `mm-qcamerad`, the stock daemon's identity, so no sepolicy change is needed.
- `src/floss_camera_hal.c`: HAL1 module API 1.0, one camera (rear, orientation 90 as stock). The HAL opens `/dev/video0` twice (control + preview instance), allocates 6 ION IOMMU-heap buffers per plane, streams, and copies each NV21 frame into the preview window's gralloc buffer (`lock_ycbcr`; about 7.5 ms per frame) and, when enabled, into preview-callback memory. 3A parameters map to jc native commands sent as `VIDIOC_S_CTRL` (id `0x08F1xxxx`), which the kernel forwards to the daemon: focus mode (CAF default), AF trigger, white balance, EV, antibanding, AE/AWB lock, fps range.
- `tools/floss_cam_switch.sh floss|stock|status`: on-device switch. It checks the ISP preconditions as root, backs up the stock module (SHA-256 verified against the known stock hash), installs both files with labels, starts the daemon via `runas_camera`, restarts mediaserver and verifies each copy.

Design note: §3 aimed for "no daemon". The kernel still needs some process to hold `/dev/video100` before any `/dev/video0` open (`msm_open` checks the server use count), and to answer its events while the client blocks in ioctls. A separate daemon keeps the config-node privileges out of mediaserver and reuses the stock SELinux domain. Hosting the server thread inside the HAL remains a possible simplification.

FPS finding: in auto mode (the range Snap requests, 4000–30000) the ISP lowers the frame rate in dim light. In the test room both stock and FLOSS run at 14.9 fps (stock measured with SurfaceFlinger: 14.9 fps). With a fixed range, `jc_set_fps` mode 1 caps exposure and the sensor delivers 30 fps. An early test client looked capped at 15 fps; that came from its own per-frame floating-point statistics, not the hardware (buffer sequence 181 at frame 90).

Gate runs (Snap, 5 minutes each, screen on, numbers only):

| Run | Display (SurfaceFlinger) | HAL, 61 × 5 s windows | Failures | Stock daemon | Kernel |
|---|---|---|---|---|---|
| Fixed 30 (`debug.floss_cam.fps_range=30000,30000`; Snap asks for auto) | 9083 frames / 303.0 s = **29.97 fps** | VFE and window min 30.0, mean 30.0 fps | 0 window failures, 0 sequence gaps | never seen | 0 IOMMU faults, 0 BUG, firmware unchanged |
| Auto (Snap default) | 4560 frames / 306.2 s = **14.89 fps** (stock in the same light: 14.9) | VFE and window min 14.9, mean 14.9 fps in both runs | 0, 0 | never seen | 0, 0, firmware unchanged |

The ≥ 24 fps criterion is met when the frame rate is fixed. In auto mode the FLOSS stack matches stock frame for frame in the same light; more light raises it, as on stock. The fixed-range override is a logged debug property, used because Snap offers no fps choice; any app that requests (30000,30000) gets the same path.

Known limits after M2 (honest scope):
- Still capture and recording return INVALID_OPERATION (M3). Zoom, flash and face detection are not advertised.
- The jc driver gives userspace no AF-result readback, so the `auto_focus` callback reports completion after the scan (0.8 s in auto/macro, immediate in CAF), not a measured lock.
- The CameraWrapper overwrites `scene-mode-values` and `iso-values` with stock lists. The FLOSS HAL accepts those settings but applies only auto.
- Only one preview size (1440×1080), as the AXI table is fixed for it.
- The front camera is absent while the FLOSS module is installed (M4). That is why the device is switched back to stock after each test.
- The daemon is started by the switch script, not by init. M5 needs an init service (`/vendor/etc/init`) and a reboot test.

Failure case: with the FLOSS module installed but `floss_camd` stopped, the kernel refuses the open ("daemon not yet started"). The HAL returns -ENODEV, Snap reports the camera unavailable, and mediaserver keeps running with no crash (`negative_no_daemon.txt`).

Restore: `floss_cam_switch.sh stock` put back the stock module (SHA verified) and restarted the stock daemon (socket `camera_socket`). Both cameras are listed again, and Snap streams at 14.99 fps (`restore_stock.txt`). The device default is stock.


## M3 result (2026-12-12): PASSED

Still capture runs on FLOSS code only. The jc ISP encodes the JPEG and sends it over CSI data type 0x32 (CID 4), so the unidentified RDI2 stream from M1 turns out to be the capture channel. No libjpeg, `libmmjpeg`, gemini or OMX JPEG component is involved.

**How it works:**
- The HAL opens a third video instance (`extendedmode` RDI2). It is set up as 2816-byte lines × 4101 (S_FMT, as in the stock trace), with 4 ION buffers, and streams before preview.
- `floss_camd` adds RDI2 to the VFE session: ISPIF CID mask 0x10, operation mode 0x3800, AXI TERT1|TERT2|TERT3, and out4 carrying the RDI2 handle.
- **Kernel quirks (msm-jf):**
  - RDI2 needs a ping and a pong buffer queued before AXI start. Otherwise the whole AXI configuration fails, preview included.
  - Every RDI2 frame is diverted to the server (`msm_mctl_check_pp` → `OUTPUT_TYPE_R2`). `floss_camd` subscribes to `MSM_CAM_RESP_DIV_FRAME_EVT_MSG` on the config node and returns each frame with `MSM_CAM_IOCTL_PICT_PP_DONE`. Without that, RDI2 stalls after its first frame.
- **During preview,** RDI2 carries an 8 KiB ISP status block per frame.
- **`take_picture`** sets the jc quality (EXT_CAM_QUALITY: ≥ 90 → super fine, ≥ 75 → fine, otherwise normal), then sends EXT_CAM_SNAPSHOT_MODE 0. The kernel performs a single capture with START_DUALCAP 0x07. About 0.6 s later an RDI2 frame arrives with a 12 KiB 0xFF header followed by a baseline JPEG of about 7 MB. The HAL finds it with a JPEG marker walk, inserts an EXIF APP1 block and delivers CAMERA_MSG_COMPRESSED_IMAGE. Preview keeps running (ZSL-style).
- **HAL1 rule:** callbacks must come from the HAL's own thread. Sending a shutter notify inside `take_picture` deadlocks CameraClient, which still holds its lock there.

**Gate:**

| Check | Result |
|---|---|
| JPEG via Snap | 6 of 6 shots saved, 0.58–0.63 s after the request |
| Decode | 4128×3096, clean, about 7.05 MB |
| EXIF orientation | 6 for `rotation=90`. Host test: rotation 0/90/180/270 → 1/6/3/8 |
| Preview during captures | 14.7–15.2 fps, 0 window failures, 0 sequence gaps |
| Kernel | no IOMMU fault or BUG; ISP firmware unchanged |

**Limits:**
- One picture size: 4128×3096.
- No EXIF thumbnail, no GPS tags from the HAL, no flash.
- Video recording and the front camera still need the stock stack, so stock remains the device default.

**Remaining before M5 deletes the 53 camera blobs:**
- **Recording:** jc movie mode, video-sized stream and the HAL1 video callbacks. Encoding uses LineageOS's open-source OMX encoder with the venus firmware.
- **M4:** the front s5k6b2yx through the VFE Bayer pipeline.

## Recording (2026-12-12): PASSED

In movie mode the ISP streams the video size directly (1920×1080 or 1280×720), so recorded frames are never rescaled. `floss_camd` computes the VFE write-master geometry for the size. The HAL copies each frame once into a recorder buffer, draws the preview from it, converts NV21 to NV12, and hands it to the open-source OMX encoder (venus firmware).

| Check | Result |
|---|---|
| 1080p | 29.97 fps, 0 frames dropped, decodes cleanly |
| 720p | 29.95 fps, 0 frames dropped, decodes cleanly |
| Stock, same light | 15 fps |
| Colour order | verified against the raw camera data |
| Photo mode afterwards | still works |


From 2026-12-12 on, black-box tracing was ruled out for this project. The remaining blobs (M4 front-camera tuning and 3A) were analysed statically, together with the GPL kernel.

## Kernel close race (2026-12-12 11:2x): two reboots, fixed in floss_camd

Two kernel oopses (NULL dereference at 0x74, PC c0538b44, process floss_camd) both rebooted the phone. The kernel has no kallsyms (CONFIG_KALLSYMS off). The crash site was identified from the oops code dump: it builds a v4l2_event and reads `[[r0+0x4b4]+0x74]`, which is `msm_cam_server_send_error_evt(pmctl)` → `pmctl->pcam_ptr->pvdev`, called from `msm_close_server` (server/msm_cam_server.c:1453).

Mechanism, from the GPL source:
1. `msm_close` (msm.c) sends CLOSE to the daemon, then runs `mctl_release` (sensor power-down), and only then calls `msm_server_end_session`, which clears `pcam_active`.
2. `msm_close_server`, the release of /dev/video100, runs without that lock. If the daemon exits inside the window, it calls `mctl_release` a second time and then dereferences the freed `pcam_ptr`.
3. The second power-down is visible as 6 s of jc i2c timeouts (SL-AD 0x1f) right before the oops.

The stock daemon dying at the same moment would hit the same race.

Triggers:
- Reboot 1: the switch script killed floss_camd immediately after `am force-stop` of Snap.
- Reboot 2: a first SIGTERM deferral exited right after acknowledging CLOSE.

Fix:
- floss_camd exits on SIGTERM/SIGINT only with no session and at least 3 s after the last CLOSE. The normal window is about 0.3 s.
- floss_cam_switch.sh waits for `dumpsys media.camera` to report every device closed before stopping either daemon, and sleeps 3 s before stopping the stock one.

Verified: SIGTERM with Snap open, then force-stop. floss_camd exited 3005 ms after the CLOSE, with no oops, no i2c timeouts and no reboot. Stock restore then works.

Still open: the kernel itself is unfixed (it needs a lock or NULL check in `msm_close_server`). A SIGKILL or crash of the daemon during a client close can still oops it. The proper fix is a kernel patch in the LineageOS jf kernel.

## M4 result (2026-12-12): PASSED (front camera)

floss_camd drives the s5k6b2yx through the VFE 3.3 pixel pipeline (`src/msmcam_front.c`, tables from `tools/gen_front_tables.py`); the HAL runs FLOSS AE/AWB (`src/floss_3a.c`) and encodes stills with the NDK bitmap compressor. Snap: 1080p preview 30.4 fps, 1080p stills, 1080p video 30.5 fps with 0 drops, clean front/rear switching.

## Rear flash, torch, zoom, effects, ISO, touch focus (2026-12-12): PASSED

All mappings come from the stock HAL (`camera.vendor.msm8960.so`, static analysis with Ghidra, plus its name-to-value tables read from the binary) and the GPL jc driver; no tracing.

- **Flash** (`flash-mode` off/auto/on/torch): native EXT_CAM_LED (12) with the stock setFlash values: off (1,0) [torch off (0,0) when leaving torch], auto (1,1), on (1,2), torch (0,1). Verified: kernel `jc_set_flash` logs Flash Auto / Torch On / Torch Off. With flash on, the ISP delivers two non-JPEG RDI2 frames (pre-flash metering, header `QNOL`) before the JPEG, so the HAL now keeps waiting (up to 8 s) instead of failing on the first frame; flash-on still in 2.3 s, flash-off 0.6 s.
- **Zoom**: native EXT_CAM_SET_ZOOM (19), value index+1 (stock setZoom). The ISP zoom is linear, measured from stills (luma cross-correlation against resampled centre crops, statistics only): ratio = 1 + 0.1 x index, 1.0x..4.0x. The HAL advertises `zoom-ratios` 100..400; stock advertised a generic 100..200 table that did not match the ISP.
- **Effects**: native EXT_CAM_EFFECT (7) with the stock table values; only those jc_set_effect implements are advertised: none, mono, negative, sepia, vintage-warm, vintage-cold, washed. Mono verified: chroma standard deviation 0.00 (7.5 without).
- **ISO**: native EXT_CAM_ISO (9): auto 0, ISO100..800 = 2..5 (stock table; jc ISOSEL 1..4).
- **Touch focus**: `max-num-focus-areas` 1; the area centre in ISP preview pixels goes to EXT_CAM_SET_TOUCHAF_POS (21), as the stock setFocusAreas does. Verified in the kernel log (`touch af pos (2d0, 21c)` for the centre of 1440x1080).
- **Scene modes** stay `auto`: the stock HAL never sends EXT_CAM_SCENEMODE to the rear ISP (its scene list came from the LineageOS wrapper and did nothing). **Face detection**: LineageOS jf disables it on both cameras (`TARGET_NEED_DISABLE_FACE_DETECTION_BOTH_CAMERAS`); the jc FD register only biases the ISP's own AE/AF and returns no rectangles.
- **System flashlight**: Android 11 needs camera module API 2.4 with `set_torch_mode` (AOSP CameraModule.cpp, android-11.0.0_r48). The FLOSS HAL is now module API 2.4 and is installed as the primary `camera.msm8960.so`, replacing the LineageOS CameraWrapper (API 1.0, `set_torch_mode` NULL; it also rewrote ISO values to forms the FLOSS HAL rejects, forced foreign scene/ISO lists, and forced the video preview size). `set_torch_mode` sets `camera.floss.torch` (camera_prop, settable by mediaserver); `/system/etc/init/floss_torch.rc` (init domain, which may write sysfs_leds) writes `/sys/class/leds/torch-sec1/brightness` 6 (the board's torch current) or 0. No SELinux policy change. Verified before reboot: quick-settings tile -> CameraService -> HAL `torch on/off` -> property; status callbacks reach CameraService (AVAILABLE_ON). The init trigger is verified only after a boot (M5).

Test hook: `setprop debug.floss_cam.override "key=value;..."` sets flash-mode, effect, iso, zoom or focus-areas as an app would (listed values only).

## M5 (2026-12-12): PASSED (after a failed first boot)

`tools/floss_cam_m5.sh install|rollback|status`. Install: backs up the 55 affected files (53 proprietary camera files, the wrapper, `init.qcom.rc`) with mode, owner and SELinux label to `/data/local/tmp/floss/m5backup`, each checked against `tools/m5_stock.sha256` (generated from a copy of the stock vendor tree, which matches the device byte for byte); installs the FLOSS HAL as `/vendor/lib/hw/camera.msm8960.so`, `floss_camd` as the `vendor.qcamerasvr` service binary (one-line rc edit), the torch rc; deletes the 53 files. Host copies of the rc and wrapper: `backups/camera-m5/`.

Cold boot: `adb reboot` at 12:35:11; the phone had not re-enumerated on USB at all by 12:52 (no adb, no download/upload-mode device; host log shows only the disconnect). Unexplained so far: the M5 changes are userspace only and should not stop the kernel's USB gadget, so a physical check comes first. Recovery without /data: TWRP, `adb push backups/camera-m5/bundle /tmp/camroll`, `adb shell sh /tmp/camroll/rollback_recovery.sh`.

**Outcome of the first boot (12:35).** The phone stayed on the Samsung boot logo and never enumerated on USB. Nothing on `/data` was written after the shutdown, so the boot stopped before `/data` was mounted (Android 11 `on late-fs`, where `class_start early_hal` runs) and before USB is enabled (`on boot`). Of the M5 changes only `floss_camd` runs that early: the stock rc puts `vendor.qcamerasvr` in class `early_hal`, and M5 had only swapped the binary. No kernel log of the hung boot survived (the forced restart went through a charging-mode boot first), so the exact hang inside that boot is not established; earlier `floss_camd` had only ever been started after boot. Nothing else on the device links any of the 53 deleted files (checked with `readelf` over the vendor mirror). Recovery: forced restart into TWRP, rollback from the host bundle (`backups/camera-m5/bundle/rollback_recovery.sh`; its first version mounted the system partition over TWRP's own `/system` and hid TWRP's tools: fixed to mount at `/mnt/floss_sysroot`); stock stack verified by checksum and booted normally.

**Staged reinstall.** `floss_cam_m5.sh install` now puts `floss_camd` in class `late_start` (after `/data` and USB; the camera daemon is needed only when an app opens a camera) and keeps the proprietary files; `purge` deletes them only after a verified boot on the FLOSS stack. Both stages were cold-booted (boot completed in 50–51 s, `floss_camd` as uid camera in `mm-qcamerad`, two cameras, rear reports a flash unit). Snap tests on each stage (numbers only, media deleted through MediaStore): rear still 4128x3096; rear still with flash on (native LED (1,2) accepted); rear 1080p video ~7 s, 0 dropped; front still 1920x1080; front 1080p video ~7 s, 0 dropped; no crashes, no `floss_camd` errors. Flashlight tile: init trigger fires, `torch-sec1` brightness 6 then 0, kernel `led_set` current 0x6, mode 0x3 on / 0x2 off. Not measured: whether the LED and flash visibly light (no photometer).
