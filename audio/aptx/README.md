# FLOSS aptX / aptX HD encoders for jflte

`libaptX_encoder.so` and `libaptXHD_encoder.so` are the libraries LineageOS 18.1's Bluetooth stack loads with `dlopen()`. Each is a thin shim that exposes the ABI from `system/bt stack/a2dp/a2dp_vendor_aptx{,_hd}_encoder.cc` on top of libopenaptx (`src/openaptx.c` from github.com/pali/libopenaptx at 811bc18, GPL-3.0-or-later; see `src/COPYING`).

Build: `./build.sh` (Android NDK r28, armv7a API 30). DT_NEEDED is libc and libdl only.

## Verification (2026-12-12, on the GT-I9505)

- **aptX:** `tests/roundtrip.c` drives each encoder through the system/bt calling convention and dumps the encoded stream. Against the stock Qualcomm `libaptX_encoder.so`, run on the phone as a black box, the FLOSS output is **byte-identical** for two signals:
  - a 1 kHz tone with a 200 Hz → 15 kHz chirp;
  - full-scale white noise with −32768/32767 samples.
- **aptX HD:** `tests/roundtrip_hd.c` packs PCM and serialises codewords with the same expressions as the caller.
  - The libopenaptx HD decoder consumes the whole stream with no sync or parity errors.
  - Chirp SNR is 52.3 dB at lag 0.
  - There is no stock reference to compare against: this phone never shipped an HD encoder.
- **On the device:** after a Bluetooth restart, `com.android.bluetooth` maps both libraries and logs `initialized Source codec aptX` and `initialized Source codec aptX-HD`.
- **Not yet verified:** streaming to a real aptX or aptX HD headset, which needs a sink device.

## Installed files

`/system/vendor/lib/libaptX_encoder.so` (sha256 4372e128…) and `/system/vendor/lib/libaptXHD_encoder.so` (sha256 68c6e736…), both `root:root 0644` with label `vendor_file`. Use `chcon`: `restorecon` left them as `system_file`. Neither file existed before, so rollback is deleting them.
