# FLOSS libcsd-client for GT-I9505 (fusion3: APQ8064 + MDM9215)

Status 2026-12-13: **installed.** It runs the audio HAL's call sequence without errors, and the modem joins the SLIMbus voice channels. It survives a cold boot. Real call audio is not verified, because the network rejects the SIM and emergency calls are off limits.

## Why it is needed

On fusion3 the vocoder runs on the MDM, not on the APQ's LPASS. When `ro.baseband=mdm`, the LineageOS msm8960 audio HAL `dlopen`s `libcsd-client.so`. The HAL then drives the modem's voice session through QMI service 0x14 (CSD, "Core Sound Driver"). It reaches the service over QMUX on the HSIC control port. The modem is a SLIMbus satellite (logical address 0xb) on the same bus as the WCD9310 codec and the eS325. Once the CSD devices and the voice session are up, it opens its own SLIMbus channels to the codec. Without a working client, a call connects with no audio in either direction.

## Sources (static only, no tracing)

- **API.** The HAL side, `hardware/qcom/audio` `msm8960/platform.c` (lineage-18.1-caf-msm8960, Apache-2.0), gives the typedefs and call sites, the non-`NEW_CSDCLIENT` variants and Samsung's `_og` voice entry points.
- **Protocol.** The QCCI service object in the stock library was decoded statically with `tools/idl_dump.py` (run it on your own copy of the stock `libcsd-client.so`; its output is not distributed here): service 0x14, 123 requests, 123 responses and 11 indications. The format follows the BSD-3 `qmi-framework` (`qmi_idl_lib_internal.h`). Two encoding rules matter:
  - A top-level string carries no length prefix.
  - A string or variable array inside an aggregate carries a 1-byte length (2 bytes if the maximum is over 255).
- **Sequencing and constants.** These come from Ghidra analysis of the stock library: sample-rate rule, volume index formula, EC device choice, TTY mapping and record tap points. No proprietary code or tables are linked or copied.

## Transport

`fqmuxd`'s `/dev/socket/qmux_audio/qmux_connect_socket` (radio:audio 0660). Existing policy already allows `hal_audio_default` to connect to it, so no SELinux change was needed. The client links `../radio/src/fqmi.c` and allocates its own client id for service 0x14. It never sends a CTL Sync.

## Messages used

Every response carries result TLV 0x02 (u16 result, u16 error). Most also carry a CSD status u32, at TLV 0x10 for open, control and device requests, 0x11 for close, and 0x12 for requests 0x33 and up. Open responses return the handle in TLV 0x11.

| Id | Request | Request TLVs |
|---|---|---|
| 0x21 / 0x22 | init / deinit | none |
| 0x23 | open passive voice stream | 0x01 bare `"default modem voice"` |
| 0x25 | open full voice context | 0x01 `[len8]name`, u32 2, u32 0x10037 |
| 0x26 | open passive voice manager | 0x01 `[len8]name` |
| 0x27 | open device control | none |
| 0x28 | close | 0x01 handle |
| 0x29 / 0x2a | device enable / disable | 0x01 dc; 0x02 `[n8]` × (id, rate, 16 bits) / `[n8]` × id |
| 0x2b | AFE loopback | 0x01 dc; 0x02 tx, rx, u8 enable, u16 mode 1 |
| 0x33 | voice context: set device config | 0x01 ctx; 0x02 token, tx, rx, tx rate, rx rate |
| 0x34 / 0x35 | voice context enable / disable | 0x01 ctx; 0x02 token |
| 0x36 | rx volume index | 0x01 ctx; 0x02 token, index |
| 0x3e | stream mute | 0x01 stream; 0x02 token, dir 0, mute |
| 0x4c | stream UI property | 0x01 stream; 0x02 token, module, param 0x10e00, `[len16]` data (slow talk 0x10ee3, FENS 0x10eeb) |
| 0x4e / 0x4f | in-call record start / stop | 0x01 stream; 0x02 token; 0x03 rx tap; 0x04 tx tap; 0x10 device; 0x11 mode 0x10f7b |
| 0xa1 / 0xa2 | in-call music start / stop | 0x01 stream; 0x02 token; 0x03 device 0x2e |
| 0x55 / 0x56 | voice manager attach / detach context | 0x01 mgr; 0x02 token, ctx |
| 0x57 / 0x58 | voice manager start / stop | 0x01 mgr; 0x02 token |
| 0x5b | TTY mode | 0x01 mgr; 0x02 token, mode |
| 0x5c | wide voice | 0x01 mgr; 0x02 token, flag |

## Sequence (as the stock client)

- **Init.** init, then open device control, stream, context and manager. A service thread does this: every 2 s for the first 15 attempts, then every 30 s. It rebuilds the session after a QMUX link loss (modem restart).
- **enable_device(rx, tx, flags).** Device enable for rx, tx and the EC reference: 0x2c for rx 10/0xf/0x1a, 0x3c for 0x27/0x30/0x32, otherwise 0x2b. Rates follow the stock rule: ids 0x30–0x33 and 0x80/0x81 use 8 kHz, or 16 kHz when flag 0x800 (wide band) is set; 0x26/0x27 use 16 kHz; everything else uses 48 kHz. During a call, with the devices off (state 3), it also re-runs config, context enable and attach.
- **start_voice.** Device config, context enable, attach, wide voice, slow talk and FENS, TTY on the TTY devices (rx 0x66 / tx 0x65), then manager start. After that come volume and mute. A pending in-call record or music request then starts.
- **stop_voice.** Manager stop, detach, context disable, device disable. If the modem refuses the stop, the stock client stays in the call state and refuses every later call. This client closes its handles and reopens them instead. That case did happen, after a second CSD client poked the session.
- **Volume.** index = (int)(steps·(100−v)/100 + 0.5), with steps from `ro.config.vc_call_vol_steps` (default 5).

