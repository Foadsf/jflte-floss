#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Build libwrappergps.so and its test into build/. "./build.sh run STOCK" also compares it with the stock library on the phone.
set -eu
cd "$(dirname "$0")"
NDK=${NDK:-$HOME/Android/Sdk/ndk/28.2.13676358}
BIN=$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin; T=--target=aarch64-linux-android30
rm -rf build && mkdir -p build/stub build/test
FLAGS="-std=gnu11 -O2 -Wall -Wextra -Werror -fPIC -fvisibility=hidden -fstack-protector-strong -D_FORTIFY_SOURCE=2 -ffile-prefix-map=$(pwd)/= -fno-ident -D_GNU_SOURCE"
LINK="-shared -Wl,--build-id=sha1 -Wl,-z,max-page-size=4096 -Wl,-z,relro,-z,now -Wl,--no-undefined"
# Empty stand-ins for libraries that are on the phone but not in the NDK
stub() { l=$1; shift; for f in "$@"; do echo "int $f(void){return 0;}"; done | "$BIN/clang" $T -w -shared -nostdlib -fPIC -Wl,-soname,$l.so -x c - -o build/stub/$l.so; }
stub libsecril-client OpenClient_RILD CloseClient_RILD Connect_RILD Connect_RILD_Second Disconnect_RILD isConnected_RILD \
    RegisterRequestCompleteHandler RegisterUnsolicitedHandler RegisterErrorCallback InvokeOemRequestHookRaw
stub libsecnativefeature SecNativeFeature_getString
lib() { o=$1; shift; "$BIN/clang" $T $FLAGS $LINK -Wl,-soname,libwrappergps.so -o "$o" wrapper_gps.c "$@" -Lbuild/stub -lsecril-client -lsecnativefeature -llog; }
lib build/libwrappergps.so
"$BIN/llvm-strip" --strip-unneeded build/libwrappergps.so
# For the test: the library with one wrong field in each direction, which the test must notice, and the stand-in for libsecril-client
sed -e 's/memcpy(out + 0x24, in + 0xe, 2)/memcpy(out + 0x24, in + 0xe, 1)/' wrapper_gps.c >build/bad_send.c
sed -e 's/same(out, in, 0xe1, 0x126)/same(out, in, 0xe1, 0x125)/' wrapper_gps.c >build/bad_note.c
for b in bad_send bad_note; do
    ! cmp -s wrapper_gps.c build/$b.c || { echo "$b: the deliberate fault is missing"; exit 1; }
    "$BIN/clang" $T $FLAGS $LINK -Wl,-soname,libwrappergps.so -o build/test/$b.so build/$b.c -Lbuild/stub -lsecril-client -lsecnativefeature -llog
done
"$BIN/clang" $T $FLAGS -DFAKE -shared -Wl,-z,max-page-size=4096 -Wl,-soname,libsecril-client.so -o build/test/libsecril-client.so test_wrapper_gps.c
"$BIN/clang" $T -std=gnu11 -O1 -Wall -Wextra -Werror -pie -o build/test/test_wrapper_gps test_wrapper_gps.c -ldl
rm -r build/stub build/bad_*.c
ls -l build/libwrappergps.so
[ "${1:-}" = run ] || exit 0
D=/data/nativetest/vendor/wrapgps     # the linker lets only this folder use vendor libraries
adb shell "mkdir -p $D"
adb push build/libwrappergps.so $D/free.so >/dev/null; adb push "$2" $D/stock.so >/dev/null; adb push build/test/* $D/ >/dev/null
r=0; adb shell "cd $D && chmod 755 test_wrapper_gps && LD_LIBRARY_PATH=$D ./test_wrapper_gps $D/stock.so $D/free.so $D/libsecril-client.so $D/bad_send.so $D/bad_note.so" || r=$?
adb shell "rm -r $D"
exit $r
