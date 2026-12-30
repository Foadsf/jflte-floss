#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# The library and the kernel driver share a block of memory per frame (struct camera2_shot_ext). Check that both sides agree
# on every field offset. Run after build.sh, and again whenever the kernel changes.
set -eu
cd "$(dirname "$0")"; D=$(cd ../deps/camera && pwd); NDK=${NDK:-$HOME/Android/Sdk/ndk/28.2.13676358}
CC=$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin/armv7a-linux-androideabi29-clang; T=build/layout; mkdir -p $T
sed '/^#include "/d' "$D/kernel/drivers/media/platform/exynos/fimc-is2/include/fimc-is-metadata.h" > $T/kernel.h; sed '/ExynosCameraConfig.h/d' ${1:-build/src/9xxx/fimc-is-metadata.h} > $T/library.h
for v in kernel library; do
    printf '#include <stdint.h>\n#include <stdbool.h>\n#include <stddef.h>\n#define CAPTURE_NODE_MAX 12\n#define FIMC_IS_MAX_PLANES 17\n#define EXYNOS_CAMERA_BUFFER_MAX_PLANES 17\n#include "%s.h"\nstruct camera2_shot_ext x; struct camera2_stream y; int z = sizeof x + sizeof y;\n' $v > $T/$v.c
    "$CC" -w -fsyntax-only -Xclang -fdump-record-layouts-complete $T/$v.c > $T/$v.lay
done
python3 -I layout_diff.py $T/kernel.lay $T/library.lay