## Threading and timeouts (fixed 2026-12-13)

audioserver aborts itself if a HAL call takes more than 5 s (`TimeCheck timeout for IAudioPolicyService`), and the audio HAL is then restarted. The first version broke that limit in two ways:
- **Bring-up held the lock.** The service thread held the client lock during bring-up, through the QMUX connect, the 5 s client-id request and the 10 s CSD requests, so a HAL call blocked behind it.
- **start_voice waited.** `start_voice` waited up to 5 s for the session.

Seen on the phone, on the first call after a boot: `select_devices` blocked, then audioserver aborted. The same signature was reproduced on demand by pausing `fqmuxd` (`tools/stall.sh`).

The fix:
- **Bring-up without the lock.** The service thread opens and closes the link without holding the lock. HAL calls touch the link only in the ready and call states.
- **Deferred call start.** `start_voice` before the session is up returns at once. The service thread starts the call when the session comes up.
- **3 s timeout.** Requests time out after 3 s. After a timeout the session is marked stalled: later requests fail at once, the service thread rebuilds the session, and a call the HAL still has running is started again.

Verified with the same stall reproduction, an `fqmuxd` pause during an established call, four normal call cycles including a speaker switch, and a call placed right after a cold boot:
- No audioserver abort in any of them.
- The deferred start ran 10 s into the stall.
- The mid-call stall was rebuilt and the call restarted in 159 ms.

States: 0 none, 1 ready, 2 in call, 3 devices off in call, 4 rebuild, 12 loopback, −1 link lost, −2 deinit. Exports: the HAL's non-NEW API plus `csd_client_start_voice_og` / `stop_voice_og`, `csd_client_volume_index`, `csd_client_fens`, `csd_client_wide_voice` and `csd_client_floss_state`.

## Verified on the phone

- **Probe.** `src/csdtest.c probe`: init, then all four handles open, then deinit.
- **Real HAL call sequence.** `java/CallMode.java` puts AudioService in `MODE_IN_CALL` (mode 2).
  - The HAL selects voice-handset / voice-handset-mic (ACDB 7/34). The client logs enable_device, then start_voice to state 2, with no CSD errors.
  - Volume and mute changes during the call return rc 0.
  - Mode 0 stops the session cleanly.
  - dmesg shows the modem joining SLIMbus (`SAT connect MC:0x11/0x10, LA:0xb`) at start and leaving (`SAT disconnect LA:0xb`, RX channels 134/135) at stop.
- **Device switch during a call.** Handset to speaker: disable, state 3, enable rx 15 / tx 35 / ec 44, and the modem reconnects.
- **Repeated calls.** Three handset/speaker/handset cycles in a row ran with zero errors.
- **Install, rollback, reinstall and cold boot.** After the boot: SIM LOADED; rild, fqmuxd and the audio HAL up; empty crash log; a call cycle reaches state 2.

## Not verified

- **Voice actually heard in a network call.** The SIM is rejected (registration denied), and emergency calls are deliberately not tested.
- **Acoustic check.** An AFE loopback test was tried: a second CSD client asked for 0x2b during HAL call mode. The modem refused the device enable from that second client (QMI_ERR_GENERAL), so it gave no acoustic evidence.
- **TTY, slow talk, FENS, wide band (16 kHz) devices, Bluetooth SCO voice and headset voice devices.** The code follows the stock layouts, but no network call was available to exercise them.
- **In-call record (`incall-rec-*`) and in-call music.** Implemented per the stock messages. The modem refuses the record device enable (0x2d/0x2f) with QMI_ERR_GENERAL, even when retried after the HAL has opened its capture PCM. The jf `mixer_paths.xml` has no in-call record or music route, and the jf device tree does not enable these features. So this probably fails with the stock library too, but the stock library was not tested.
- **Recovery after a modem restart.** The code path exists (link loss sets state −1, then the thread rebuilds the session). It was not forced.

## Build, install, rollback

- **Build.** `./build.sh` (NDK 28.2, armv7a API 30, `-Werror`) produces `build/libcsd-client.so`, `build/csdtest`, `build/aastat` and `build/rawstat`.
- **Install.** As root: `tools/floss_csd.sh install|rollback|status`, from `/data/local/tmp/csd/`. Install backs up the current library once to `/data/local/tmp/floss/csdbackup/libcsd-client.so.orig`, with mode, owner and label in `META`, then restarts the audio HAL. The backed-up file is the earlier FLOSS no-op stub, `fefca180…`; the host copy is `backups/csd/libcsd-client.so.stub`.
- **Currently installed.** sha256 `a0ebca36b07b6cab` (threading fix; before it `34f14879e6eba8ae`), 644 root:root, `vendor_file`. The pre-fix source is in `backups/csd/csd_client.c.pre-lockfix`.

## Test tools (`src/`, GPL-2.0)

- `csdtest.c`: probe, loopback, and voice without the HAL.
- `rawstat.c`: ALSA capture of MultiMedia1 through the system tinyalsa; prints level statistics only and keeps no audio.
- `aastat.c`: AAudio level statistics. AAudio capture is silenced for root and refused for shell from adb.
- `runas_shell.c`: an unfinished helper. Its context switch does not take effect.
- `java/CallMode.java`: sets the AudioService mode, with options for speakerphone and a VOICE_CALL capture that only counts frames.
