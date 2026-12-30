#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Fetch the pinned public sources the starlte components build against.
# Everything lands in deps/<name>/ (ignored by git).
set -eu
cd "$(dirname "$0")"

clone() { # name url commit
    [ -d "$1/.git" ] && return 0
    git init -q "$1"
    git -C "$1" fetch -q --depth 1 "$2" "$3"
    git -C "$1" checkout -q FETCH_HEAD
}
sparse() { # name url commit path...
    n=$1; u=$2; c=$3; shift 3
    [ -d "$n/.git" ] && return 0
    git init -q "$n"
    git -C "$n" sparse-checkout set --no-cone "$@"
    git -C "$n" fetch -q --depth 1 --filter=blob:none "$u" "$c"
    git -C "$n" checkout -q FETCH_HEAD
}
file() { # name repo commit path...
    n=$1; r=$2; c=$3; shift 3
    for p in "$@"; do
        [ -f "$n/$p" ] && continue
        mkdir -p "$n/$(dirname "$p")"
        curl -fsSL -o "$n/$p" "https://raw.githubusercontent.com/$r/$c/$p"
    done
}

# Apache-2.0: Broadcom Bluetooth vendor library (LineageOS lineage-22.2)
clone libbt https://github.com/LineageOS/android_hardware_broadcom_libbt 39a0c50ccf1e31ab85730027a3ec9c7aebd304c5

# Apache-2.0: Bluetooth stack headers the vendor library includes
file bt LineageOS/android_packages_modules_Bluetooth 91f49c7bd4d27d157a6a57970cd2331dbd440a78 \
    system/hci/include/bt_vendor_lib.h system/hci/include/bt_hci_bdroid.h \
    system/hci/include/userial.h system/device/include/esco_parameters.h \
    system/stack/include/bt_types.h system/stack/include/bt_dev_class.h \
    system/internal_include/bt_target.h system/internal_include/bt_trace.h

# Apache-2.0: libcutils / libutils headers
file core LineageOS/android_system_core bcb8623207cf6e7a51876a891d8b7ad3d04fd8c2 \
    libcutils/include/cutils/properties.h libutils/include/utils/Log.h
# Apache-2.0: liblog headers (the NDK has the library but not these headers)
file logging LineageOS/android_system_logging 0a02c4d13e882ec9b67dcb2cb3b135f08656593a \
    liblog/include/log/log.h liblog/include/log/log_id.h liblog/include/log/log_main.h \
    liblog/include/log/log_radio.h liblog/include/log/log_read.h liblog/include/log/log_safetynet.h \
    liblog/include/log/log_system.h liblog/include/log/log_time.h liblog/include/log/log_event_list.h \
    liblog/include/android/log.h
# BSD-3-Clause: Trustonic Kinibi 410 TEE client library and daemon
# (LineageOS hardware/samsung_slsi-linaro/exynos, lineage-22.2)
sparse slsi-tee https://github.com/LineageOS/android_hardware_samsung_slsi-linaro_exynos \
    50f08975b7a03b49700899130f3b2e2bbfb1188b /tee/kinibi410/vendor/ClientLib/ /tee/kinibi410/vendor/Daemon/
# Apache-2.0: gatekeeper and keymaster HAL headers (LineageOS lineage-22.2)
file libhardware LineageOS/android_hardware_libhardware dacf02aee46f447338f46ad111c55d885e3446b2 \
    include_all/hardware/hardware.h include_all/hardware/gatekeeper.h include_all/hardware/hw_auth_token.h \
    include_all/hardware/keymaster2.h include_all/hardware/keymaster_common.h include_all/hardware/keymaster_defs.h
# MIT or public domain: JsonCpp 1.0.0, the version Samsung's radio code links against
file jsoncpp open-source-parsers/jsoncpp 7165f6ac4c482e68475c9e1dac086f9e12fff0d0 LICENSE \
    include/json/assertions.h include/json/autolink.h include/json/config.h include/json/features.h include/json/forwards.h \
    include/json/json.h include/json/reader.h include/json/value.h include/json/version.h include/json/writer.h \
    src/lib_json/json_batchallocator.h src/lib_json/json_tool.h src/lib_json/json_reader.cpp src/lib_json/json_value.cpp \
    src/lib_json/json_valueiterator.inl src/lib_json/json_writer.cpp
echo "deps ready"
