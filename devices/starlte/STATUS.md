# Status: Galaxy S9 SM-G960F (`starlte`), 2026-12-13

Reference device: one SM-G960F running /e/OS 4.3 (Android 15, built on LineageOS 22), rooted with Magisk. The Android 15 device trees for this phone are maintained by /e/ (`e/devices/android_device_samsung_{starlte,exynos9810-common}`, branch `a15`); official LineageOS support ended at 20. The replacements install as a Magisk module, so they work on any LineageOS 22-based build for this phone without changing `/vendor`.

## Proprietary code on the application processor

The `a15` `proprietary-files.txt` lists 220 files. 99 of them are ELF code that runs on the application processor; the rest is firmware for other processors, configuration and data.

Some files are shipped twice, as 32-bit and 64-bit builds, though only one bitness has a process that can load them. Those unreachable copies are hidden by the module (listed with reasons in `module/hide.txt`); they count as removed, not as replaced.

| Area | Files | Replaced | Hidden (unreachable) | Left |
|---|---|---|---|---|
| Bluetooth (`libbt-vendor.so`) | 1 | 1: LineageOS `libbt` plus a patch for this phone (`bluetooth/`) | | 0 |
| Power HAL (`power.exynos9810.so`) | 2 | | 2: the free Pixel `libperfmgr` HAL is used instead | 0 |
| Camera HAL and its helpers | 22 | | 10: the 64-bit copies (the camera provider is 32-bit), and the 32-bit `libvkmanager_vendor` (only the 64-bit radio uses it) | 12 |
| Samsung IVA / OpenVX (camera image processing) | 8 | | 4: 64-bit copies | 4 |
| Fingerprint (`libbauthserver` and sensor libraries) | 12 | | 6: 32-bit copies (the fingerprint HAL is 64-bit) | 6 |
| Sensors (`sensors.sensorhub`, `.bio`, `.grip`, `libflicker`) | 7 | | 3: 32-bit copies | 4 |
| Radio: `cbd`, `rild`, `libsec-ril`, helpers | 15 | | 1: 32-bit copy | 14 |
| GPS: `gpsd`, `lhd`, GNSS HAL, `libwrappergps` | 9 | | 1: 32-bit copy | 8 |
| Keymaster, Gatekeeper | 7 | | 1: 32-bit Gatekeeper | 6 |
| TEE client (`mcDriverDaemon`, `libMcClient`) | 3 | | | 3 |
| Widevine DRM | 4 | | | 4 |
| GPU: Mali OpenGL ES / Vulkan | 4 | | | 4 |
| Audio: sound trigger, Dolby effect | 5 | | | 5 |
| **Total** | **99** | **1** | **28** | **70** |

Gralloc, the hardware composer, the audio HAL and the video codecs are already built from Samsung's open-source Exynos code in this tree.

## Verified

| Component | What was checked on the phone |
|---|---|
| Bluetooth | Loads the same firmware patch as stock (`bcm4361B2_semco.hcd`, chosen from the module maker code 0x33 the controller reports); the controller then reports the same HCI revision (0xe8), LMP subversion (0x4309) and buffer sizes as with the stock library; 3 Mbaud UART; 1.5 s low-power timeout; factory Bluetooth address kept; discovery finds nearby devices; survives a reboot as a Magisk module. |
| Hidden files (28) | After a reboot with all 28 hidden: the same HAL processes run as before, 41 sensors, 3 cameras and the fingerprint sensor are listed, the radio is in service, and GPS daemons run. |

Not yet verified for Bluetooth: audio to a headset, call audio over SCO (narrowband and wideband), and a module from the other maker (Murata, code 0x22).
