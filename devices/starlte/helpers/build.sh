#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Build the free helper libraries for the Galaxy S9 into build/lib64 and build/lib, and test_helpers (see there).
set -eu
cd "$(dirname "$0")"
NDK=${NDK:-$HOME/Android/Sdk/ndk/28.2.13676358}
BIN=$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin; J=../deps/jsoncpp
../deps/fetch.sh >/dev/null
rm -rf build && mkdir -p build/lib/hw build/lib64/hw build/stub/lib build/stub/lib64
FLAGS="-O2 -Wall -Wextra -Werror -fPIC -fvisibility=hidden -fstack-protector-strong -D_FORTIFY_SOURCE=2 -ffile-prefix-map=$(pwd)/= -fno-ident -D_GNU_SOURCE"
LINK="-shared -Wl,--build-id=sha1 -Wl,-z,max-page-size=4096 -Wl,-z,relro,-z,now -Wl,--no-undefined"

for d in lib64 lib; do
    case $d in lib64) T=--target=aarch64-linux-android30;; lib) T=--target=armv7a-linux-androideabi30;; esac
    # Empty stand-ins for libraries that are on the phone but not in the NDK
    stub() { echo "$2" | "$BIN/clang" $T -w -shared -nostdlib -fPIC -Wl,-soname,$1.so -x c - -o build/stub/$d/$1.so; }
    stub libcutils 'int socket_local_client(void){return 0;}'
    stub libhardware_legacy 'int acquire_wake_lock(void){return 0;} int release_wake_lock(void){return 0;}'
    stub libGLES_mali 'int vkAcquireImageANDROID(void){return 0;}'
    stub libc++ ''
    stub libshim_sensorndkbridge 'int ALooper_forCamera(void){return 0;} int ALooper_release_forCamera(void){return 0;} int ALooper_pollOnce_camera(void){return 0;}'
    stub libsensorndkbridge "$(for f in ALooper_wake ASensorEventQueue_disableSensor ASensorEventQueue_getEvents ASensorEventQueue_registerSensor ASensorManager_createEventQueue ASensorManager_destroyEventQueue ASensorManager_getDefaultSensor ASensorManager_getInstanceForPackage; do echo "int $f(void){return 0;}"; done)"
    c() { o=$1; s=$2; shift 2; "$BIN/clang" $T -std=gnu11 $FLAGS $LINK -Wl,-soname,$(basename $o) -o build/$d/$o $s "$@" -Lbuild/stub/$d; }
    cxx() { o=$1; shift; "$BIN/clang++" $T -std=c++17 $FLAGS -fno-exceptions -fno-rtti $LINK -nostdlib++ -Wl,-soname,$o -o build/$d/$o "$@" -Lbuild/stub/$d; }
    cxx libsecnativefeature.so radio_features.cpp -DNATIVE
    c libsecril-client.so radio_client.c -llog -lcutils -lhardware_legacy
    c hw/vulkan.mali.so vulkan.c -Wl,-z,lazy -lGLES_mali
    if [ $d = lib ]; then   # the camera service is 32-bit
        cxx libuniplugin.so camera_helpers.cpp -DPLUGIN -llog
        cxx libuniapi.so camera_helpers.cpp -DMARKER
        cxx libsensorlistener.so camera_sensors.cpp -llog -lshim_sensorndkbridge -lsensorndkbridge
        continue
    fi
    cxx libfloatingfeature.so radio_features.cpp -DFLOATING
    cxx libengmode_client.so radio_features.cpp -DENGMODE -DENGMODE_NO_SERVICE=0xd0270010u
    cxx libvkmanager_vendor.so radio_features.cpp -DVAULT
    # Two small daemons. Their libraries are only on the phone, so nothing checks the names at link time.
    mkdir -p build/bin/hw
    P="$T -fPIE -pie -Wl,--build-id=sha1 -Wl,-z,max-page-size=4096 -Wl,-z,relro,-z,now -Wl,--unresolved-symbols=ignore-all -Wl,--no-as-needed"
    for l in libril libhidlbase libutils android.hardware.gnss@2.0; do stub $l ''; done
    "$BIN/clang" $P -std=gnu11 $FLAGS -o build/bin/hw/rild radio_daemon.c -Lbuild/stub/$d -l:libril.so -lcutils -llog
    "$BIN/clang++" $P -std=c++17 $FLAGS -fno-exceptions -fno-rtti -D__ndk1=__1 -nostdlib++ -o build/bin/hw/vendor.samsung.hardware.gnss@2.0-service gnss_service.cpp \
        -Lbuild/stub/$d -l:android.hardware.gnss@2.0.so -l:libhidlbase.so -l:libutils.so -l:libc++.so -llog
    # The radio code takes JsonCpp 1.0.0 from this library. __ndk1=__1: the platform's name for the C++ library's
    # namespace, so that std::string arguments match; the functions themselves come from the phone's libc++.so.
    for s in reader value writer; do "$BIN/clang++" $T -std=c++11 -O2 -w -fPIC -fno-rtti -fno-exceptions -DJSON_USE_EXCEPTION=0 -D__ndk1=__1 \
        "-ffile-prefix-map=$(cd $J && pwd)/=" -fno-ident -I$J/include -c $J/src/lib_json/json_$s.cpp -o build/json_$s.o; done
    "$BIN/clang++" $T -std=c++17 $FLAGS -fno-exceptions -fno-rtti -DCARRIER -shared -Wl,--build-id=sha1 -Wl,-z,max-page-size=4096 -Wl,-z,relro,-z,now \
        -Wl,--unresolved-symbols=ignore-all -nostdlib++ -Wl,-soname,libsemnativecarrierfeature.so -o build/$d/libsemnativecarrierfeature.so \
        radio_features.cpp build/json_reader.o build/json_value.o build/json_writer.o -Lbuild/stub/$d -Wl,--no-as-needed -l:libc++.so
    for t in egis:libegis_fp_normal_sensor_test gdx:libgf_in_system_lib qbt:libqfp_sensortest syna:libsynaFpSensorTestNwd; do
        c ${t#*:}.so fingerprint_test.c -DTEST_NAME=${t%:*}FpSensorTest -llog; done
done
"$BIN/llvm-strip" --strip-unneeded build/lib/*.so build/lib/hw/*.so build/lib64/*.so build/lib64/hw/*.so build/bin/hw/*
# test_json takes the C++ library from the phone as well
"$BIN/clang++" --target=aarch64-linux-android30 -std=c++17 -O1 -w -fno-rtti -D__ndk1=__1 -I$J/include -pie -nostdlib++ -Wl,--unresolved-symbols=ignore-all \
    -o build/test_json test_json.cpp -Lbuild/stub/lib64 -Lbuild/lib64 -Wl,--no-as-needed -l:libsemnativecarrierfeature.so -l:libc++.so
rm -r build/stub build/*.o
"$BIN/clang" --target=aarch64-linux-android30 -std=gnu11 -O1 -Wall -Wextra -Werror -rdynamic -pie -o build/test_helpers64 test_helpers.c -ldl
"$BIN/clang" --target=armv7a-linux-androideabi30 -std=gnu11 -O1 -Wall -Wextra -Werror -Wno-unused-function -rdynamic -pie -o build/test_helpers32 test_helpers.c -ldl
"$BIN/clang" --target=armv7a-linux-androideabi30 -std=gnu11 -O1 -Wall -Wextra -Werror -pie -o build/test_camera test_camera.c -ldl -lm
ls -l build/lib64 build/lib
