#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Get the pinned AOSP sources that build.sh needs into src/: the published default GNSS implementation and its .hal files
# (Android 11, tag android-11.0.0_r48; the code is the same as in Android 10), the legacy gps.h, and the HIDL headers.
set -eu
cd "$(dirname "$0")"
get() { # repository commit paths...
    d=src/$1; r=$1; c=$2; shift 2
    [ "$(git -C $d rev-parse HEAD 2>/dev/null)" = "$c" ] && return
    rm -rf $d && mkdir -p $d
    git -C $d init -q
    git -C $d remote add origin https://android.googlesource.com/platform/$r
    git -C $d config core.sparseCheckout true
    for p in "$@"; do echo "/$p"; done > $d/.git/info/sparse-checkout
    git -C $d fetch -q --depth 1 --filter=blob:none origin $c
    git -C $d checkout -q FETCH_HEAD
}
get hardware/interfaces e7cb492bb835010b3d35496676200250b3b4697e current.txt gnss
get hardware/libhardware 1ff69d7299fc441d03b77df5134f3e9bdae50622 include
get system/libhidl 1c7444ced3dcec38b8d59a1553c679b7dcf71aa4 base transport libhidlmemory
get system/libhwbinder d7614beb884779655e043db0daa58981b483d084 include
get system/core 348efca472d810d3152568913da41a081893a4e3 base liblog libutils/include libcutils/include libsystem/include libprocessgroup/include
