# Provenance

The goal is code anyone may use, change and redistribute. This file says where each interface and constant came from, so that anyone can check that claim.

## Sources used

- **GPL kernel.** `LineageOS/android_kernel_samsung_jf` (lineage-18.1, commit pinned in `deps/fetch.sh`). It gives the ioctls, structs and firmware protocols of `/dev/msm_camera`, `/dev/kgsl`, `/dev/msm_acdb`, `/dev/msm_rtac`, the HSIC/MDM bridge and SMD.
- **AOSP and LineageOS sources** (Apache-2.0). These give the HAL interfaces: camera HAL1, sensors, GPS, RIL, audio `platform.c` (`libacdbloader` / `libcsd-client` call sites), and gralloc.
- **libqmi** (LGPL). QMI service and message definitions for DMS, NAS, WMS, WDS, VOICE, UIM and LOC.
- **CAF headers** (BSD). `c2d2.h`, and the msm8960 gralloc and display headers.
- **Mesa** (MIT). freedreno; the KGSL backend in `gpu/mesa/overlay-src` is new code against the kernel's KGSL UAPI.
- **libopenaptx** (GPL-3.0). It is vendored unchanged in `audio/aptx/src`.
- **VLC** (LGPL-2.1+). Its `modules/codec/omxil/qcom.c` is the reference for the Qualcomm 64×32 tiled NV12 layout.

## Static analysis of stock binaries

Some interfaces exist only inside a vendor binary. Examples: the QMI CSD request order, the ACDB loader's ioctl sequence, the camera HAL's parameter-to-ISP mappings, the sensors HAL's private struct layout, and the MDM EFS sync handshake. For these, the stock libraries were analysed statically with Ghidra, to learn the interface for interoperability. No decompiled code is included here. The code was written new from the resulting description, and each component's `*.md` states the facts it relies on (message ids, struct offsets, sequences).

**One exception: tracing.** For the rear camera's first milestone (M1), the ioctl calls the stock camera daemon made into the GPL kernel driver were recorded with an LD_PRELOAD logger. `camera/M1_RDI_RECIPE.md` holds the resulting values. The logger is not included, and later work used static analysis only.

## Constants derived from stock behaviour

- **3A exposure policy.** In `camera/src/floss_3a.c`, the front-camera exposure table knots (`build_table`) and the convergence speed (243/256) reproduce the stock 3A policy as read statically. They are numbers in our code, not a copied table.
- **Stock file hashes.** `camera/tools/m5_stock.sha256` and the hash lists in `gpu/tools/floss_gpu.sh` are SHA-256 sums of the stock files. The install scripts use them to check what they back up and delete. They contain no data from those files.

## Calibration data: extracted, never distributed

Two stock libraries hold tuning data the hardware needs. `extract/extract.sh` reads them from your own phone, as data only: no code from them is run.

| Stock library | Generated file | Used by |
|---|---|---|
| `libaudcal.so` | `out/data/floss_acdb.bin` | `audio/acdb` (loaded into the audio DSP) |
| `libchromatix_s5k6b2yx_preview.so` | `camera/include/s5k6b2yx_{tables,cal}.h` | `camera` (front-camera pipeline and 3A) |

The generated files are Samsung/Qualcomm data. `.gitignore` excludes them; do not commit or redistribute them. The extractors (`audio/acdb/tools/acdb_extract.py`, `camera/tools/gen_cal.py`) refuse library versions whose layout they do not know.

## AI assistance

Most code and documentation here was written by AI coding agents under the project owner's direction and review, and was verified on the phone. Commit trailers say which agent took part.
