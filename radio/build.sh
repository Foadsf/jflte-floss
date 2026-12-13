#!/usr/bin/env bash
# build.sh - FLOSS radio/GPS tools for jflte (armv7a, API 30).
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")"
. ../env.sh
CC="$NDK_BIN/armv7a-linux-androideabi30-clang"
CF="-O2 -g -Wall -Wextra -Werror -Wno-unused-parameter -Wno-missing-field-initializers"
mkdir -p build
"$CC" $CF -o build/qmiprobe src/qmiprobe.c src/fqmi.c
"$CC" $CF -o build/fqmuxd src/fqmuxd.c -llog
sha256sum build/fqmuxd
sha256sum build/qmiprobe
LH="$DEPS/libhardware/include"
SC="$DEPS/system_core"
"$CC" $CF -fPIC -shared -fvisibility=hidden -I"$LH" -I"$SC/libsystem/include" -I"$SC/libcutils/include" \
    -Wl,-soname,gps.msm8960.so -Wl,-z,defs -o build/gps.msm8960.so src/floss_gps.c src/fqmi.c -llog -lm
sha256sum build/gps.msm8960.so
"$CC" $CF -I"$LH" -I"$SC/libsystem/include" -I"$SC/libcutils/include" -o build/gpstest src/gpstest.c -ldl
RI="$DEPS/lineage_ril/include"
"$CC" $CF -fPIC -shared -fvisibility=hidden -I"$RI" \
    -Wl,-soname,libril-floss.so -Wl,-z,defs -o build/libril-floss.so src/floss_ril.c src/fqmi.c -llog
sha256sum build/libril-floss.so
"$CC" $CF -I"$RI" -o build/riltest src/riltest.c -ldl
