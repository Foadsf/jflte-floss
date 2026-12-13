#!/usr/bin/env bash
# extract.sh - generate the device-specific calibration data from YOUR phone's
# stock vendor libraries. This project does not distribute that data.
#
#   extract/extract.sh                 # pull over adb from a jfltexx phone that
#                                      # still has the stock /vendor libraries
#   extract/extract.sh /path/to/vendor # or read them from a vendor directory
#                                      # (e.g. an extracted LineageOS vendor tree)
#
# Reads two libraries as data (no code from them is run):
#   lib/libaudcal.so                       -> out/data/floss_acdb.bin  (audio calibration)
#   lib/libchromatix_s5k6b2yx_preview.so   -> camera/include/s5k6b2yx_{tables,cal}.h
# Run it before purging the stock files from the phone, or keep a copy.
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail
REPO="$(cd "$(dirname "$0")/.." && pwd)"
IN="$REPO/out/stock"; mkdir -p "$IN" "$REPO/out/data" "$REPO/camera/include"
LIBS="libaudcal.so libchromatix_s5k6b2yx_preview.so"
for l in $LIBS; do
    if [ $# -ge 1 ]; then
        cp "$1/lib/$l" "$IN/$l"
    else
        adb pull "/vendor/lib/$l" "$IN/$l" >/dev/null
    fi
done
python3 "$REPO/audio/acdb/tools/acdb_extract.py" "$IN/libaudcal.so" "$REPO/out/data/floss_acdb.bin"
python3 "$REPO/camera/tools/gen_cal.py" "$IN/libchromatix_s5k6b2yx_preview.so" "$REPO/camera/include"
echo "generated: out/data/floss_acdb.bin, camera/include/s5k6b2yx_tables.h, camera/include/s5k6b2yx_cal.h"
echo "out/stock/ holds the copied vendor libraries; keep them private."
