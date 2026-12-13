#!/usr/bin/env bash
# build.sh - Mesa 26.3.2 freedreno (a3xx) for Android over the downstream KGSL
# kernel driver. Fetches Mesa (deps/fetch.sh mesa), applies mesa-kgsl-android.diff,
# adds the KGSL backend (overlay-src/), cross-builds with the NDK.
# Output: gpu/mesa/stage/{libEGL_mesa,libGLESv1_CM_mesa,libGLESv2_mesa,libgallium_dri}.so
# Needs: meson >= 1.4, ninja, python3 with mako and pyyaml, bison, flex.
# SPDX-License-Identifier: MIT
set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")"
. ../../env.sh
M="$DEPS/mesa"
[ -d "$M/.git" ] || bash "$REPO/deps/fetch.sh" mesa
if ! git -C "$M" diff --quiet; then
    git -C "$M" diff | cmp -s - mesa-kgsl-android.diff || { echo "$M has other local changes" >&2; exit 1; }
else
    git -C "$M" apply "$PWD/mesa-kgsl-android.diff"
fi
cp -r overlay-src/. "$M/src/"
# __FILE__ strings (asserts, logs) are written relative to the build dir; map
# them to a fixed "../mesa/" so the output does not depend on where DEPS is.
REL=$(python3 -c 'import os,sys;print(os.path.relpath(sys.argv[1],sys.argv[2]))' "$M" "$PWD/out")/
PM="-fmacro-prefix-map=$REL=../mesa/"
cat > cross.ini <<INI
[binaries]
ar = '$NDK_BIN/llvm-ar'
c = ['$NDK_BIN/armv7a-linux-androideabi30-clang']
cpp = ['$NDK_BIN/armv7a-linux-androideabi30-clang++', '-fno-exceptions', '-fno-unwind-tables', '-fno-asynchronous-unwind-tables', '--start-no-unused-arguments', '-static-libstdc++', '--end-no-unused-arguments']
c_ld = 'lld'
cpp_ld = 'lld'
strip = '$NDK_BIN/llvm-strip'
pkg-config = '/bin/false'
[built-in options]
c_args = ['$PM']
cpp_args = ['$PM']
[host_machine]
system = 'android'
cpu_family = 'arm'
cpu = 'armv7'
endian = 'little'
INI
[ -d out ] || meson setup out "$M" --cross-file="$PWD/cross.ini" \
    -Dbuildtype=release -Dplatforms=android -Dplatform-sdk-version=30 -Dandroid-stub=true \
    -Dandroid-libbacktrace=disabled -Dgallium-drivers=freedreno -Dvulkan-drivers= \
    -Dfreedreno-kmds=msm,kgsl -Degl=enabled -Dgles1=enabled -Dgles2=enabled -Dglx=disabled \
    -Dgbm=disabled -Dllvm=disabled -Dzstd=disabled -Dxmlconfig=disabled -Dvalgrind=disabled \
    -Dlibunwind=disabled -Dperfetto=false -Dallow-fallback-for=libdrm \
    -Dlibdrm:default_library=static -Dtools= -Degl-lib-suffix=_mesa -Dgles-lib-suffix=_mesa
ninja -C out
mkdir -p stage
for f in $(find out/src -name 'libEGL_mesa.so' -o -name 'libGLESv1_CM_mesa.so' -o -name 'libGLESv2_mesa.so' -o -name 'libgallium_dri.so' | grep -v '\.p/'); do
    "$NDK_BIN/llvm-strip" -o "stage/$(basename "$f")" "$f"
done
sha256sum stage/*.so
