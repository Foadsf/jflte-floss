#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Build libbt-vendor.so for the Galaxy S9 (BCM4361B2) from LineageOS libbt
# plus libbt-starlte.diff, with the Android NDK.
set -eu
cd "$(dirname "$0")"
NDK=${NDK:-$HOME/Android/Sdk/ndk/28.2.13676358}
CC="$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin/clang --target=aarch64-linux-android30"
DEPS=../deps
[ -d $DEPS/libbt ] || $DEPS/fetch.sh
rm -rf build && mkdir -p build/src build/gen build/stub
cp -r $DEPS/libbt/src $DEPS/libbt/include build/src/
patch -s -d build/src -p1 < libbt-starlte.diff
bash $DEPS/libbt/gen-buildcfg.sh vnd_starlte.txt build/gen/vnd_buildcfg.h
sed -i '1s/ on .*\*\// *\//' build/gen/vnd_buildcfg.h   # no build date: reproducible

# libcutils is not in the NDK: link against a stub with the two symbols used.
cat > build/stub/cutils.c <<'C'
int property_get(const char *k, char *v, const char *d) { return 0; }
int property_set(const char *k, const char *v) { return 0; }
C
$CC -shared -fPIC -Wl,-soname,libcutils.so -o build/stub/libcutils.so build/stub/cutils.c

BT=$DEPS/bt/system
$CC -shared -fPIC -O2 -Wall -Werror -Wno-switch -Wno-unused-function \
    -Wno-unused-parameter -Wno-unused-variable -Wno-unused-but-set-variable -Wno-#pragma-messages \
    -DHAS_NO_BDROID_BUILDCFG -ffile-prefix-map="$(pwd)/"= \
    -Ibuild/gen -Ibuild/src/include -I$BT -I$BT/device/include -I$BT/hci/include \
    -I$BT/include -I$BT/stack/include -I$BT/internal_include \
    -I$DEPS/core/libcutils/include -I$DEPS/core/libutils/include -I$DEPS/logging/liblog/include \
    -Wl,-soname,libbt-vendor.so -Wl,--build-id=sha1 -Wl,-z,max-page-size=4096 \
    -o build/libbt-vendor.so build/src/src/*.c \
    -Lbuild/stub -lcutils -llog
"$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-strip" --strip-unneeded build/libbt-vendor.so
ls -l build/libbt-vendor.so
