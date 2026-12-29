#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Build gatekeeper.exynos9810.so and its test for the Galaxy S9.
# Needs tee/build.sh first (it links the free libMcClient.so).
set -eu
cd "$(dirname "$0")"
NDK=${NDK:-$HOME/Android/Sdk/ndk/28.2.13676358}
CC="$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin/clang --target=aarch64-linux-android30"
STRIP=$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-strip
MC=../deps/slsi-tee/tee/kinibi410/vendor/ClientLib/include
../deps/fetch.sh >/dev/null
[ -f ../tee/build/lib64/libMcClient.so ] || ../tee/build.sh
rm -rf build && mkdir -p build
FLAGS="-std=gnu11 -O2 -Wall -Wextra -Werror -fPIC -fvisibility=hidden -fstack-protector-strong -D_FORTIFY_SOURCE=2 -ffile-prefix-map=$(pwd)/= -fno-ident -Ishim -I../deps/libhardware/include_all"
$CC $FLAGS -I$MC -shared -Wl,-soname,gatekeeper.exynos9810.so -Wl,--build-id=sha1 -Wl,-z,max-page-size=4096 \
    -Wl,-z,relro,-z,now -Wl,--no-undefined -o build/gatekeeper.exynos9810.so gatekeeper_starlte.c \
    ../tee/build/lib64/libMcClient.so -llog
for t in test_gatekeeper test_reboot; do $CC $FLAGS -pie -o build/$t $t.c -ldl; done
$STRIP --strip-unneeded build/gatekeeper.exynos9810.so
ls -l build
