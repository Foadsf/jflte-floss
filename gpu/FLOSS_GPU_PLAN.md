# FLOSS GPU for GT-I9505 (Adreno 320, kernel 3.4 KGSL)

Status 2026-12-12: **done.** Mesa freedreno drives the Adreno 320 through the downstream KGSL kernel driver. The 9 proprietary GPU libraries are deleted, and `libC2D2.so` is replaced by a FLOSS CPU implementation. The system was verified after a cold boot with the blobs gone. The GPU microcode (`a300_pm4.fw`, `a300_pfp.fw`) stays: it is firmware loaded by the GPL kernel into the GPU.

## What runs

| Piece | Source | Installed (sha256 prefix) |
|---|---|---|
| `libEGL_mesa.so`, `libGLESv1_CM_mesa.so`, `libGLESv2_mesa.so` in `/vendor/lib/egl` | Mesa 26.3.2 + `patches/` | EGL `9a4efe8a`, GLESv2 `2bd23c20`, GLESv1 `25c6d158` |
| `/vendor/lib/libgallium_dri.so` | freedreno a3xx + KGSL backend `src/freedreno/drm/kgsl` | `ba66502b` |
| `/vendor/lib/libC2D2.so` | `c2d/c2d_floss.c` (LGPL-2.1+, from CAF's BSD `c2d2.h` API) | `c98518f4` |
| `/vendor/build.prop` | `ro.hardware.egl=mesa`, `debug.composition.type=gpu` (two added lines) | |

Mesa changes are in `patches/mesa-kgsl-android-20261212.diff` and `patches/mesa-kgsl-backend-20261212.tar.gz` (the untracked `kgsl/` directory). Build: `cd build-gpu && . ./env.sh && ninja -C out`. Mesa tree policy (`build-gpu/mesa/CLAUDE.md`): no GitLab contributions, no generated prose inside Mesa, and these notes are kept outside the tree.

## Design

- **KGSL backend** (`freedreno/drm/kgsl`). It is built from the GPL kernel's `msm_kgsl.h` and `kgsl.c`:
  - Submission uses `IOCTL_KGSL_SUBMIT_COMMANDS` and fences use `TIMESTAMP_EVENT`.
  - Buffers are GPUMEM id allocations and ION imports (`MAP_USER_MEM`, type ION).
  - Busy buffers are freed with `FREEMEMONTIMESTAMP_CTXTID` (retired) instead of a CPU wait. That removed the composition stalls: jank fell to 37.4%, against 24.5% on stock.
  - Robustness: `FD_CTX_FAULTS`/`FD_GLOBAL_FAULTS` come from `KGSL_PROP_GPU_RESET_STAT`. The kernel clears the status once it is read, so the pipe accumulates the counts. The device reports `FD_VERSION_ROBUSTNESS`, which gives `EXT_robustness`/lose-context-on-reset. Chromium needs that: entry 76 of its blocklist disables WebGL on Android without it.
- **Android EGL loader.** `ro.hardware.egl=mesa` selects `libEGL_mesa`. Composition must be `gpu`: the stock HWC copybit path needs C2D capabilities that the FLOSS C2D does not export, so copybit declines to load.
- **Qualcomm tiled video (`HAL_PIXEL_FORMAT_NV12_QCOM_TILED` 0x7FA30C03).**
  - The a3xx cannot sample the 64×32 tiling.
  - `platform_android.c` keeps a linear NV12 ION shadow per EGLImage. It detiles on each lookup when the buffer changed; the layout follows VLC `qcom.c` (LGPL). The cost is about 5 ms per 1080p frame on the CPU.
  - A GPU detile shader is a possible later optimisation.
  - The MDP refuses IOMMU-heap buffers, so decoder output is GPU-composed.
- **Camera and other YUV gralloc buffers.**
  - `u_gralloc_internal.c` maps the Qualcomm NV12/NV21 HAL formats to DRM fourccs.
  - `u_gralloc_qcom.c` uses perform op 4 (`GET_YUV_PLANE_INFO` in this msm8960 gralloc) when op 7 fails, and rebases plane pointers to offsets.
  - `freedreno_resource.c` lowers the a3xx pitch alignment for sampler-only imports. The NV21 chroma plane at 1440 px wide is not 32-pixel aligned, and the a3xx texture descriptor has a `PITCHALIGN` field for this.
- **Gralloc without `libadreno_utils`.** libmemalloc `dlopen`s it only for RGB stride padding and falls back to `ALIGN(width, 32)`. That fallback is what freedreno's a3xx pitch rule needs.
- **FLOSS C2D.** The OMX video encoder (screenrecord) and decoder colour conversion use it: RGBA→NV12, macrotiled NV12→linear, YUV copies, BT.601 limited range. It runs on the CPU, with ION cache maintenance through the map table.

## Verified on the phone (cold boot, blobs deleted)

- No process maps a proprietary GPU file. 36 processes map `libgallium_dri.so`. SurfaceFlinger, the composer and the allocator are up, the SIM is LOADED, the radio and camera daemons are up, and there are no crashes or KGSL faults.
- `src/yuvtest.c`: NV21 AHardwareBuffer (640×480, 1440×1080) and tiled NV12 (854×480, 1280×720) sampled through `samplerExternalOES` are within 1 LSB of a BT.601 reference.
- **Camera composition.** Snap's preview (NV21 1440×1080, usage 0x930) imports without errors. In a front-camera screenshot the band matches the HAL 3A scene luma (dark room: luma 1.0, screenshot mean 1.2, 2194 colours). Statistics only; no image kept.
- **Video.**
  - The 1080p clip composites through Mesa (35.7 dB against ffmpeg).
  - The hardware decoder frame through the FLOSS C2D is bit-identical to ffmpeg's decode.
  - screenrecord encodes through the FLOSS C2D. It falls back to 720×1280 because the encoder rejects portrait 1080p; I did not check whether stock does the same.
- **WebView (Jelly, Chromium 121).** Page rendering and 2D canvas work, and WebGL works (renderer FD320). Video in a `<video>` element plays at 32.8 dB against the reference; Chromium counted 32 of 327 frames dropped.
- **UI.** Rotation, recents, and screen off/on each give correct screenshots.
- **Soak.** 12 rounds of 1080p playback leave ION, KGSL memory and SurfaceFlinger fences and dma-bufs flat, and SurfaceFlinger RSS within ±0.8 MB. No GPU-related SELinux denials.

## Install, purge, rollback

`tools/floss_gpu.sh` (on the phone as `/data/local/tmp/mesa/floss_gpu.sh`, run as root) has these stages: `install`, `try`, `commit`, `c2d`, `purge`, `update`, `rollback`, `status`. Backups are in `/data/local/tmp/floss/gpubackup` with mode, owner and label. The host copy is `backups/gpu-purge/`: the 10 stock files plus the stock vendor `build.prop`. `rollback` restores them all and removes Mesa; reboot afterwards.

## Test tools (`src/`, GPL-2.0)

`yuvtest.c` (YUV EGLImage import check), `vdectest.c` (NDK decode to ByteBuffer NV12), `ionbw.c` (ION bandwidth), `tinyhttpd.c` (loopback page/media server for WebView tests; Jelly refuses `file://`).
