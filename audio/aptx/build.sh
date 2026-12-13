#!/usr/bin/env bash
# build.sh - build the FLOSS libaptX_encoder.so / libaptXHD_encoder.so for jflte
# (armv7a, API 30) and their device test programs, using the Android NDK.
# SPDX-License-Identifier: GPL-3.0-or-later
set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")"
. ../../env.sh
CC="$NDK_BIN/armv7a-linux-androideabi30-clang"
mkdir -p build
for lib in aptX:aptxbtenc aptXHD:aptxhdbtenc; do
    name="lib${lib%%:*}_encoder.so"; src="src/${lib##*:}.c"
    "$CC" -O2 -Wall -Werror -shared -fPIC -fvisibility=hidden -Isrc \
        -Wl,-soname,"$name" -o "build/$name" "$src"
done
"$CC" -O2 -Isrc -o build/roundtrip_arm tests/roundtrip.c src/openaptx.c -ldl -lm
"$CC" -O2 -Isrc -o build/roundtrip_hd_arm tests/roundtrip_hd.c src/openaptx.c -ldl -lm
sha256sum build/libaptX_encoder.so build/libaptXHD_encoder.so
