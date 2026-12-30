#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Fetch the pinned public sources of the camera library into deps/camera (ignored by git, about 150 MB)
set -eu
cd "$(dirname "$0")/.."; mkdir -p deps/camera; cd deps/camera
sparse() { # name url commit path...
    n=$1; u=https://github.com/$2; c=$3; shift 3
    [ -f "$n/.fetched" ] && return 0
    [ -d "$n/.git" ] || git init -q "$n"
    git -C "$n" sparse-checkout set --no-cone "$@"
    git -C "$n" fetch -q --depth 1 --filter=blob:none "$u" "$c"
    git -C "$n" checkout -q FETCH_HEAD && touch "$n/.fetched"
}
# Apache-2.0: Samsung's camera source for the 9xxx family (no prebuilt plugins)
sparse slsi Cyderxxv/hardware_samsung_slsi f6c7058e260f2e190a0b639d33ef6263f074c011 \
    /exynos/libcamera3/9xxx/ /exynos/libcamera3/common_v2/ '!/exynos/libcamera3/common_v2/PlugIn/' '/exynos9820/libcamera3/*.h' /exynos9820/libcamera3/SensorInfos/ &
# GPL-2.0 (Linux-syscall-note): interface headers of the kernel the phone runs
sparse kernel ExyHyperBrick/android_kernel_samsung_exynos9810 d9fdb08e2ec6c8ac1ef7f617da00dfdd9de25ea8 \
    /include/uapi/linux/videodev2.h /include/uapi/linux/v4l2-controls.h /include/uapi/linux/v4l2-common.h \
    /include/uapi/linux/videodev2_exynos_camera.h /include/uapi/linux/videodev2_exynos_media.h \
    /drivers/media/platform/exynos/fimc-is2/include/fimc-is-metadata.h &
# Apache-2.0: headers of the Exynos helper libraries
sparse exynos ExyHyperBrick/android_hardware_samsung_slsi-linaro_exynos ab48fc5ba935eff13b856c0a75d09c74046be6a6 /include/ &
sparse graphics ExyHyperBrick/android_hardware_samsung_slsi-linaro_graphics c7361ca484db2da8e2616a18c439509f0cd7c13c /base/libhwjpeg/include/ /base/libion/include/ /base/libacryl/include/ &
sparse exynos5 LineageOS/android_hardware_samsung_slsi_exynos5 491b09afe341b9ed33d2489608c8d3c570c179ce /include/ExynosRect.h &
sparse samsung LineageOS/android_hardware_samsung 5cd28471d66dc3620a37ff71ec8348dd2cadf94a /aidl/camera/libhardware_headers/ &
# Apache-2.0: Android 10 headers and the small camera helper
sparse core aosp-mirror/platform_system_core 5aa0e4241029c80617a8e98b07f7f48ab6b3a3d7 /include/ /base/include/ /libutils/include/ /libcutils/include/ \
    /liblog/include/ /libsync/include/ /libsystem/include/ /libion/include/ /libion/kernel-headers/ /libprocessgroup/include/ &
sparse native LineageOS/android_frameworks_native cff66a74a4940821634fa4a07b3e6da550a41076 /include/ /headers/ /libs/ui/include/ /libs/ui/include_vndk/ \
    /libs/gui/include/ /libs/binder/include/ /libs/math/include/ /libs/nativebase/include/ /libs/nativewindow/include/ /libs/arect/include/ &
sparse media LineageOS/android_system_media 662835bf9c7e7c548ffcb7b60a212b38b66527bb /camera/include/ /private/camera/include/ /audio/include/ &
sparse interfaces LineageOS/android_hardware_interfaces 02951860e9c95f19384fa07522925537d8c17a18 /camera/common/1.0/default/ &
sparse libhardware aosp-mirror/platform_hardware_libhardware 9c3fea3ac451821a47437eb53790d0297143c45a /include/ &
wait
for d in slsi kernel exynos graphics exynos5 samsung core native media interfaces libhardware; do [ -f $d/.fetched ] || { echo "could not fetch $d" >&2; exit 1; }; done
echo "camera sources ready"
