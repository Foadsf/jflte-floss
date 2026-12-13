#!/usr/bin/env bash
# build_java.sh - the three shell-run Java helpers as dex files, run with
# app_process (no APK): out/java/{usbdefault,callmode,tone}.dex.
# Needs: JDK (javac), Android SDK build-tools (d8) and a platform android.jar.
# SPDX-License-Identifier: Apache-2.0
set -euo pipefail
REPO="$(cd "$(dirname "$0")/.." && pwd)"
SDK="${ANDROID_SDK:-$HOME/Android/Sdk}"
BT="${BT:-$(ls -d "$SDK"/build-tools/* | sort -V | tail -1)}"
AJ="${AJ:-$(ls -d "$SDK"/platforms/android-*/android.jar | sort -V | head -1)}"
[ -x "$BT/d8" ] && [ -f "$AJ" ] || { echo "Android SDK build-tools/platform not found under $SDK" >&2; exit 1; }
O="$REPO/out/java"; rm -rf "$O"; mkdir -p "$O"
for j in usb/UsbDefault.java:usbdefault audio/csd/java/CallMode.java:callmode audio/acdb/java/Tone.java:tone; do
    src="${j%%:*}"; name="${j##*:}"; c="$O/$name.classes"; mkdir -p "$c" "$O/$name.d"
    javac -nowarn --release 8 -cp "$AJ" -d "$c" "$REPO/$src" 2>&1 | grep -v -i warning || true
    "$BT/d8" --min-api 30 --lib "$AJ" --output "$O/$name.d" $(find "$c" -name '*.class')
    mv "$O/$name.d/classes.dex" "$O/$name.dex"; rm -rf "$c" "$O/$name.d"
done
ls "$O"
