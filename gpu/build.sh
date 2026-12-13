#!/usr/bin/env bash
# build.sh - FLOSS libC2D2 (CPU colour conversion for the OMX video codecs) and
# the GPU/video test programs. Mesa itself: mesa/build.sh.
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")"
. ../env.sh
CC="$NDK_BIN/armv7a-linux-androideabi30-clang"
mkdir -p build
"$CC" -O2 -Wall -Wextra -fPIC -shared -fvisibility=hidden -mfpu=neon -Wl,-soname,libC2D2.so \
    -Wl,--no-undefined -o build/libC2D2.so c2d/c2d_floss.c -llog
"$NDK_BIN/llvm-strip" build/libC2D2.so
"$CC" -O2 -o build/c2dtest c2d/test/c2dtest.c -ldl
"$CC" -O2 -Wall -o build/egltest src/egltest.c -lEGL -lGLESv2
"$CC" -O2 -Wall -o build/yuvtest src/yuvtest.c -lEGL -lGLESv2 -lnativewindow
"$CC" -O2 -Wall -o build/vdectest src/vdectest.c -lmediandk
"$CC" -O2 -mfpu=neon -o build/ionbw src/ionbw.c
"$CC" -O2 -Wall -o build/tinyhttpd src/tinyhttpd.c
sha256sum build/libC2D2.so
