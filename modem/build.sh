#!/usr/bin/env bash
#
# build.sh - Build the clean-room FLOSS WP3B-1 MDM9215 Sahara/EFS daemons
#            (ks, qcks, efsks) as freestanding C11 ARMv7 PIE executables.
#
# Toolchain: clang targeting armv7a-linux-androideabi30 (ARMv7-A, softfp VFP).
# Links ONLY against the link stubs {libc,liblog}.so from tools/mkstubs.sh.
#
# Outputs: PIE ELF32 ARM ET_DYN executables ks, qcks, efsks (entry _start
# via crt_bionic_arm.o -> __libc_init -> main -> _exit).
#
# SPDX-License-Identifier: Apache-2.0
set -euo pipefail
. "$(dirname "$0")/../env.sh"

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$SCRIPT_DIR"
SRC="$ROOT/src"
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
    -O2 -Wall -Wextra -Werror -fPIE -fno-stack-protector -std=c11
)

LIBS=(
    "$SYSROOT_LIB/libc.so"
    "$SYSROOT_LIB/liblog.so"
)

# Shared CRT (_start -> __libc_init shim).
echo "[build] compiling crt_bionic_arm.c"
$CLANG "${TARGET_FLAGS[@]}" "${CFLAGS[@]}" -c "$SRC/crt_bionic_arm.c" -o "$OBJ/crt_bionic_arm.o"

BINARIES="ks qcks efsks"
for bin in $BINARIES; do
    echo "[build] compiling $bin.c"
    $CLANG "${TARGET_FLAGS[@]}" "${CFLAGS[@]}" -c "$SRC/$bin.c" -o "$OBJ/$bin.o"

    echo "[build] linking $bin (PIE ELF32 ARM, DT_NEEDED = libc.so liblog.so)"
    $CLANG "${TARGET_FLAGS[@]}" -fuse-ld=lld -nostdlib -pie \
        -o "$OUT/$bin" \
        "$OBJ/crt_bionic_arm.o" "$OBJ/$bin.o" \
        "${LIBS[@]}"
done

echo "[build] done. Binaries in $OUT/"
for bin in $BINARIES; do
    echo "--- $OUT/$bin ---"
    "$READELF" -h "$OUT/$bin" | grep -E 'Class:|Type:|Machine:|Entry|Flags:'
    "$READELF" -d "$OUT/$bin" | grep -i 'NEEDED' || true
done
