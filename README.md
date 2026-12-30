# Fully FLOSS LineageOS for Samsung Galaxy devices

> Not affiliated with LineageOS, Samsung, Qualcomm or any other vendor. This project builds on LineageOS and names devices only to say which hardware it supports.

LineageOS frees a phone from its vendor's Android build, but it still ships the vendor's proprietary libraries and daemons for the camera, radio, GPU, audio and sensors. This project replaces those with free software, one Samsung Galaxy device at a time, so that the Android side of the phone runs only code you can read, change and keep building.

Why: a phone you own should do everything its hardware can, for as long as the hardware lasts. Vendor binaries tie a device to one Android version, hide or lock away what the hardware can do, and end its life when the vendor stops updating them.

## The rules

- **Nothing is switched off.** Every piece of hardware must keep working. A device is done only when all of its proprietary userspace code is replaced and the hardware still works.
- **No proprietary code on the application processor.** Every proprietary ELF file that LineageOS ships for a device (its `proprietary-files.txt`) is replaced by free code or made unnecessary, for example Mesa instead of the vendor GPU driver.
- **Firmware stays.** Code that runs on other processors (modem, DSPs, GPU microcode, Wi-Fi/Bluetooth, camera ISP, signed boot chain) is loaded by the GPL kernel from the phone's own partitions. Free replacements don't exist, and the hardware does not work without it. This project never distributes it.
- **Tuning data is extracted, never distributed.** Calibration data (audio, camera) is read from your own phone at build time.
- **Clean sources.** Code is written from public sources: GPL kernels, AOSP and LineageOS, Mesa, libqmi and similar. Where an interface exists only inside a vendor binary, it is learned by static analysis for interoperability, and no vendor code is copied. Each device's `PROVENANCE.md` gives the details.
- **Reproducible.** Each device's build is checked byte for byte against the binaries verified on the phone.

## Devices

| Device | Codename | SoC | LineageOS | Status |
|---|---|---|---|---|
| Galaxy S4 GT-I9505 | [`jflte`](devices/jflte/README.md) | Qualcomm APQ8064 + MDM9215 | 18.1 | **Alpha.** All 84 proprietary files replaced; everything runs. Calls, SMS and data are not yet verified (see [STATUS](devices/jflte/STATUS.md)). |
| Galaxy S9 SM-G960F, SM-G960F/DS, SM-G960N | [`starlte`](devices/starlte/README.md) | Samsung Exynos 9810 | 24 (Android 17); 22 with fewer replacements | **In progress.** 26 closed files left in `/vendor`; calls and fingerprint not yet checked (see [STATUS](devices/starlte/STATUS.md)). |

Snapdragon US models (SM-G960U and similar) have locked bootloaders and can't run LineageOS.

## Layout

- `devices/<codename>/`: everything for one device: sources, build, install, status and provenance.
- `LICENSES/`, `NOTICE`: licence texts and the per-directory licence map. Each source file carries an SPDX tag.

## AI assistance

Most of the code was written by AI coding agents (Claude, among others) directed and reviewed by the project owner, and checked on the phone. Treat it like any other alpha code: read it before you trust it.
