# Provenance (starlte)

## Sources used

- **LineageOS `android_hardware_broadcom_libbt`** (Apache-2.0), commit pinned in `deps/fetch.sh`. The Bluetooth vendor library is this code unchanged, plus `bluetooth/libbt-starlte.diff`.
- **LineageOS Bluetooth, libcutils, libutils and liblog headers** (Apache-2.0), pinned in `deps/fetch.sh`.
- **Trustonic Kinibi 410 TEE client library and daemon** (BSD-3-Clause, Trustonic), as carried by LineageOS `android_hardware_samsung_slsi-linaro_exynos` (`tee/kinibi410`), commit pinned in `deps/fetch.sh`, plus `tee/kinibi410-api63.diff`.
- **The running kernel's Trustonic driver** (GPL-2.0, /e/ `android_kernel_samsung_exynos9810` commit `5c52154e5c21`, `drivers/gud/gud-exynos9810`): the ioctl structures of driver API 6.3. The diff changes the 7.0 structures to match: a `client_fd` field in six ioctl structures, no UUID in `mc_admin_load_info`, and no key-SO loading ioctl.
- **/e/ device trees** for this phone (`a15` branch): the list of proprietary files, and which HALs are already built from source.

- **LineageOS `android_hardware_libhardware`** (Apache-2.0): the gatekeeper HAL headers, pinned in `deps/fetch.sh`.
- **JsonCpp 1.0.0** (public domain or MIT), unchanged, pinned in `deps/fetch.sh`. Samsung's radio code expects it inside `libsemnativecarrierfeature.so`.
- **AOSP `rild.c`** (Apache-2.0): the structure of `helpers/radio_daemon.c`.
- **LineageOS device tree for exynos9810** (Apache-2.0): the looper functions of `libshim_sensorndkbridge`.

- **Samsung's camera library for the 9xxx processors** (Apache-2.0, `exynos/libcamera3` with the `exynos9820` settings), commit pinned in `camera/fetch.sh`, plus `camera/s9.patch`. The copy used is a public mirror; each file carries Samsung's licence header.
- **The running kernel's camera driver** (GPL-2.0, ExyHyperBrick `android_kernel_samsung_exynos9810` commit `d9fdb08e2ec6`): the layout of the memory shared with the library. The patch changes Samsung's Apache-licensed header to the same offsets; `camera/check_layout.sh` compares the two. The kernel's V4L2 interface headers are fetched for the build and not stored here.
- **LineageOS, AOSP and ExyHyperBrick headers and helper sources** (Apache-2.0), pinned in `camera/fetch.sh`.

## Facts learned from the stock binaries

Static analysis only (Ghidra), for interoperability. No decompiled code is included.

**`libbt-vendor.so`**
- The controller reports the ROM name `BCM4347B2`; its patch files are named after the part, `BCM4361B2`.
- The module maker is read with the Broadcom vendor command 0xFC0A: subcommand 0x04 (read memory), 32-bit address 0x0065112B. The first return byte selects the patch file: 0x22 is Murata (`bcm4361B2_murata.hcd`), 0x33 is Semco (`bcm4361B2_semco.hcd`).
- Settings: UART 3 Mbaud after a 115200 baud download; 100 ms firmware settlement delay; sleep mode 1 with host and controller idle thresholds of 24; low-power idle timeout 1.5 s; SCO over I2S/PCM as clock slave (8 kHz with a 256 kHz clock for narrowband, 16 kHz with 512 kHz for wideband).

**`gatekeeper.exynos9810.so`** (read with [binspec](https://github.com/Foadsf/binspec) 0.9.1)
- The trusted application is `08130000000000000000000000000000.tlbin`, opened with `mcOpenTrustlet` and SPID 0xfffffffd, with an 80-byte control block.
- Control block: command at 0 (1 enrol, 2 verify), result at 4, user ID at 16, boot-time clock in ms at 48. Enrol: old handle 20, old password 28, new password 36, new handle 56, wait 64, record 68. Verify: challenge 24, handle 32, password 40, token 56, wait 64, re-enrol flag 68, record 72. Buffers are given as a secure-world address and, except the record, a length.
- One shared buffer in 1 KiB slots: old handle, record, old password, new password, new handle for enrol; handle, record, password, token for verify.
- Password handles are 58 bytes, tokens 69, passwords at most 100.
- The failure record is 108 bytes, stored in `/efs/TEE/gk_context_<uid>` and `gk_context_sub_<uid>` (hexadecimal user ID); verify passes both copies one after the other, and writes the first returned record to both.

**`sensors.sensorhub.so`, `sensors.bio.so`, `sensors.grip.so`**, and the MAX86915 driver in the kernel image
- Everything learned is written down in `sensors/SPEC.md`, each fact with its source. The code was written from that text and the kernel source (GPL-2.0, /e/ `android_kernel_samsung_exynos9810`).

**`libexynoscamera3.so`**
- Function names and log texts only: it is built from the same source, and with the hardware variant of raw reverse processing. The values it reports for the cameras (lens openings, black level) and its behaviour were read through Android's camera interface.

**The files `helpers/` replaces**
- Radio client: abstract sockets `VND_Multiclient` and `VND_Multiclient2`; every record has a 32-bit big-endian length. Request: 59, token bit, length, data. Answer: 0, token, error, length, data. Notification: 1, number, length, data.
- `rild` sets `ril.phone.connected.<slot>` and `ril.halservice.registered.<slot>` to false, takes the library from `vendor.sec.rild.libpath` (`libpath2` for `-c 2`) and passes `-c <client>` on to it.
- Camera sensor listener: one bit per sensor (1 accelerometer, 2 gyroscope, 4 light, 8 rotation, 0x10 flicker, 0x20 infrared light, 0x40 proximity flicker); the layout of the result is in `helpers/camera_sensors.cpp`.
- Camera markers: name, 16-bit big-endian length, data.
- Feature flags: `libfloatingfeature` reads `/vendor/etc/floating_feature.xml`; the other two return their defaults on this phone.

**The files `sound/`, `radio/`, `gnss/`, `gnss-hal/`, `fingerprint/` and `keymaster/` replace** (read with [binspec](https://github.com/Foadsf/binspec) 0.10.0 and Ghidra)
- Message layouts, numbers and limits are written down in each folder's `NOTES.md` or at the top of its source, and the code was written from that. No decompiled code is in this repository.
- `radio/`: interface names, method order and argument types come from the stock files' symbol names; the code is generated by AOSP's hidl-gen (`android-11.0.0_r48`). `hashes.txt` holds the interface hashes the other side expects.
- `gnss-hal/` starts from AOSP's default implementation (`hardware/interfaces/gnss/1.0/default`, `android-11.0.0_r48`); the struct layouts beyond AOSP's `gps.h` are in `hal/LegacyGps.h`.
- `keymaster/`: the headers and the meaning of tags and error codes are AOSP's (`keymaster_defs.h`). The keys of the phone were not read; the tests use throwaway keys.

The Bluetooth result was compared on the phone with the stock library: the same firmware file is chosen, and the controller then reports the same version and buffer sizes.

## AI assistance

Most of this was written by AI coding agents under the project owner's direction and review, and checked on the phone.
