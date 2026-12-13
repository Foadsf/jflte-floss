# FLOSS radio and GPS stack for the GT-I9505 (jflte)

Status 2026-12-12: **installed and the 20 remaining proprietary radio/GPS files deleted** (qmuxd was already replaced). No proprietary code runs on the application processor for the modem or GPS. The MDM9215 modem firmware itself stays (it runs on the modem, signed).

## What replaces what

| Stock (proprietary) | FLOSS replacement | Source |
|---|---|---|
| `/vendor/bin/qmuxd` + libqmi* / libidl / libdiag / libdsutils | `fqmuxd` at the same path, same service, SELinux domain and socket directories (`/dev/socket/qmux_{radio,gps,audio,bluetooth}/qmux_connect_socket`, SOCK_SEQPACKET) | `src/fqmuxd.c` |
| `libril-qc-qmi-1.so`, `libril-qcril-hook-oem.so`, `libqcci_legacy`, `libqdp`, `libqdi` | `/vendor/lib/libril-floss.so` loaded by the LineageOS rild/libril (`rild.libpath`, one line of `/system/build.prop`) | `src/floss_ril.c` |
| `netmgrd`, `libnetmgr`, `libdsi_netctrl` | data calls are started by the RIL (QMI WDS on hsicctlN, interface rmnet_usbN); netd configures the interface from the RIL response. init disables `vendor.netmgrd` because its binary is gone | `src/floss_ril.c` |
| `libloc_api_v02`, `libloc_ds_api` (+ LineageOS loc_eng HAL) | `gps.msm8960.so`: QMI LOC v02 client behind the legacy GPS HAL interface (fixes, SV status, NMEA, time/XTRA injection, aiding-data delete) | `src/floss_gps.c` |
| — | `fqmi.c`: shared QMI client (framing, CTL client ids, requests, indications) | `src/fqmi.c` |

Protocol sources: libqmi's message JSON (libqmi `data/`, https://gitlab.freedesktop.org/mobile-broadband/libqmi) and enums, CAF's BSD `location_service_v02.{h,c}` and `LocApiV02Adapter.cpp` (CM11 `hardware/qcom/gps`), the GPL kernel (`rmnet_usb_ctrl.c`, `rmnet_usb_data.c`), LineageOS `hardware/ril`. No vendor code was read or traced.

## Install, purge, rollback

`tools/floss_radio.sh` (on the phone as `/data/local/tmp/floss/floss_radio.sh`, run as root): `gps` (fqmuxd + GPS HAL), `ril` (RIL + build.prop line), `update` (reinstall the built files), `purge` (back up and delete the 20 files), `rollback` (restore every file from `/data/local/tmp/floss/radiobackup` with mode, owner and label, remove the FLOSS RIL, restore `rild.libpath`), `status`. Host copies of every backed-up file: `backups/radio-g1/purged/` (23 files: the 20 purged, stock qmuxd, LineageOS GPS HAL, stock build.prop).

Installed builds (sha256 prefix): fqmuxd `988ebfa5`, GPS HAL `e07b2db2`, RIL `b94fd665` (2026-12-12 rebuild: `fqmi_request` and the RIL's `req()` now initialise the response message. rild had crashed with SIGSEGV in `fqmi_get` when it read an uninitialised response after a failed request.)

## Verified on the phone (after cold boots, the last one with the files deleted)

- Boot: no crashes (`logcat -b crash` empty), no library load failures from the purge, init reports `vendor.netmgrd` binary missing and leaves it stopped; camera daemon still up.
- fqmuxd: 3 HSIC control ports, clients from rild (radio), the GNSS HAL (gps) and test tools at the same time; each port's client ids are reset on open; client CTL Sync answered locally (a client sync had wiped the RIL's ids, see below).
- RIL through the Android framework: SIM card status (USIM ready, PIN disabled), IMSI (MCC/MNC 204-08), SIM file reads (`gsm.sim.state=LOADED`, SPN/service table read), signal strength (GSM/UMTS RSSI reaches SignalStrength, level 4), registration state (REG_DENIED_EM = emergency calls only, matching the modem), baseband version, device identity, radio capability, preferred network type (9), airplane mode on/off (modem low power 1 ⇄ online 0).
- RIL driven directly (`src/riltest.c`): network scan (3 networks, one forbidden), SMSC address read from the SIM, a data call attempt that fails cleanly with a PDP fail cause because the modem is not attached.
- GPS through the framework (LocProbe, `tools/locprobe`): first fix 7.8 s, 30 fixes in 55 s, best 5 m, 19 satellites used (purged system); XTRA download and injection by the framework (34 parts, modem reports 168 h validity); time injection.

## Not verified (the network rejects the SIM: registration denied, reject cause 2 earlier)

Voice calls (dial/answer/hang-up/DTMF/hold/conference), SMS send/receive/ack, USSD, mobile data (WDS start network + rmnet_usb in 802.3 mode + netd), manual network selection, PIN/PUK entry. The code paths exist and follow the QMI layouts in libqmi; they need a SIM that registers. Emergency calls were deliberately not tested.

## Known gaps

- **In-call audio:** since 2026-12-13 a FLOSS QMI CSD client (`../audio_csd`, see `CSD_PROTOCOL.md` there) sets up the MDM voice session. It is verified through the HAL call sequence and the modem joins SLIMbus. Audio in a real network call is unverified (SIM rejected).
- Not implemented (return REQUEST_NOT_SUPPORTED): supplementary-service queries (call waiting, forwarding, CLIP), SIM logical channels/APDU (OMAPI), STK envelopes, cell broadcast config (accepted as no-op), SET_INITIAL_ATTACH_APN (accepted; the modem's default profile is used), last-call-fail cause detail (reports NORMAL).
- CLIR on dial uses QMI VOICE dial TLV 0x11 (not in libqmi's JSON); unverified.

## Incidents and lessons from this stage

- Kernel panic at 16:45 during the first framework GPS run: corrupted `files_struct` in an init fork child while the GNSS service crash-looped (HAL passed NMEA without a terminating NUL; `hidl_string` aborts). HAL fixed. Not proven causal.
- A CTL Sync from one client resets every client's ids on that port: fqmuxd now answers client syncs itself.
- The RIL must not report the radio state until the modem has reached the requested operating mode (it switches some time after the response), or the framework never sends the power-on.
- libril has one binder thread: anything that waits on the network runs in its own thread.
- logd's chatty filter prunes radio-uid lines at boot; routine "SIM file not found" (QMI 80) is no longer logged.
