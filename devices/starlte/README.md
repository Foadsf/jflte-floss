# Samsung Galaxy S9 SM-G960F (`starlte`)

Part of [Fully FLOSS LineageOS for Samsung Galaxy devices](../../README.md). Work in progress: see [STATUS.md](STATUS.md).

Exynos 9810, Mali-G72 GPU, Shannon modem, Broadcom BCM4361 Wi-Fi/Bluetooth and BCM4775 GPS. The Exynos models only: SM-G960F, SM-G960F/DS and SM-G960N. Snapdragon models (SM-G960U and others) cannot be unlocked.

## Layout

| Directory | What it replaces | Licence |
|---|---|---|
| `bluetooth/` | `libbt-vendor.so`: LineageOS `libbt` with `vnd_starlte.txt` and `libbt-starlte.diff` (module-maker detection, ROM-name mapping, LPM timeout) | Apache-2.0 |
| `tee/` | `mcDriverDaemon`, `libMcClient.so` (32- and 64-bit): Trustonic's Kinibi 410 TEE client from LineageOS, with `kinibi410-api63.diff` porting it to the S9 kernel driver's API 6.3 | BSD-3-Clause |
| `gatekeeper/` | `gatekeeper.exynos9810.so`: lock-screen password checks through the secure world, with two on-phone tests | Apache-2.0 |
| `sensors/` | `sensors.sensorhub.so`, `sensors.bio.so`, `sensors.grip.so` and `libflicker.so`: one HAL module for all sensors, with a test for the PC. All four LED channels of the optical sensor work at once, at up to 800 Hz (stock: two, at 100 Hz) | Apache-2.0 |
| `helpers/` | 19 small files: the radio daemon `rild`, the GNSS service, the radio client, feature-flag libraries, the camera's sensor listener, marker and plug-in libraries, the Vulkan loader stub and fingerprint factory tests; with three programs that compare them with the stock files on the phone | Apache-2.0; includes JsonCpp (public domain or MIT) |
| `camera/` | `camera.exynos9810.so`, `libexynoscamera3.so`, `libhfd.so` and `libcnn.so`: Samsung's own published camera source, with `s9.patch` fitting it to the S9's kernel and cameras, and three tests. The camera processor's firmware stays closed. LineageOS 24 only | Apache-2.0 |
| `module/` | Magisk module that installs the replacements and hides stock files without changing `/vendor`, and `install-vendor.sh`, which does it without Magisk | Apache-2.0 |
| `deps/` | `fetch.sh` fetches pinned public sources (JsonCpp, LineageOS `libbt`, Bluetooth, libcutils and liblog headers) | Apache-2.0 |

## Build

Requirements: Linux x86-64, Android NDK 28.2.13676358 (`NDK=` to override), bash, git, curl, zip.

```bash
bluetooth/build.sh
tee/build.sh
gatekeeper/build.sh    # after tee/build.sh
sensors/build.sh       # "test" also runs its test on the PC
helpers/build.sh
camera/build.sh        # connect the phone: it links against free libraries pulled from it
VERSION=0.6 VERSIONCODE=6 module/build.sh   # module/build/floss-starlte.zip
```

## Install

There are two ways. After either one, test a PIN on a throwaway Android user before you rely on your own lock screen: `adb shell pm create-user test`, `am start-user N`, `cmd lock_settings set-pin --user N 471147`, `cmd lock_settings verify --old 471147 --user N`, then `pm remove-user N`.

**LineageOS 24, without Magisk.** `module/install-vendor.sh` writes the files to `/vendor` and removes the stock files listed in `module/hide.txt` and `module/hide-los24.txt`. It needs *Rooted debugging* (Developer options) and first makes a backup, which it can put back:

```bash
module/install-vendor.sh backup  stock-files    # keep this folder
module/install-vendor.sh install stock-files
module/install-vendor.sh restore stock-files    # to undo
```

Restart the phone after installing or restoring. A LineageOS update replaces `/vendor`, so back up to a new folder and install again after each one.

**LineageOS 22, with Magisk.** You need LineageOS 22 or a build based on it (such as /e/OS) for this phone, and Magisk. Install `floss-starlte.zip` from the Magisk app (Modules › Install from storage) or with `adb shell su -c 'magisk --install-module /path/floss-starlte.zip'`, then reboot. To undo, disable or remove the module in Magisk and reboot.

## How it was made

`PROVENANCE.md` in this directory says where each fact comes from.
