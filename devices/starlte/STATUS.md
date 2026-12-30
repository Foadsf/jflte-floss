# Status: Galaxy S9 SM-G960F (`starlte`), 2026-12-30

Reference device: one SM-G960F running /e/OS 4.3 (Android 15, built on LineageOS 22), rooted with Magisk. The Android 15 device trees for this phone are maintained by /e/ (`e/devices/android_device_samsung_{starlte,exynos9810-common}`, branch `a15`); official LineageOS support ended at 20. The replacements install as a Magisk module, so they work on any LineageOS 22-based build for this phone without changing `/vendor`.

## LineageOS 22 (Android 15), with the Magisk module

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
| Gatekeeper | 2 | 1: free HAL module (`gatekeeper/`) | 1: 32-bit copy | 0 |
| Keymaster | 5 | | | 5 |
| TEE client (`mcDriverDaemon`, `libMcClient`) | 3 | 3: Trustonic's BSD-licensed Kinibi 410 sources, ported to this kernel's driver API (`tee/`) | | 0 |
| Widevine DRM | 4 | | | 4 |
| GPU: Mali OpenGL ES / Vulkan | 4 | | | 4 |
| Audio: sound trigger, Dolby effect, speaker tuning | 5 | | | 5 |
| **Total** | **99** | **5** | **28** | **66** |

Gralloc, the hardware composer, the audio HAL and the video codecs are already built from Samsung's open-source Exynos code in this tree.

## LineageOS 24 (Android 17)

Since 2026-12-29 the reference phone runs an unofficial LineageOS 24.0 (kernel 4.9.337) without Magisk, with the replacements written to `/vendor` by `module/install-vendor.sh`.

**13 closed files that run on the application processor are left in `/vendor`:**

| Area | Left | Files |
|---|---|---|
| Radio | 4 | `cbd`, `libril`, `libsec-ril-impl`, `libsec-ril-dsds-impl` |
| GPS | 3 | `gpsd`, `lhd`, `gps.default` |
| Widevine DRM | 3 | service, `libwvhidl`, `liboemcrypto`. DRM cannot be replaced by free code, only removed |
| Fingerprint | 1 | `libbauthserver` |
| GPU | 2 | `libGLES_mali`, 32- and 64-bit |

On 2026-12-30 this went from 61 to 13: 30 replaced (`helpers/`, `camera/`, `sound/`, `radio/`, `gnss/`, `gnss-hal/`, `fingerprint/`, `keymaster/`), 18 removed because nothing on the phone uses them any more (reasons in `module/hide-los24.txt`). An earlier version of this page said 59; that number was derived from the Android 15 file list, and the count is now taken from the phone's `/vendor`.

Not in these numbers: this LineageOS build also has 13 closed libraries and Samsung's camera app in `/system_ext`.

| Check | Result |
|---|---|
| PIN through Android's own path (LockSettings, `gatekeeperd`, the free HAL, the secure world), test user | right PIN accepted, wrong PIN refused, right PIN accepted again; before and after a restart |
| `gatekeeper/test_gatekeeper` | 32 checks, 0 failed |
| After a restart with all stock files removed | TEE daemon, keymaster, keystore, gatekeeper, fingerprint, sensor and audio services run; 3 cameras, mobile network; playback and both microphones work |
| Sensors | All 32 of the free module's sensors are listed; rates, values and what was not checked are in `sensors/NOTES.md`. Samsung's SContext is left out: nothing here uses it |
| Helper libraries (`helpers/`) | `test_helpers`, `test_camera` and `test_json` make the same calls to the stock and the free files. The answers are equal except for three intended differences: after a lost connection the radio client starts with all 32 request tokens again (stock runs out of them); a camera sensor that cannot start is reported as an error (stock says it is on); ending the shared use of a sensor returns 0 (stock: an error) |
| `rild` | Both SIM slots register their interfaces, the SIM is read and the phone registers on the network. Time to register was compared with the stock file, two restarts each: no difference (LTE refuses the test SIM, so it ends up on 2G after a minute or two) |
| GNSS service | First fix after 6.2 s, 11 satellites, raw measurements |
| Cameras after the change | 1080p at 60 fps (rear) and 30 fps (front), 12 MP JPEG, no lost frames; the Vulkan filter on live frames is exact |
| Free camera library (`camera/`) | See the next section |
| Keys (`keymaster/`) | The phone starts and decrypts its storage with the free module. On a test user: file names stay encrypted after the user is stopped, a wrong PIN leaves them so, the right PIN opens them. Keys made by the stock and the free module work in the other; details in `keymaster/NOTES.md` |
| Speaker tuning (`sound/`) | Noise played through the speaker and recorded with the phone's own microphone: free and stock within 0.5 dB in every octave from 125 Hz to 16 kHz (two stock runs: 0.2 dB). Not yet judged by ear |
| Radio interface libraries (`radio/`) | Same calls, parcels and answers as stock in `run_test.sh`; `rild` registers all its interfaces with them and the phone was on the network 67 s after a restart |
| Fingerprint client (`fingerprint/`) | Same calls and buffers as stock with a pretended secure world, 12 of 12 deliberate mistakes noticed; the service starts with the same log as with the stock file. No finger was enrolled |
| GPS to modem library (`gnss/`) | Same bytes as stock in 58048 steps; `gpsd` loads it and runs. Assistance data over a real network was not checked |
| GPS interface library (`gnss-hal/`) | Same calls and callbacks as stock with an invented GPS driver, 10 of 10 deliberate mistakes noticed. With the real receiver, one run each: first fix after 5.2 s, 11 satellites and raw measurements with both |
| TEE daemon | Three rounds of three SIGTERMs: clean restart. Before the fix the second signal made it abort |

