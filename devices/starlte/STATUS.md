# Status: Galaxy S9 SM-G960F (`starlte`), 2026-12-13

Reference device: one SM-G960F running /e/OS 4.3 (Android 15, built on LineageOS 22), rooted with Magisk. The Android 15 device trees for this phone are maintained by /e/ (`e/devices/android_device_samsung_{starlte,exynos9810-common}`, branch `a15`); official LineageOS support ended at 20. The replacements install as a Magisk module, so they work on any LineageOS 22-based build for this phone without changing `/vendor`.

## Proprietary code on the application processor

The `a15` `proprietary-files.txt` lists 220 files. 99 of them are ELF code that runs on the application processor; the rest is firmware for other processors, configuration and data.

| Area | Files | State |
|---|---|---|
| Bluetooth (`libbt-vendor.so`) | 1 | **Replaced.** LineageOS `libbt` plus a patch for this phone (see `bluetooth/`). |
| Power HAL (`power.exynos9810.so`) | 2 | **Removed.** Nothing loads it; power is handled by the free Pixel `libperfmgr` HAL. |
| Camera HAL and its helpers | 22 | to do |
| Samsung IVA / OpenVX (camera image processing) | 8 | to do |
| Radio: `cbd`, `rild`, `libsec-ril`, helpers | 15 | to do |
| GPS: `gpsd`, `lhd`, GNSS HAL, `libwrappergps` | 9 | to do |
| Fingerprint (`libbauthserver` and sensor libraries) | 12 | to do |
| Sensors (`sensors.sensorhub`, `.bio`, `.grip`, `libflicker`) | 7 | to do |
| TEE client (`mcDriverDaemon`, `libMcClient`) | 3 | to do |
| Keymaster, Gatekeeper | 7 | to do |
| Widevine DRM | 4 | to do |
| GPU: Mali OpenGL ES / Vulkan | 4 | to do |
| Audio: sound trigger, Dolby effect | 5 | to do |

Gralloc, the hardware composer, the audio HAL and the video codecs are already built from Samsung's open-source Exynos code in this tree.

## Verified

| Component | What was checked on the phone |
|---|---|
| Bluetooth | Loads the same firmware patch as stock (`bcm4361B2_semco.hcd`, chosen from the module maker code 0x33 the controller reports); the controller then reports the same HCI revision (0xe8), LMP subversion (0x4309) and buffer sizes as with the stock library; 3 Mbaud UART; 1.5 s low-power timeout; factory Bluetooth address kept; discovery finds nearby devices; survives a reboot as a Magisk module. |
| Power HAL removal | Phone boots and runs with the file hidden. |

Not yet verified for Bluetooth: audio to a headset, call audio over SCO (narrowband and wideband), and a module from the other maker (Murata, code 0x22).
