#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Builds out/android.hardware.gnss@2.0-impl.so and the test for the phone. Needs src/ (fetch.sh), the NDK 28 and hidl-gen.
# hidl-gen (AOSP system/tools/hidl) is the one that ../radio/hidlgen.sh builds; set HIDL_GEN for another one.
set -eu
cd "$(dirname "$0")"
NDK=${NDK:-$HOME/Android/Sdk/ndk/28.2.13676358}
HIDL_GEN=${HIDL_GEN:-../radio/build/hidl-gen}
B=$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin
T=--target=aarch64-linux-android30
S=src/system
N=android.hardware.gnss@2.0-impl.so
HAL=${HAL:-hal}
OUT=${OUT:-out/$N}
FAULT=${1:-}   # "fault": only the library, from other sources, see faults.sh
if [ -z "$FAULT" ]; then rm -rf build out; mkdir -p build/stub build/gen out/test; fi

[ -n "$FAULT" ] || for p in hidl.base@1.0 hidl.manager@1.0 hardware.gnss@1.0 hardware.gnss@1.1 hardware.gnss@2.0 \
         hardware.gnss.measurement_corrections@1.0 hardware.gnss.visibility_control@1.0; do
  "$HIDL_GEN" -p . -o build/gen -L c++-headers -r android.hardware:src/hardware/interfaces -r android.hidl:$S/libhidl/transport android.$p
done

# The phone's C++ library has its classes in std::__1, the one of the NDK in std::__ndk1.
FLAGS="$T -std=c++20 -O2 -Wall -Wextra -Werror -Wno-missing-field-initializers -Wno-unused-parameter -Wno-deprecated-declarations \
 -fPIC -fno-rtti -fno-exceptions -fvisibility=hidden -fstack-protector-strong -DANDROID -D__ndk1=__1 -fno-ident -ffile-prefix-map=$(pwd)/="
INC="-I$HAL -isystem build/gen -isystem $S/libhidl/base/include -isystem $S/libhidl/transport/include -isystem $S/libhwbinder/include
 -isystem $S/core/libutils/include -isystem $S/core/libcutils/include -isystem $S/core/liblog/include -isystem $S/core/base/include
 -isystem $S/core/libsystem/include -isystem src/hardware/libhardware/include"
LINK="$T -nostdlib++ -Wl,--build-id=sha1 -Wl,-z,max-page-size=4096 -Wl,-z,relro,-z,now -Wl,--unresolved-symbols=ignore-all -Wl,--as-needed -Lbuild/stub"

# Empty libraries with the names of those on the phone, so that the names get into the file. check.sh looks whether they have everything.
stub() { echo | "$B/clang" $T -shared -nostdlib -Wl,-soname,"$1.so" -x c - -o "build/stub/$1.so"; }
LIBS="libhidlbase libutils libhardware libc++ android.hardware.gnss@1.0 android.hardware.gnss@1.1 android.hardware.gnss@2.0
 android.hardware.gnss.measurement_corrections@1.0 android.hardware.gnss.visibility_control@1.0"
L=
for l in $LIBS; do [ -n "$FAULT" ] || stub "$l"; L="$L -l:$l.so"; done

O=
D=build/obj$FAULT
mkdir -p $D
for f in "$HAL"/*.cpp; do
  o=$D/$(basename "$f" .cpp).o
  if [ -n "$FAULT" ] && cmp -s "$f" "hal/$(basename "$f")"; then o=build/obj/$(basename "$f" .cpp).o
  else "$B/clang++" $FLAGS $INC -c "$f" -o "$o"; fi
  O="$O $o"
done
"$B/clang++" $LINK -shared -Wl,-soname,$N -Wl,--no-as-needed $O $L -llog -o "$OUT"
"$B/llvm-strip" --strip-unneeded "$OUT"
[ -z "$FAULT" ] || exit 0

if [ -f test/test.cpp ]; then
  "$B/clang++" $FLAGS $INC -c test/test.cpp -o build/test.o
  "$B/clang++" $FLAGS -fvisibility=default -Isrc/hardware/libhardware/include -isystem $S/core/libcutils/include -isystem $S/core/libsystem/include \
    -c test/fakehardware.cpp -o build/fakehardware.o
  "$B/clang++" $LINK -pie -Wl,--no-as-needed build/test.o $L -llog -ldl -o out/test/gnsstest
  "$B/clang++" $LINK -shared -Wl,-soname,libhardware.so build/fakehardware.o -o out/test/libhardware.so
fi
sha256sum out/$N
