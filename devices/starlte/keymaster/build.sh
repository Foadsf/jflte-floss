#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Build keystore.mdfpp.so and its tests for the Galaxy S9 into build/. "./build.sh run STOCK" also runs them on the phone against the stock module,
# and STOCK can be the installed file only as long as that is Samsung's.
set -eu
cd "$(dirname "$0")"
NDK=${NDK:-$HOME/Android/Sdk/ndk/28.2.13676358}
CC="$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin/clang --target=aarch64-linux-android30"
../deps/fetch.sh >/dev/null
[ -f ../tee/build/lib64/libMcClient.so ] || ../tee/build.sh
rm -rf build && mkdir -p build/host/android build/host/sys
INC="-I../gatekeeper/shim -I../deps/libhardware/include_all -I../deps/slsi-tee/tee/kinibi410/vendor/ClientLib/include"
$CC -std=gnu11 -O2 -Wall -Wextra -Werror -fPIC -fvisibility=hidden -fstack-protector-strong -D_FORTIFY_SOURCE=2 "-ffile-prefix-map=$(pwd)/=" -fno-ident $INC \
    -shared -Wl,-soname,keystore.mdfpp.so -Wl,--build-id=sha1 -Wl,-z,max-page-size=4096 -Wl,-z,relro,-z,now -Wl,--no-undefined \
    -o build/keystore.mdfpp.so keymaster_starlte.c ../tee/build/lib64/libMcClient.so -llog
"$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-strip" --strip-unneeded build/keystore.mdfpp.so
$CC -std=gnu11 -O1 -w $INC -DWIRE -rdynamic -pie -o build/test_wire test_keymaster.c -ldl
$CC -std=gnu11 -O1 -w $INC -pie -o build/test_keymaster test_keymaster.c -ldl
# For the PC: damaged answers under AddressSanitizer. Shifts are left out because Android's own header shifts into the sign bit.
cp "$NDK/toolchains/llvm/prebuilt/linux-x86_64/sysroot/usr/include/android/log.h" build/host/android/
printf '#pragma once\n#define PROP_VALUE_MAX 92\nint __system_property_get(const char *, char *);\n' >build/host/sys/system_properties.h
printf '#pragma once\n#define __INTRODUCED_IN(x)\n#define __BEGIN_DECLS\n#define __END_DECLS\n' >build/host/before.h
sed 's#^\#define TA_PATH.*#\#define TA_PATH "/bin/true"#' keymaster_starlte.c >build/host/keymaster_starlte.c; cp test_damaged.c build/host/
gcc -std=gnu11 -g -O1 -w -fsanitize=address,undefined -fno-sanitize=shift -fno-sanitize-recover=all -include build/host/before.h -Ibuild/host $INC -o build/test_damaged build/host/test_damaged.c
rm -r build/host
ls -l build/keystore.mdfpp.so
[ "${1:-}" = run ] || exit 0
./build/test_damaged
D=/data/nativetest/vendor/km; adb shell mkdir -p $D
adb push "$2" $D/stock.so >/dev/null; adb push build/keystore.mdfpp.so $D/free.so >/dev/null; adb push build/test_wire build/test_keymaster $D/ >/dev/null
adb shell "cd $D; export LD_LIBRARY_PATH=$D; ./test_wire wire stock.so free.so
for m in stock free; do ./test_keymaster make \$m.so by_\$m >make_\$m.txt; for u in stock free; do ./test_keymaster use \$u.so by_\$m >\${u}_uses_\$m.txt; done; done
for m in stock free; do cmp stock_uses_\$m.txt free_uses_\$m.txt && echo \"keys made by \$m: same results with both\"; done; grep -h WRONG *.txt; rm -r $D"