**Known problem of this LineageOS build, for the stock camera library only: it gets no motion data.** The free library does not ask for any. Its SELinux policy does not let the camera service pass a binder object to `system_server` (`avc: denied { transfer }`), so the sensor service cannot send it gyroscope, light or flicker readings. The stock library fails the same way. The other sensor users have the rule; `binder_call(hal_camera_default, system_server)` is missing in the device policy.

### Free camera library

Installed on 2026-12-30 in place of the four stock files, and checked after a restart. Both libraries were measured on the same phone, looking at the same scene.

| | Stock | Free |
|---|---|---|
| Rear 1080p | 60.0 fps, 42 ms from exposure to program | 60.0 fps, 42 ms |
| Rear 4K | not measured | 60.0 fps |
| Rear 1080p high speed | 120 and 240 fps | 119.4 and 240.2 fps, no frame missing |
| Rear 12 MP raw | 22.8 to 23.2 fps | 26.0 fps |
| Rear 12 MP JPEG | 17.2 fps | 16.5 fps |
| Raw values at 4, 8 and 16 ms (one colour) | 75, 152, 304 | 73, 147, 302: a straight line, black at 0 |
| Continuous focus, same target | 6.6 dioptre | 6.6 dioptre |
| Front | 2640x1980, listed twice (3 cameras in all) | full sensor, 3264x2448 at 30 fps (2 cameras in all) |

Also checked with the free library: manual exposure, gain, both lens openings (f/1.5 and f/2.4: half the brightness), manual focus, 4x zoom, the light, 1080p and 12 MP raw at the same time, frames matched with gyroscope samples and with GPU results by timestamp, and twelve openings in a row without a leak.

Both cameras together work at 1080p30 (30 s, no frame lost), as with the stock library. With 60 fps asked of both, the processor stops too, but the library's watchdog restarts the camera service and the next opening works; the stock library was not tried there. **Do not run the front camera at 1080p together with the rear one at 12 MP.** With the free library the camera processor stops answering and the camera stays dead until the phone is restarted; with the stock library the kernel crashes and the phone restarts by itself. The cause is below the library, in the kernel driver or the processor's firmware.

Not in it: Samsung's own processing (night and HDR merging, beauty, face detection by the closed libraries), so photos in poor light can be noisier than with Samsung's camera app, which is not supported. The flash, a camera app and video recording in it were checked by hand. Not checked: runs longer than 30 s.

Two build settings matter, and nothing reports an error without them. `USE_RAW_REVERSE_PROCESSING` with `USE_HW_RAW_REVERSE_PROCESSING` selects the processor's tuning for raw pictures; without it the raw values follow a curve. `paf_mode` must be on; without phase detection, continuous focus settles in the wrong place.

Not yet checked: a phone call, and enrolling a fingerprint. The radio log repeats `IO channel write error`: `rild` offers its data to Samsung's calling service `imsd`, which LineageOS does not have.

If you replace the gatekeeper on a running system, restart `gatekeeperd` too. It keeps its handle to the old HAL process, and every PIN then fails with "verify transaction failed".

## Verified

| Component | What was checked on the phone |
|---|---|
| Bluetooth | Loads the same firmware patch as stock (`bcm4361B2_semco.hcd`, chosen from the module maker code 0x33 the controller reports); the controller then reports the same HCI revision (0xe8), LMP subversion (0x4309) and buffer sizes as with the stock library; 3 Mbaud UART; 1.5 s low-power timeout; factory Bluetooth address kept; discovery finds nearby devices; survives a reboot as a Magisk module. |
| Hidden files (28) | After a reboot with all 28 hidden: the same HAL processes run as before, 41 sensors, 3 cameras and the fingerprint sensor are listed, the radio is in service, and GPS daemons run. |

| TEE client | The secure world (Kinibi 400C) accepts the free daemon and library: the daemon runs in the `tee` SELinux domain, loads the four start-up secure drivers and serves TA loading and the authentication token. Keymaster: keys made with the stock client still sign and verify, new keys work. Fingerprint, gatekeeper and DRM services open their TEE sessions through the free library. Widevine reports the same as stock (L3; L1 needs a factory keybox this phone's build does not have). Every check gave the same result as the stock client, including the failures. |
| Gatekeeper | `gatekeeper/test_gatekeeper` runs the stock and the free library against the phone's secure world with a made-up user: password handles made by one are accepted by the other, tokens carry the same user and authenticator IDs, wrong passwords, damaged handles and re-enrolment with a wrong old password are refused, and nine-step failure sequences give identical answers. `gatekeeper/test_reboot`: after four failures and a reboot, the fifth asks for a 30 s wait with both libraries, and does not with a build that stores an empty failure record. After a reboot with module 0.6 the gatekeeper service runs on the free library. |

The secure world reports the wait but does not enforce it: a right password is accepted during it, with the stock library too. Android's framework enforces it.

Not yet verified for the TEE client: enrolling or matching a fingerprint, which needs someone at the phone.

**How the module installs the TEE client.** The daemon and the keymaster start before Magisk mounts module files: the keymaster even before `/data` is mounted, because the data encryption needs it. So on every boot the stock daemon runs for about 3 s and the keymaster runs on the stock library until boot completes. The module then switches both: `post-fs-data.sh` restarts the daemon from the module before the fingerprint, gatekeeper and DRM services start, and `service.sh` restarts the keymaster and keystore2 once boot has completed. A from-source build that installs these files in `/vendor` has no such window.

Not yet verified for Bluetooth: audio to a headset, call audio over SCO (narrowband and wideband), and a module from the other maker (Murata, code 0x22).
