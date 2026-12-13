# jflte-floss: no proprietary code on the application processor of the Galaxy S4 (GT-I9505)

> Working name. The project is not affiliated with LineageOS, Samsung or Qualcomm; it builds on LineageOS 18.1 and is named only to describe the hardware it supports.

This project replaces every proprietary userspace program and library that LineageOS 18.1 runs on the Samsung Galaxy S4 GT-I9505 (`jfltexx`; Qualcomm APQ8064 with an MDM9215 modem) with free software written from public sources. After it is installed, the Android side of the phone (the application processor) runs only free software, and the hardware still works: calls and data are still to be confirmed with a working SIM, but the radio, GPS, camera, GPU, audio and sensors all run.

Why: a phone you own should run software you can read, change and keep running after the vendor stops caring. Vendor binaries tie a device to one Android version, hide what the hardware can do, and end its life when they stop being updated.

## What "no proprietary code" means here

- **Replaced.** 84 proprietary ELF files that LineageOS ships for this phone, from `proprietary-files.txt`, are deleted or replaced. These cover the camera, radio and GPS, the GPU, audio, sensors, thermal and modem-boot helpers. The replacements are in this repository. Mesa replaces the GPU driver.
- **Not replaced: firmware.** Code that runs on other processors stays: the modem, the audio DSP, GPU microcode, Wi-Fi and Bluetooth, NFC, the camera ISP and the signed boot chain. It is loaded from the phone's own partitions by the GPL kernel. No free replacement exists for this hardware, and without it the hardware does not work. This project does not distribute any of it. See [STATUS.md](STATUS.md).
- **Not replaced: tuning data.** Audio calibration and front-camera tuning are Samsung/Qualcomm data. `extract/extract.sh` reads them from your own phone at build time, and they are never committed here. See [PROVENANCE.md](PROVENANCE.md).

## Status

Alpha. Every component runs on the reference phone, and the binaries this repository builds are identical to the ones verified there. Install is still a sequence of per-component scripts on top of an existing LineageOS 18.1 install. It is not a ROM image yet, and the full sequence has not been replayed on a fresh phone. Read [STATUS.md](STATUS.md) for what is verified and what is not, before you try it.

## Layout

| Directory | What it replaces | Language / licence |
|---|---|---|
| `radio/` | `qmuxd`, the QMI RIL, the QMI LOC GPS HAL (QMUX daemon `fqmuxd`, `libril-floss`, `gps.msm8960.so`) | C, GPL-2.0 |
| `modem/` | MDM9215 boot and EFS sync (`qcks`, `ks`, `efsks`) | C, Apache-2.0 |
| `camera/` | `mm-qcamera-daemon`, camera HAL, 3A, front-sensor pipeline (`floss_camd`, `camera.msm8960.so`) | C, GPL-2.0 |
| `gpu/` | Adreno blobs: Mesa freedreno with a KGSL backend (`mesa/`), FLOSS `libC2D2` | C, MIT / LGPL-2.1 |
| `audio/acdb/` | `libacdbloader` + `libaudcal` (ACDB calibration loader) | C, Apache-2.0; extractor GPL-2.0 |
| `audio/csd/` | `libcsd-client` (in-call audio on the modem, QMI CSD) | C, GPL-2.0 |
| `audio/aptx/` | aptX / aptX HD encoders (libopenaptx) | C, GPL-3.0 |
| `sensors/` | `sensors.vendor.msm8960.so`, `libsam` | C, Apache-2.0 |
| `system/` | `thermal-engine`, `macloader`, `irsc_util` | C, Apache-2.0 |
| `usb/` | helper to make file transfer (MTP) the USB default | Java, Apache-2.0 |
| `extract/` | generates the per-device calibration data from your phone | shell, GPL-2.0 |

Each directory has its own notes (`*.md`) describing the protocol or format and how it was verified.

## Build

Requirements:
- Linux x86-64
- Android NDK 28.2.13676358 (`NDK=` to override)
- `clang` 18 (for the freestanding `system/`, `modem/`, `sensors/` and `camera/stubs/` builds)
- Python 3 with numpy
- git
- Android SDK build-tools and a platform `android.jar` (for three small shell-run Java helpers)
- For Mesa only: meson ≥ 1.4, ninja, bison, flex, and Python mako and pyyaml.

```bash
extract/extract.sh     # calibration data from your phone over adb (see PROVENANCE.md)
./build.sh mesa        # fetches pinned public sources (deps/fetch.sh), builds everything incl. Mesa 26.3.2
```

Every binary this builds was compared with the one verified on the reference phone (loaded sections and program headers; symbol tables and build-id are ignored because they carry build paths): all 23 are identical.

Install: [INSTALL.md](INSTALL.md).

## How it was made

Everything here was written from public sources: the GPL kernel, AOSP and LineageOS sources, libqmi's protocol data, and CAF's BSD headers. Where those don't describe an interface, it comes from static analysis of the stock binaries, done for interoperability. No proprietary code or data is copied into this repository. [PROVENANCE.md](PROVENANCE.md) gives the method per component.

Most of the code was written by AI coding agents (Claude, among others) directed and reviewed by the project owner, and checked on the phone. Treat it like any other alpha code: read it before you trust it.
