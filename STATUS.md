# Status (2026-12-13)

Reference device: one GT-I9505 (`jfltexx`), LineageOS 18.1, kernel 3.4.113, baseband I9505XXSPQ. "Verified" means it was exercised on that phone with the binaries this repository builds. "Unverified" means it is not known to work, not that it is known to fail.

## Hardware

| Hardware | FLOSS component | Verified | Unverified / known limits |
|---|---|---|---|
| Modem boot, EFS sync | `modem/` qcks, ks, efsks | cold boots; forced modem restart plus 600 s soak; EFS writes read back and accepted at the next boot | — |
| Cellular radio | `radio/` fqmuxd, libril-floss | SIM read, signal, network scan, registration state, SMSC, airplane mode | **calls, SMS, USSD, mobile data**: the reference SIM is rejected by its network (registration denied), so none of these could be tried. This is the largest gap. |
| GPS | `radio/` gps.msm8960.so (QMI LOC) | fixes and XTRA assistance through the Android framework | — |
| In-call audio | `audio/csd/` libcsd-client | call-mode device routing and voice start on the modem (it joins SLIMbus), earpiece↔speaker switch, recovery from a stalled modem link without crashing audioserver, cold boot | voice actually heard in a network call (SIM); TTY, wideband, BT/headset voice, modem-restart recovery. In-call recording and music are refused by the modem (QMI error 46); jf has no route for them, so stock most likely fails the same way. |
| Audio calibration | `audio/acdb/` libacdbloader | speaker path: COPP topology 0x10001f03 and 13 of 15 parameters read back byte-identical from the DSP, two cold boots | headset, BT and microphone paths not read back; no acoustic comparison against stock |
| Speaker, mic | LineageOS audio HAL (already FLOSS) | acoustic loopback | — |
| Bluetooth aptX / aptX HD | `audio/aptx/` (libopenaptx) | encoder output byte-identical to the stock encoder; both codecs initialise | a real headset stream |
| GPU (Adreno 320) | Mesa freedreno + `gpu/mesa` KGSL backend | the whole UI, video playback, camera preview and WebGL in WebView, after a cold boot | performance tuning; tiled video is detiled on the CPU (about 5 ms per 1080p frame) |
| Video colour conversion | `gpu/` libC2D2 | OMX encoder and decoder colour conversion | copybit stays disabled by design; the GPU composes |
| Rear camera (M10MO ISP) | `camera/` floss_camd, camera HAL | preview, 13 MP stills (encoded by the ISP), 1080p30 recording, flash, torch, zoom 1–4×, effects, ISO, touch focus, cold boot | — |
| Front camera (s5k6b2yx) | `camera/` VFE pipeline and 3A | 1080p preview at 30 fps, stills, auto exposure and white balance | image quality has not been compared with stock |
| Sensors | `sensors/` | 23 sensors registered, including accelerometer, magnetometer, gyroscope, barometer, proximity and light | — |
| Thermal | `system/` thermal-engine | config parsed, mitigation runs | — |
| Wi-Fi MAC | `system/` macloader | Wi-Fi connects | — |
| IPC router security | `system/` irsc_util | runs at boot | — |
| USB file transfer | `usb/` | MTP as the USB default | — |
| Wi-Fi, Bluetooth, NFC | none needed: kernel drivers and LineageOS | work | — |

## What still runs that is not free

Firmware on other processors, loaded by the GPL kernel from the phone's own partitions:
- the MDM9215 modem;
- the Q6 audio DSP;
- the GPU microcode (`a300_pm4/pfp.fw`);
- the video codec firmware;
- the Broadcom Wi-Fi, Bluetooth and NFC firmware;
- the M10MO camera ISP firmware;
- the TrustZone apps;
- the signed boot chain.

Without them that hardware does not work, and no free replacement exists. This project does not distribute any of it.

Calibration data (audio, front camera) comes from your phone's stock libraries via `extract/extract.sh`. It is data, not code, and is not distributed. See [PROVENANCE.md](PROVENANCE.md).

## Not done yet

- Install is per-component scripts on an existing LineageOS 18.1 install, not a flashable image. No device tree or `lineage_jfltexx` product integration yet.
- The full install sequence has been run on one phone only, incrementally. It has not yet been replayed from a clean LineageOS install.
- Only the GT-I9505 is supported. Other `jf` variants (I9505G, jfltevzw, …) share most hardware but are untested, and the extraction scripts check for the I9505 libraries.
