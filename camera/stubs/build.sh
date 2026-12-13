#!/usr/bin/env bash
#
# build.sh - Build the clean-room FLOSS WP4A replacements for jflte.
#
# Produces ELF32 ARM shared objects that replace the proprietary Qualcomm
# camera/calibration blobs in /system/vendor/lib/:
#   - libmmcamera_faceproc.so  (no-op; stock had TEXTREL)
#   - libvdis.so               (no-op; hard DT_NEEDED of camera HAL)
#
# Toolchain: clang targeting armv7a-linux-androideabi30 (ARMv7-A, softfp VFP).
# Links ONLY against the link stubs {libc,liblog}.so from tools/mkstubs.sh. -- never
# libcutils.so, libstdc++.so, libdl.so, or QMI/mm-camera libs.
#
# SPDX-License-Identifier: Apache-2.0
set -euo pipefail
. "$(dirname "$0")/../../env.sh"

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$SCRIPT_DIR"
SRC="$ROOT"
SYSROOT_LIB="$REPO/out/stubs"   # tools/mkstubs.sh
OUT="$ROOT/bin"
OBJ="$ROOT/obj"
mkdir -p "$OUT" "$OBJ"

CLANG="${CLANG:-clang}"
CLANG_INC="$($CLANG -print-resource-dir)/include"
READELF="${READELF:-arm-linux-gnueabihf-readelf}"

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
    -O2 -Wall -Wextra -Werror -fPIC -fno-stack-protector -fno-exceptions -std=c11
)

# Shared libraries linked against: libc.so, liblog.so (DT_NEEDED subset).
SO_LIBS=(
    "$SYSROOT_LIB/libc.so"
    "$SYSROOT_LIB/liblog.so"
)

# 2 no-op replacements for camera libraries nothing on jf needs.
LIBS=(
    libmmcamera_faceproc
    libvdis
)

for lib in "${LIBS[@]}"; do
    echo "[build] compiling $lib.c"
    $CLANG "${TARGET_FLAGS[@]}" "${CFLAGS[@]}" -c "$SRC/$lib.c" -o "$OBJ/$lib.o"

    echo "[build] linking $lib.so (ELF32 ARM shared, SONAME=$lib.so, DT_NEEDED = libc.so liblog.so)"
    $CLANG "${TARGET_FLAGS[@]}" -fuse-ld=lld -nostdlib -shared \
        -Wl,-soname,$lib.so \
        -o "$OUT/$lib.so" \
        "$OBJ/$lib.o" \
        "${SO_LIBS[@]}"
done

echo "[build] done. Shared objects in $OUT/"
for lib in "${LIBS[@]}"; do
    echo "--- $OUT/$lib.so ---"
    "$READELF" -h "$OUT/$lib.so" | grep -E 'Class:|Type:|Machine:|Flags:'
    "$READELF" -d "$OUT/$lib.so" | grep -iE 'NEEDED|SONAME'
    "$READELF" --dyn-syms "$OUT/$lib.so" \
        | awk '$4=="FUNC" {print $NF}' | sort -u
done
