#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Build the FLOSS libacdbloader and its test tool (NDK, armv7a API 30).
set -e
cd "$(dirname "$0")"
. ../../env.sh
CC="$NDK_BIN/armv7a-linux-androideabi30-clang"
mkdir -p build
CF="-O2 -g -Wall -Wextra -Werror -fstack-protector-strong -D_FORTIFY_SOURCE=2"
$CC $CF -fPIC -shared -fvisibility=hidden -Wl,-soname,libacdbloader.so -Wl,-z,defs \
    -o build/libacdbloader.so src/acdb_loader.c -llog
[ -f src/acdbtest.c ] && $CC $CF -o build/acdbtest src/acdbtest.c -ldl
sha256sum build/libacdbloader.so | cut -c1-16
