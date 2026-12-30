#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# With the argument "swapped" also build/swapped: the bridge with two methods in the wrong order, to see that compare.py and the test notice it.
# Generate the C++ code from hal/ with Android's hidl-gen and build both libraries into build/lib64, and the test program build/test_hidlradio.
set -eu
cd "$(dirname "$0")"
NDK=${NDK:-$HOME/Android/Sdk/ndk/28.2.13676358}
BIN=$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin
./fetch.sh
if [ "${1:-}" = swapped ]; then   # a copy of this folder with other .hal files
    rm -rf build/swapped build/names.swapped build/copy; mkdir -p build/copy/build
    cp -r build.sh fetch.sh hidlgen.sh hashes.txt hal build/copy; ln -s "$PWD/src" build/copy/src; cp build/hidl-gen build/copy/build
    f=build/copy/hal/radio/bridge/2.0/ISehBridgeIndication.hal
    awk '/openFd/ { held = $0; next } { print } /execute/ { print held }' hal/radio/bridge/2.0/ISehBridgeIndication.hal >$f
    (cd build/copy && ./build.sh >/dev/null)
    mv build/copy/build/lib64 build/swapped; mv build/copy/build/names build/names.swapped; rm -r build/copy
    exit
fi
[ -x build/hidl-gen ] || ./hidlgen.sh
S=src/system; GEN=build/gen
rm -rf $GEN build/obj build/stub build/lib64 build/names; mkdir -p $GEN build/obj build/stub build/lib64 build/names
gen() { l=$1; shift; build/hidl-gen -p . -o $GEN -L "$l" -r vendor.samsung.hardware:hal -r android.hardware:src/hardware/interfaces -r android.hidl:$S/libhidl/transport "$@"; }
for p in android.hidl.base@1.0 android.hidl.manager@1.0 android.hardware.radio@1.0; do gen c++-headers $p; done
for l in channel bridge; do
    p=vendor.samsung.hardware.radio.$l@2.0
    gen c++-headers $p; gen c++-sources $p
done
# hidl-gen writes zeros as the hash of an interface that is not listed as frozen. Put the hash of the original interface file there.
grep -v '^#' hashes.txt | while read -r hash name; do
    v=${name#*@}; f=$GEN/vendor/samsung/hardware/radio/$(echo ${name%@*} | sed 's/.*\.//')/${v%::*}/${name##*::I}All.cpp
    bytes=$(echo $hash | sed 's/../0x& /g' | xargs printf '%d,')
    sed -i -E "s/\{(0,){31}0\} \/\* 0{64} \*\//{${bytes%,}} \/* $hash *\//" $f
    [ "$(grep -cF "{${bytes%,}} /* $hash */" $f)" = 1 ] || { echo "hash of $name not set" >&2; exit 1; }
done

T=--target=aarch64-linux-android30
# __ndk1=__1: the platform's name for the namespace of the C++ library. The library itself is the phone's.
FLAGS="-std=c++17 -O2 -Wall -Werror -Wno-inconsistent-missing-override -fPIC -fno-rtti -fno-exceptions -fvisibility-inlines-hidden -fstack-protector-strong -DANDROID -D__ndk1=__1 -fno-ident -ffile-prefix-map=$(pwd)/="
INC="-I$GEN -I$S/libhidl/base/include -I$S/libhidl/transport/include -I$S/libhwbinder/include -I$S/core/libutils/include -I$S/core/libcutils/include -I$S/core/liblog/include -I$S/core/base/include -I$S/core/libsystem/include"
LINK="$T -nostdlib++ -Wl,--build-id=sha1 -Wl,-z,max-page-size=4096 -Wl,-z,relro,-z,now -Wl,--unresolved-symbols=ignore-all -Wl,--no-as-needed -Lbuild/stub"
# Empty stand-ins for libraries that are on the phone but not in the NDK. compare.py checks every name against the phone's files.
for l in libhidlbase libutils libcutils libc++ android.hardware.radio@1.0; do
    echo | "$BIN/clang" $T -shared -nostdlib -Wl,-soname,$l.so -x c - -o build/stub/$l.so
done
DEPS="-l:libhidlbase.so -llog -l:libutils.so -l:libcutils.so -l:libc++.so -lm"
for l in channel bridge; do
    n=vendor.samsung.hardware.radio.$l@2.0; o=
    for f in $GEN/vendor/samsung/hardware/radio/$l/2.0/*.cpp; do
        "$BIN/clang++" $T $FLAGS $INC -c $f -o build/obj/$(basename $f .cpp).o; o="$o build/obj/$(basename $f .cpp).o"
    done
    d=$DEPS; [ $l = channel ] || d="-l:android.hardware.radio@1.0.so $d"
    "$BIN/clang++" $LINK -shared -Wl,-soname,$n.so -o build/lib64/$n.so $o $d
done
cp build/lib64/*.so build/names/   # with the names of hidden functions, for compare.py
"$BIN/llvm-strip" --strip-unneeded build/lib64/*.so
[ ! -f test_hidlradio.cpp ] || "$BIN/clang++" $T $FLAGS -Wno-deprecated-declarations $INC -fPIE -c test_hidlradio.cpp -o build/obj/test.o
[ ! -f test_hidlradio.cpp ] || "$BIN/clang++" $LINK -pie -o build/test_hidlradio build/obj/test.o -Lbuild/lib64 -l:vendor.samsung.hardware.radio.channel@2.0.so -l:vendor.samsung.hardware.radio.bridge@2.0.so $DEPS
rm -r build/stub build/obj
ls -l build/lib64
