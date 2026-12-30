#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Torch, focus, zoom and photos through Android's camera service: camcheck.sh [CAMERA]. Needs adb without root (adb unroot).
set -eu
cd "$(dirname "$0")"; S=${ANDROID_HOME:-$HOME/Android/Sdk}; J=$S/platforms/android-36/android.jar; mkdir -p build/camcheck
javac -nowarn --release 17 -cp "$J" -d build/camcheck CamCheck.java 2>&1 | grep -v '^Note' || true
"$S/build-tools/36.0.0/d8" --min-api 33 --lib "$J" --output build/camcheck.jar build/camcheck/*.class
adb push build/camcheck.jar /data/local/tmp/ >/dev/null; adb shell "CLASSPATH=/data/local/tmp/camcheck.jar app_process / CamCheck ${1:-0}"
