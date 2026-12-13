#!/usr/bin/env bash
# build.sh - FLOSS libcsd-client (QMI CSD client) for jflte, armv7a API 30.
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")"
. ../../env.sh
CC="$NDK_BIN/armv7a-linux-androideabi30-clang"
CF="-O2 -g -Wall -Wextra -Werror -Wno-unused-parameter -Wno-missing-field-initializers -I../../radio/src"
mkdir -p build
"$CC" $CF -fPIC -shared -fvisibility=hidden -Wl,-soname,libcsd-client.so -Wl,-z,defs \
    -o build/libcsd-client.so src/csd_client.c ../../radio/src/fqmi.c -llog -lm
"$CC" $CF -o build/csdtest src/csdtest.c -ldl
sha256sum build/libcsd-client.so build/csdtest | cut -c1-16,65-
