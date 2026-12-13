#!/usr/bin/env bash
#
# build.sh - Build the clean-room FLOSS sensors.vendor.msm8960.so for jflte.
#
# Toolchain: clang targeting armv7a-linux-androideabi30 (ARMv7-A, softfp VFP).
# Links ONLY against the link stubs {libc,libm,liblog}.so from tools/mkstubs.sh.
#
# SPDX-License-Identifier: Apache-2.0
set -euo pipefail
. "$(dirname "$0")/../env.sh"

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$SCRIPT_DIR"
SRC="$ROOT/src"
SYSROOT_LIB="$REPO/out/stubs"   # tools/mkstubs.sh
OUT="$ROOT/build"
mkdir -p "$OUT"

CLANG="${CLANG:-clang}"
CLANG_INC="$($CLANG -print-resource-dir)/include"

TARGET_FLAGS=(
    --target=armv7a-linux-androideabi30
    -march=armv7-a
    -mfpu=vfpv3-d16
    -mfloat-abi=softfp
    -fno-short-enums
)

CFLAGS=(
    -ffreestanding -nostdinc -isystem "$CLANG_INC"
    -I"$SRC"
    -O2 -Wall -Wextra -Werror -fPIC -fvisibility=hidden -std=c11
)

SO_LIBS=(
    "$SYSROOT_LIB/libc.so"
    "$SYSROOT_LIB/libm.so"
    "$SYSROOT_LIB/liblog.so"
)

SONAME="sensors.vendor.msm8960.so"
OUT_SO="$OUT/$SONAME"

echo "[build] compiling sources"
$CLANG "${TARGET_FLAGS[@]}" "${CFLAGS[@]}" -c "$SRC/sensors_jflte.c" -o "$OUT/sensors_jflte.o"
$CLANG "${TARGET_FLAGS[@]}" "${CFLAGS[@]}" -c "$SRC/floss_comp.c" -o "$OUT/floss_comp.o"

echo "[build] linking shared object (DT_NEEDED = libc.so libm.so liblog.so only)"
$CLANG "${TARGET_FLAGS[@]}" -fuse-ld=lld -nostdlib -shared \
    -Wl,-soname,"$SONAME" \
    -o "$OUT_SO" \
    "$OUT/sensors_jflte.o" "$OUT/floss_comp.o" \
    "${SO_LIBS[@]}"

echo "[build] done: $OUT_SO"
readelf -h "$OUT_SO" | head -12
echo "--- DT_NEEDED ---"
readelf -d "$OUT_SO" | grep -i 'NEEDED\|SONAME' || true
