#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Build build/camera.exynos9810.so (32-bit, replaces camera.exynos9810, libexynoscamera3, libhfd and libcnn) and
# build/halcam. The library links against free libraries that are on the phone: connect it with adb, or put them in deps/camera/sys.
set -eu
cd "$(dirname "$0")"; ./fetch.sh
D=$(cd ../deps/camera && pwd); NDK=${NDK:-$HOME/Android/Sdk/ndk/28.2.13676358}; BIN=$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin
LIBS="libhwjpeg libexynosv4l2 libion_exynos libcsc libexynosutils libacryl libGrallocWrapper libutils libcutils libui libcamera_metadata libsync libc++"
mkdir -p "$D/sys"
for l in $LIBS; do [ -f "$D/sys/$l.so" ] || adb pull /vendor/lib/$l.so "$D/sys/" >/dev/null 2>&1 || adb pull /system/lib/$l.so "$D/sys/" >/dev/null; done

rm -rf build; mkdir -p build/src build/o build/inc/linux build/inc/hardware
cp -r "$D/slsi/exynos/libcamera3/9xxx" "$D/slsi/exynos/libcamera3/common_v2" build/src/
mkdir build/src/s9; cp -r "$D"/slsi/exynos9820/libcamera3/*.h "$D/slsi/exynos9820/libcamera3/SensorInfos" build/src/s9/
patch -s -d build/src -p1 < s9.patch
for f in videodev2.h v4l2-controls.h v4l2-common.h; do sed 's/__user//g; s/#include <linux\/compiler.h>//' "$D/kernel/include/uapi/linux/$f" > build/inc/linux/$f; done
cp "$D"/kernel/include/uapi/linux/videodev2_exynos_*.h "$D/exynos5/include/ExynosRect.h" build/inc/
for f in camera3 camera_common; do cp "$D/samsung/aidl/camera/libhardware_headers/include/hardware/$f.h" build/inc/hardware/; done   # stream layout of the phone's camera service

S=build/src; INC="-Istubs -Ibuild/inc -I$D/core/libion/kernel-headers -I$S/9xxx -I$S/9xxx/Sec -I$S/s9 -I$S/s9/SensorInfos -I$S/common_v2"
for d in Activities Buffers MCPipes Pipes2 PostProcessing SensorInfos SizeTables Tuning Tuning/include Sec Sec/PPUniPlugin Sec/Pipes2 Sec/Activities Sec/PostProcessing; do INC="$INC -I$S/common_v2/$d"; done
for d in exynos/include graphics/base/libhwjpeg/include graphics/base/libion/include graphics/base/libacryl/include core/libutils/include core/libcutils/include core/liblog/include core/libsync/include \
    core/libsystem/include core/base/include core/libion/include core/include core/libprocessgroup/include media/camera/include media/private/camera/include media/audio/include libhardware/include \
    native/libs/ui/include native/libs/ui/include_vndk native/libs/gui/include native/libs/binder/include native/libs/math/include native/libs/nativebase/include native/libs/nativewindow/include \
    native/libs/arect/include native/include native/headers/media_plugin interfaces/camera/common/1.0/default/include; do INC="$INC -I$D/$d"; done
# CAMERA_GED_FEATURE: Samsung's own switch for a build without its closed plugins
FLAGS="--target=armv7a-linux-androideabi29 -std=gnu++17 -O2 -fPIC -fno-exceptions -fno-rtti -w -Wno-reserved-user-defined-literal -Wno-c++11-narrowing -Wno-register -fno-ident -ffile-prefix-map=$(pwd)/= \
 -DANDROID -D__ndk1=__1 -D__ANDROID_VNDK__ -DCAMERA_64BIT_USAGE -DCAMERA_NEEDS_SEC_RESERVED_FIELD -DCAMERA_GED_FEATURE -DGAIA_FW_BETA -DUSE_RAW_REVERSE_PROCESSING -DUSE_HW_RAW_REVERSE_PROCESSING -DUSE_CAMERA_ESD_RESET \
 -DMAIN_CAMERA_SENSOR_NAME=SENSOR_NAME_SAK2L3 -DFRONT_CAMERA_SENSOR_NAME=SENSOR_NAME_S5K3H1 -DSECURE_CAMERA_SENSOR_NAME=SENSOR_NAME_S5K5F1 -DBACK_ROTATION=90 -DFRONT_ROTATION=270 -DSECURE_ROTATION=270"
H=$D/interfaces/camera/common/1.0/default
export BIN INC FLAGS SOURCE_DATE_EPOCH=1767225600   # the source prints its build date: keep the file reproducible
{ sed "s#^#$S/#" sources.txt; for f in CameraMetadata CameraParameters VendorTagDescriptor; do echo "$H/$f.cpp"; done; } |
    xargs -P "$(nproc)" -I{} sh -c '"$BIN/clang++" $FLAGS $INC -c "{}" -o "build/o/$(echo "{}" | tr / _).o"'
"$BIN/clang++" --target=armv7a-linux-androideabi29 -shared -nostdlib++ -Wl,-soname,camera.exynos9810.so -Wl,--build-id=sha1 -Wl,-Bsymbolic -Wl,-z,relro,-z,now -Wl,--no-undefined \
    -o build/camera.exynos9810.so build/o/*.o -L"$D/sys" $(for l in $LIBS; do echo "-l:$l.so"; done) -llog -ldl -lm
"$BIN/llvm-strip" --strip-unneeded build/camera.exynos9810.so
"$BIN/clang++" $FLAGS -U__ndk1 $INC halcam.cpp -fPIE -pie -o build/halcam -L"$D/sys" -lcamera_metadata -lsync -lnativewindow -static-libstdc++ -Wl,--unresolved-symbols=ignore-all -ldl
rm -r build/o; ls -l build/camera.exynos9810.so build/halcam
