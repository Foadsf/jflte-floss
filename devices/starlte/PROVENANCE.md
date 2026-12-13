# Provenance (starlte)

## Sources used

- **LineageOS `android_hardware_broadcom_libbt`** (Apache-2.0), commit pinned in `deps/fetch.sh`. The Bluetooth vendor library is this code unchanged, plus `bluetooth/libbt-starlte.diff`.
- **LineageOS Bluetooth, libcutils, libutils and liblog headers** (Apache-2.0), pinned in `deps/fetch.sh`.
- **Trustonic Kinibi 410 TEE client library and daemon** (BSD-3-Clause, Trustonic), as carried by LineageOS `android_hardware_samsung_slsi-linaro_exynos` (`tee/kinibi410`), commit pinned in `deps/fetch.sh`, plus `tee/kinibi410-api63.diff`.
- **The running kernel's Trustonic driver** (GPL-2.0, /e/ `android_kernel_samsung_exynos9810` commit `5c52154e5c21`, `drivers/gud/gud-exynos9810`): the ioctl structures of driver API 6.3. The diff changes the 7.0 structures to match: a `client_fd` field in six ioctl structures, no UUID in `mc_admin_load_info`, and no key-SO loading ioctl.
- **/e/ device trees** for this phone (`a15` branch): the list of proprietary files, and which HALs are already built from source.

## Facts learned from the stock binaries

Static analysis only (Ghidra), for interoperability. No decompiled code is included.

**`libbt-vendor.so`**
- The controller reports the ROM name `BCM4347B2`; its patch files are named after the part, `BCM4361B2`.
- The module maker is read with the Broadcom vendor command 0xFC0A: subcommand 0x04 (read memory), 32-bit address 0x0065112B. The first return byte selects the patch file: 0x22 is Murata (`bcm4361B2_murata.hcd`), 0x33 is Semco (`bcm4361B2_semco.hcd`).
- Settings: UART 3 Mbaud after a 115200 baud download; 100 ms firmware settlement delay; sleep mode 1 with host and controller idle thresholds of 24; low-power idle timeout 1.5 s; SCO over I2S/PCM as clock slave (8 kHz with a 256 kHz clock for narrowband, 16 kHz with 512 kHz for wideband).

The result was compared on the phone with the stock library: the same firmware file is chosen, and the controller then reports the same version and buffer sizes.

## AI assistance

Most of this was written by AI coding agents under the project owner's direction and review, and checked on the phone.
