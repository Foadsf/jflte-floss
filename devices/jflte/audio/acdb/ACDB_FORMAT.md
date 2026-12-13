# FLOSS ACDB loader for GT-I9505 (APQ8064 ADSP calibration)

Status 2026-12-13: **installed.** On speaker playback the ADSP runs Samsung's COPP topology (0x10001f03) again. Its parameters read back from the ADSP as sent; the two exceptions are explained below. The loader survives a cold boot. It replaces a no-op `libacdbloader` stub, under which the ADSP ran with topology 0 and no calibration.

## What it does

The LineageOS msm8960 audio HAL (`platform.c`, Apache-2.0) `dlopen`s `libacdbloader.so` and calls four functions:
- `acdb_loader_init_ACDB`
- `acdb_loader_send_audio_cal(acdb_id, capability)`
- `acdb_loader_send_voice_cal(rx, tx)`
- `acdb_loader_deallocate_ACDB`

The loader looks the calibration up in `/vendor/etc/floss_acdb.bin`. It copies the parameter blocks into one ION buffer and hands that buffer's offsets to the GPL kernel driver `arch/arm/mach-msm/qdsp6v2/audio_acdb.c` (`/dev/msm_acdb`). From there `q6adm.c` and `q6afe.c` send them to the ADSP when a COPP or AFE port opens.

- **Source.** `src/acdb_loader.c`, Apache-2.0 to match the HAL. Logs under the tag `acdb-floss`.
- **Data file.** `out/data/floss_acdb.bin`, generated from your phone's `libaudcal.so` by `extract/extract.sh` (not distributed). From the GT-I9505 library below it is 690 468 bytes, sha256 `0dd52ac2…`.
- **Extractor.** `tools/acdb_extract.py`, GPL-2.0. It reads the tables out of the stock `libaudcal.so` (sha256 `f0a96330…`) as data, statically. No code from the stock library is run or copied.
- **Provenance.** The calibration values are Samsung/Qualcomm tuning data for this hardware. They are kept like firmware: data the FLOSS code feeds to the DSP. They are not FLOSS.

## Kernel interface (from the GPL kernel headers)

- **Setup.** ION allocation: 0x66000 bytes from the audio heap (id 28), shared and mapped. `AUDIO_REGISTER_PMEM` (0x4004610f) takes the share fd.
- **Calibration blocks.** Each table ioctl takes `{int32 8, {size, offset}}`. The voice ioctls take `{0x78, 15 × {size, offset}}`. Topology ioctls take a u32. `HW_DELAY_RX/TX` take `{n, ptr}`.
- **Payload layout.** Every block is a run of `{u32 module, u32 param, u16 size, u16 0, data, pad to 4}`, which is what `ADM_CMD_SET_PARAMS` carries.
- **Buffer layout.** Offsets follow the stock loader:

  | Block | Offset |
  |---|---|
  | voice vocproc + volume | 0 |
  | voice stream | 0x1e000 |
  | audproc rx / tx | 0x5a000 / 0x5b000 |
  | audio volume rx / tx | 0x61000 / 0x62000 |
  | AFE rx / tx | 0x63000 / 0x64000 |

## Sequence (as the stock loader, from a static read of it)

- **init.** ION setup, then the ASM topology for app 0x11130.
- **send_audio_cal(dev, cap).** For each path in `cap` (bit 0 rx, bit 1 tx):
  1. ADM topology {dev, 0x11130}, sent only if it is non-zero.
  2. ASM topology.
  3. audproc {dev, rate, 0x11130}. The rate is 8 kHz for dev 0x15/0x16, 16 kHz for 0x26/0x27, and 48 kHz otherwise.
  4. Gain-dependent COPP volume {dev, 0x11130, step 0}.
  5. AFE {dev, 48000}, for dev 8, 0xe and 0xf only.
  6. hw delay (device property AVSYNC).
- **send_voice_cal(rx, tx).** Runs only for a valid device pair:
  1. Voice topologies.
  2. Sidetone (module 0x1270e param 0x1270f).
  3. 15 vocproc blocks, 15 vocproc volume blocks (6 steps each) and 15 stream blocks over networks × vocoder rates.
  4. AFE and hw delay for tx then rx.
- **Deviations from stock.** Zero-size blocks get offset 0. Missing sidetone data sends {0, 0}; stock would send whatever was left on its stack.

## Data file `FACDB1`

```
"FACDB1\0\0"
u32 npool, then npool × { u32 len, bytes, pad to 4 }   distinct values
u32 ntables, then per table: u32 id, u32 keylen, u32 n, n × { key, u32 pool index }
```

