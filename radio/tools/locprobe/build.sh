#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# build the LocProbe test APK with the SDK command-line tools (no Gradle)
set -euo pipefail
cd "$(dirname "$0")"
BT=$HOME/Android/Sdk/build-tools/35.0.1; AJ=$HOME/Android/Sdk/platforms/android-34/android.jar
rm -rf out && mkdir -p out/classes out/dex
javac -nowarn --release 8 -cp "$AJ" -d out/classes src/org/floss/locprobe/Main.java 2>&1 | grep -v warning || true
"$BT/d8" --min-api 30 --lib "$AJ" --output out/dex $(find out/classes -name '*.class')
"$BT/aapt2" link -o out/unsigned.apk -I "$AJ" --manifest AndroidManifest.xml
(cd out/dex && zip -q ../unsigned.apk classes.dex)
"$BT/zipalign" -f 4 out/unsigned.apk out/aligned.apk
[ -f debug.keystore ] || keytool -genkeypair -keystore debug.keystore -storepass android -keypass android -alias dbg -keyalg RSA -keysize 2048 -validity 10000 -dname CN=locprobe >/dev/null 2>&1
"$BT/apksigner" sign --ks debug.keystore --ks-pass pass:android --out out/locprobe.apk out/aligned.apk
ls -l out/locprobe.apk
