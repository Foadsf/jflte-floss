#!/bin/sh
# SPDX-License-Identifier: BSD-3-Clause
# Build the Trustonic TEE client (libMcClient.so, 32- and 64-bit) and its
# daemon (mcDriverDaemon) for the Galaxy S9 from Trustonic's Kinibi 410
# sources, ported to the S9 kernel driver's API 6.3 by kinibi410-api63.diff.
set -eu
cd "$(dirname "$0")"
NDK=${NDK:-$HOME/Android/Sdk/ndk/28.2.13676358}
TC=$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin
DEPS=../deps
[ -d $DEPS/slsi-tee/tee ] || $DEPS/fetch.sh
rm -rf build && mkdir -p build/obj
cp -r $DEPS/slsi-tee/tee/kinibi410/vendor/ClientLib $DEPS/slsi-tee/tee/kinibi410/vendor/Daemon build/
patch -s -d build -p1 < kinibi410-api63.diff

# ANDROID selects logcat logging in the sources; NDEBUG drops debug logs, as
# in the stock build. DEBUG=1 keeps them.
[ "${DEBUG:-0}" = 1 ] && NDEBUG= || NDEBUG=-DNDEBUG
COMMON="-DANDROID $NDEBUG -O2 -fPIC -Wall -Wextra -Werror -Wno-vla-cxx-extension -DLOG_ANDROID -DDYNAMIC_LOG -ffile-prefix-map=$(pwd)/= -fno-ident"
CLI="-fvisibility=hidden -DTBASE_API_LEVEL=9 -Ibuild/ClientLib/include -Ibuild/ClientLib/include/GP"
LINK="-static-libstdc++ -llog -Wl,--build-id=sha1 -Wl,-z,max-page-size=4096 -Wl,--hash-style=gnu"

for t in aarch64-linux-android30:lib64 armv7a-linux-androideabi30:lib; do
    target=${t%%:*}; out=build/${t##*:}; mkdir -p $out
    CXX="$TC/clang++ --target=$target"
    $CXX $COMMON $CLI -shared -Wl,-soname,libMcClient.so -o $out/libMcClient.so build/ClientLib/src/*.cpp $LINK
    $TC/llvm-strip --strip-unneeded $out/libMcClient.so
done

CXX="$TC/clang++ --target=aarch64-linux-android30"
clobjs=""
for s in build/ClientLib/src/*.cpp; do
    o=build/obj/cl_$(basename $s .cpp).o
    $CXX $COMMON $CLI -c $s -o $o; clobjs="$clobjs $o"
done
# A static archive, as libMcClient_static is in the Android build: only the
# objects the daemon needs are linked.
$TC/llvm-ar rcsD build/obj/libMcClient_static.a $clobjs
objs=""
for s in daemon_log Connection MobiCoreDriverDaemon SecureWorld FSD2 DebugSession \
         EndorsementInstaller PrivateRegistry RegistryServer TuiStarter; do
    o=build/obj/d_$s.o
    $CXX $COMMON -std=c++11 -Wno-type-limits -DTBASE_API_LEVEL=5 \
        -Ibuild/Daemon/include -Ibuild/ClientLib/include -Ibuild/ClientLib/include/GP \
        -c build/Daemon/src/$s.cpp -o $o; objs="$objs $o"
done
mkdir -p build/bin
$CXX -pie -o build/bin/mcDriverDaemon $objs build/obj/libMcClient_static.a $LINK
$TC/llvm-strip --strip-unneeded build/bin/mcDriverDaemon
ls -l build/bin/mcDriverDaemon build/lib*/libMcClient.so