Rows are sorted by key bytes, and the loader binary-searches them. Duplicate keys keep the first entry, as the stock linear search does; none of them conflicted. A value is either a u32 (topologies) or a parameter list `u32 n, n × {u32 module, u32 param, u32 size, data}`.

The table addresses are VAs in `libaudcal.so` (Ghidra address − 0x10000):

| id | table | key | rows | source |
|---|---|---|---|---|
| 1 | ADM topology | dev, app | 452 | 0x98368 |
| 2 | ASM topology | app | 4 | 0x99a90 |
| 3 | audproc | dev, rate Hz, app | 860 | K 0x94a90 / V 0xd9e60 |
| 4 | audio volume (COPP) | dev, app, step | 6976 | K 0x9b060 / V 0x117914 |
| 5 | AFE | dev, rate Hz | 16 | K 0x947f0 / V 0x117778 |
| 6 | AVSYNC (hw delay) | dev | 112 | 0x103cf4 |
| 7 | voice topology | dev | 113 | 0x9a0e8 |
| 8 | valid voice pairs | tx, rx | 86 | 0xb03c8 |
| 9 | sidetone (pair AFE) | tx, rx | 86 | K 0x93818 / V 0x1034d4 |
| 10 | vocproc | tx, rx, tx Hz, rx Hz, net, vrate | 3945 | K 0x7bde8 / V 0x104264 |
| 11 | vocproc volume | tx, rx, net, vrate, step | 7470 | K 0xb0eb8 / V 0xde828 |
| 12 | voice stream | net, vrate | 15 | K 0x97360 / V 0x103078 |

`tools/acdb_dump.py FILE TABLE KEY...` prints one entry's parameters.

## Verified on the phone

- **Readback.** `src/acdbtest.c` reads parameters back from the live COPP through `/dev/msm_rtac`: `AUDIO_GET_RTAC_ADM_INFO`, then `ADM_CMD_GET_PARAMS` 0x1030b in `rtac.c`. `java/Tone.java` plays a sine on the speaker (acdb 15) while it reads.
  - **Stub, cold boot.** COPP topology 0x0, and 10 of 15 parameters equal the data, only because DSP defaults happen to coincide.
  - **FLOSS loader, two cold boots.** Topology 0x10001f03, and 13 of 15 parameters byte-identical, among them the 472-byte equaliser, the 176-byte block in module 0x10c2a and the 76-byte block in module 0x10c02.
  - **The two that differ:**
    - Rx codec gain (0x10c37/0x10c38, Q13): sent 0x1009 (−6.0 dB), read 0x1008. The default 0x2000 changed, so the value was applied; the 1-LSB difference is probably internal rounding (inferred).
    - Samsung module 0x10001f01: its GET returns a 6576-byte state struct, of which RTAC returns at most about 4 KB. 497 of the 520 bytes sent appear at the same offsets; the first 11 bytes differ.
- **HAL logs.** `send_audio_cal` runs for speaker 15, handset 7 and mic 34, and `send_voice_cal` runs for rx 7 / tx 34 in call mode. The kernel logs no ADM/ACDB errors.
- **Cold boot, install and rollback.** `tools/floss_acdb.sh` was exercised in both directions.

## Not verified / known

- **hw delay.** `afe_send_hw_delay` logs `cmd 0x100dc returned error 0x3`. The ADSP refuses `AFE_PARAM_ID_DEVICE_HW_DELAY`, and `q6afe.c` ignores the result. Every AVSYNC entry is {48000 Hz, 0 µs}. The stock loader sends the same data, so the same message is expected; not checked against stock, because stock blobs are not run.
- **Voice calibration.** It is sent as stock sends it. On fusion3 the vocoder runs on the MDM, which keeps its own calibration, so the APQ voice tables probably have no effect.
- **Acoustic comparison against stock.** Not done (no stock run).
- **Readback coverage.** Only the speaker path was read back. Headset, BT and the tx paths were not.
- **Not implemented.** The ANC and MBHC exports are no-ops: on jf, `wcd9310` loads those files only when features that are disabled are on.

## Install / rollback

1. Run `./build.sh` (NDK 28.2, armv7a API 30, `-Werror`).
2. Run `extract/extract.sh` (once), then push `build/libacdbloader.so`, `out/data/floss_acdb.bin` and `tools/floss_acdb.sh` to `/data/local/tmp/csd/`.
3. As root, run `floss_acdb.sh install|rollback|status`.

Install backs up the library it replaces once to `/data/local/tmp/floss/acdbbackup/` (copy it off the phone too), then restarts the audio HAL. Installed: loader `85b17c0a…` (644 root:root, `vendor_file`), data `0dd52ac2…` (`vendor_configs_file`).
