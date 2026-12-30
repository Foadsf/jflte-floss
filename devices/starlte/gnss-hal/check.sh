#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Do the phone's libraries have every function that the new library wants? Reads them from the phone.
set -eu
cd "$(dirname "$0")"
NDK=${NDK:-$HOME/Android/Sdk/ndk/28.2.13676358}
NM=$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-nm
D=$(mktemp -d "${TMPDIR:-/tmp}/gnsscheck.XXXXXX")
trap 'rm -rf "$D"' EXIT
F=out/android.hardware.gnss@2.0-impl.so
for l in libhidlbase libutils libhardware libc++ liblog android.hardware.gnss@1.0 android.hardware.gnss@1.1 android.hardware.gnss@2.0 \
         android.hardware.gnss.measurement_corrections@1.0 android.hardware.gnss.visibility_control@1.0; do
  adb pull "/vendor/lib64/$l.so" "$D/" >/dev/null 2>&1 || adb pull "/system/lib64/$l.so" "$D/" >/dev/null 2>&1 || echo "not on the phone: $l"
done
for l in libc libm libdl; do adb pull "/apex/com.android.runtime/lib64/bionic/$l.so" "$D/" >/dev/null 2>&1 || echo "not on the phone: $l"; done
"$NM" -D --defined-only "$D"/*.so | awk 'NF==3 {sub(/@.*/, "", $3); print $3}' | sort -u > "$D/have"
"$NM" -D --undefined-only $F | awk '{sub(/@.*/, "", $2); if ($1 == "U") print $2}' | sort -u > "$D/want"
echo "wanted: $(wc -l < "$D/want"), missing: $(comm -23 "$D/want" "$D/have" | wc -l)"
comm -23 "$D/want" "$D/have"
