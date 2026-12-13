#!/usr/bin/env bash
# fetch.sh - public source dependencies, pinned to the commits this was built
# and tested against. Only headers are needed (sparse checkouts), except Mesa.
# SPDX-License-Identifier: Apache-2.0
set -euo pipefail
cd "$(dirname "$0")"
get() {  # dir url commit sparse-paths...
    local d=$1 url=$2 rev=$3; shift 3
    if [ ! -d "$d/.git" ]; then
        git init -q "$d"; git -C "$d" remote add origin "$url"
        git -C "$d" sparse-checkout set --no-cone "$@"
    fi
    git -C "$d" fetch -q --depth 1 --filter=blob:none origin "$rev"
    git -C "$d" checkout -q --detach FETCH_HEAD
    [ "$(git -C "$d" rev-parse HEAD)" = "$rev" ] || { echo "$d: not at $rev" >&2; exit 1; }
    echo "$d @ ${rev:0:12}"
}
# GPL-2.0 kernel UAPI headers (camera, ION, KGSL, audio) of the jf kernel
get kernel-jf     https://github.com/LineageOS/android_kernel_samsung_jf.git 5db762d02710cb2661ea3bb0cd004855212f8138 /include/
# Apache-2.0 Android HAL headers
get libhardware   https://github.com/LineageOS/android_hardware_libhardware.git 90e3ce2014c258736729a8da929f76d50dc19255 /include/
get system_core   https://github.com/LineageOS/android_system_core.git 92420679ffbd50b79d76525085b21278f8497037 /libcutils/include/ /libsystem/include/
get system_media  https://github.com/LineageOS/android_system_media.git b432f63fcbf6fecb43631ac8ef0454fa770182a4 /camera/include/
get lineage_ril   https://github.com/LineageOS/android_hardware_ril.git f9587934e6d3b6219ff1d5c0dd914ff65b916e6d /include/
# MIT Mesa 26.3.2 (gpu/mesa/build.sh applies the KGSL patches on top)
if [ "${1:-}" = mesa ] || [ "${1:-}" = all ]; then
    [ -d mesa/.git ] || git clone -q --depth 1 --branch mesa-26.3.2 https://gitlab.freedesktop.org/mesa/mesa.git mesa
    [ "$(git -C mesa rev-parse HEAD)" = 959338a325b2ef29977b68cd67fd34df39a97093 ] || { echo "mesa: unexpected commit" >&2; exit 1; }
    echo "mesa @ mesa-26.3.2"
fi
