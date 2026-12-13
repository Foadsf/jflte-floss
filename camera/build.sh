#!/usr/bin/env bash
# build.sh - build the FLOSS camera tools for jflte (armv7a, API 30) against the
# GPL kernel camera UAPI headers (deps/kernel-jf/include, CONFIG_MACH_JF variant).
# The sensor calibration headers in include/ are generated from your own phone
# by extract/extract.sh and are not part of this repository.
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")"
. ../env.sh
CC="$NDK_BIN/armv7a-linux-androideabi30-clang"
KINC="$DEPS/kernel-jf/include"
[ -f include/s5k6b2yx_cal.h ] || { echo "camera: run extract/extract.sh first (generates include/s5k6b2yx_*.h from your phone)" >&2; exit 1; }
mkdir -p build
"$CC" -O2 -Wall -Wextra -Werror -Wno-unused-parameter \
    -DCONFIG_MACH_JF -DMSM_CAMERA_BIONIC -D__user= -idirafter "$KINC" \
    -Iinclude -include stddef.h -o build/cam_probe src/cam_probe.c
"$CC" -O2 -Wall -Wextra -Werror -Wno-unused-parameter -Wno-missing-field-initializers \
    -DCONFIG_MACH_JF -DMSM_CAMERA_BIONIC -D__user= -idirafter "$KINC" \
    -Iinclude -include stddef.h -o build/cam_rdi src/cam_rdi.c src/msmcam_hw.c -lm
sha256sum build/cam_probe build/cam_rdi
"$CC" -O2 -Wall -Wextra -Werror -Wno-unused-parameter -Wno-missing-field-initializers \
    -DCONFIG_MACH_JF -DMSM_CAMERA_BIONIC -D__user= -idirafter "$KINC" \
    -Iinclude -include stddef.h -o build/cam_front src/cam_front.c src/msmcam_front.c src/floss_3a.c src/msmcam_hw.c -lm
sha256sum build/cam_front
"$CC" -O2 -Wall -Wextra -Werror -Wno-unused-parameter -Wno-missing-field-initializers \
    -DCONFIG_MACH_JF -DMSM_CAMERA_BIONIC -D__user= -idirafter "$KINC" \
    -Iinclude -include stddef.h -o build/floss_camd src/floss_camd.c src/msmcam_hw.c src/msmcam_front.c src/floss_3a.c -llog -lm
sha256sum build/floss_camd
"$CC" -O2 -Wall -Wextra -Werror -Wno-unused-parameter -Wno-missing-field-initializers -fPIC -shared \
    -fvisibility=hidden -DCONFIG_MACH_JF -DMSM_CAMERA_BIONIC -D__user= \
    -I"$DEPS/libhardware/include" -I"$DEPS/system_core/libsystem/include" \
    -I"$DEPS/system_core/libcutils/include" -I"$DEPS/system_media/camera/include" \
    -idirafter "$KINC" -Iinclude -include stddef.h -Wl,-soname,camera.msm8960.so -Wl,-z,defs \
    -o build/camera.msm8960.so src/floss_camera_hal.c src/msmcam_hw.c src/floss_3a.c src/msmcam_front.c -llog -ldl -lm
sha256sum build/camera.msm8960.so
"$CC" -O2 -Wall -Wextra -Werror -o build/runas_camera tools/runas_camera.c
