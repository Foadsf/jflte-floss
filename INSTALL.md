# Install (alpha)

This turns an existing LineageOS 18.1 `jfltexx` install into one with no proprietary code on the application processor. Do it one component at a time and check each one before going on. Every script backs up what it replaces, with mode, owner and SELinux label, and has a `rollback`. A full backup first is still wise. Use TWRP (boot, system, data) or `adb pull` of `/vendor` and `/system/vendor`.

## Before you start

1. You need LineageOS 18.1 for the GT-I9505, root over adb, and a host with the build tools from the README.
   - For root: Developer options › Rooted debugging, then `adb root` and `adb remount`.
   - After every reboot, run `adb root` again: the scripts need it.
2. While the stock vendor files are still on the phone, run `extract/extract.sh`, then `./build.sh mesa`. Later steps delete the stock libraries the extractor reads. `out/stock/` keeps your copies; keep them private.
3. The scripts run on the phone as root, from the directories named below. Push their inputs there with `adb push`.

Scripts go to `/data/local/tmp/floss` unless noted. Backups go under `/data/local/tmp/floss/*backup`. Copy them to the host before you wipe data.

## Order

### 1. System daemons, modem helpers, sensors, aptX (plain file replacement)

These replace stock files in place, keeping each file's metadata. Back up the original first: `adb pull <path> backup/`. Then push the new file over it and restore the mode, owner and label as below. Reboot after the batch.

| Build output | Install path | Mode, owner | SELinux label |
|---|---|---|---|
| `system/bin/irsc_util` | `/vendor/bin/irsc_util` | 755 root:shell | `irsc_util_exec` |
| `system/bin/macloader` | `/vendor/bin/macloader` | 755 root:shell | `macloader_exec` |
| `system/bin/thermal-engine` | `/vendor/bin/thermal-engine` | 755 root:shell | `thermal-engine_exec` |
| `modem/bin/ks` | `/vendor/bin/ks` | 755 root:shell | `mdm_helper_exec` |
| `modem/bin/efsks` | `/vendor/bin/efsks` | 755 root:shell | `mdm_helper_exec` |
| `modem/bin/qcks` | `/vendor/bin/qcks` | 755 root:shell | `mdm_helper_exec` |
| `sensors/build/sensors.vendor.msm8960.so` | `/vendor/lib/hw/sensors.vendor.msm8960.so` | 644 root:root | `vendor_file` |
| `audio/aptx/build/libaptX_encoder.so` | `/vendor/lib/libaptX_encoder.so` | 644 root:root | `vendor_file` |
| `audio/aptx/build/libaptXHD_encoder.so` | `/vendor/lib/libaptXHD_encoder.so` | 644 root:root | `vendor_file` |

For example:

```bash
adb push system/bin/thermal-engine /vendor/bin/thermal-engine
adb shell 'chmod 755 /vendor/bin/thermal-engine; chown root:shell /vendor/bin/thermal-engine; chcon u:object_r:thermal-engine_exec:s0 /vendor/bin/thermal-engine'
```

Check after the reboot:
- the modem comes up: SIM state, signal;
- Wi-Fi connects, and `cat /sys/module/dhd/parameters/nvram_path` names `/vendor/etc/wifi/nvram_net.txt`;
- `dumpsys sensorservice` lists the sensors;
- `getprop init.svc.vendor.thermal-engine` is `running`.
### 2. Audio

Push to `/data/local/tmp/csd`:
- `audio/acdb/build/libacdbloader.so`
- `out/data/floss_acdb.bin`
- `audio/acdb/tools/floss_acdb.sh`
- `audio/csd/build/libcsd-client.so`
- `audio/csd/tools/floss_csd.sh`

Then:

```bash
adb shell sh /data/local/tmp/csd/floss_acdb.sh install
adb shell sh /data/local/tmp/csd/floss_csd.sh install
```

Check: play audio on the speaker. With `out/java/callmode.dex`, `CallMode 2 20` puts the HAL in call mode for 20 s; logcat tag `csd-floss` should reach "CSD session up". See `audio/acdb/ACDB_FORMAT.md` and `audio/csd/CSD_PROTOCOL.md`.

### 3. Radio and GPS

Push `radio/build/fqmuxd`, `radio/build/gps.msm8960.so`, `radio/build/libril-floss.so` and `radio/tools/floss_radio.sh` to `/data/local/tmp/floss`, then:

1. `floss_radio.sh gps`. Check a GPS fix.
2. `floss_radio.sh ril`. Check SIM, signal, and calls, SMS and data if your SIM allows; see STATUS.md.
3. Reboot and check again.
4. `floss_radio.sh purge` deletes the 20 proprietary radio/GPS files (backed up).

### 4. Camera

Push to `/data/local/tmp/floss`:
- `camera/build/floss_camd`
- `camera/build/runas_camera`
- `camera/build/camera.msm8960.so`, twice: also as `camera.vendor.msm8960.so`
- `camera/tools/floss_cam_switch.sh`
- `camera/tools/floss_cam_m5.sh`
- `camera/tools/m5_stock.sha256`
- `camera/tools/init/floss_torch.rc`

Then:

1. `floss_cam_switch.sh floss` runs the FLOSS camera next to the stock files until the next reboot. Try both cameras in the camera app.
2. `floss_cam_m5.sh install`, then reboot. The FLOSS stack becomes permanent.
3. Check both cameras again, then run `floss_cam_m5.sh purge` to delete the 53 stock camera files (checked against `m5_stock.sha256`, backed up).

`camera/stubs/` holds empty replacements for `libmmcamera_faceproc.so` and `libvdis.so`. They are needed only while the stock camera stack is still installed. After the purge nothing loads them.

### 5. GPU

Push `gpu/mesa/stage/*.so`, `gpu/build/libC2D2.so` and `gpu/tools/floss_gpu.sh` to `/data/local/tmp/mesa`, then:

1. `floss_gpu.sh install`.
2. `floss_gpu.sh try`. This restarts the UI on Mesa until the next reboot; check the UI, a video, and the camera preview.
3. `floss_gpu.sh commit`, then `floss_gpu.sh c2d`, then reboot.
4. `floss_gpu.sh purge` deletes the remaining 9 Adreno files.

### 6. USB file transfer by default

```bash
adb push out/java/usbdefault.dex /data/local/tmp/
adb shell CLASSPATH=/data/local/tmp/usbdefault.dex app_process / UsbDefault mtp
```

This is the same as Developer options › Default USB configuration › File transfer. See `usb/README.md`.

## Rollback

Each script's `rollback` restores what it replaced or deleted from its backup. Do it in reverse order: GPU, camera, radio, audio. For step 1, push your `backup/` copies back with their original metadata.

## Known issues

- If macloader logs an SELinux denial writing `/data/.cid.info`, that file has the wrong label. That happens when something other than the macloader service created it. Run `restorecon /data/.cid.info` and then `start vendor.macloader`. On a clean install, policy creates the file with the right label.
- A 5 s stall in audioserver kills the audio HAL. The CSD client never blocks the HAL for that long; if you change it, keep it that way.
- The camera daemon must not be killed while a camera close is pending: the kernel oopses. The scripts wait for every camera to close.
