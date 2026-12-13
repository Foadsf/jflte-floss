#!/usr/bin/env bash
# build.sh - build everything. Run extract/extract.sh first (needs your phone).
#   ./build.sh          all components except Mesa
#   ./build.sh mesa     also Mesa (long; needs meson, ninja, bison, flex, mako)
# SPDX-License-Identifier: Apache-2.0
set -euo pipefail
cd "$(dirname "$0")"
[ -f out/data/floss_acdb.bin ] && [ -f camera/include/s5k6b2yx_cal.h ] || {
    echo "calibration data missing: run extract/extract.sh first (see PROVENANCE.md)" >&2; exit 1; }
[ -d deps/kernel-jf ] || deps/fetch.sh
tools/mkstubs.sh
for d in system modem sensors camera/stubs camera radio audio/csd audio/acdb audio/aptx gpu; do
    echo "== $d"; "$d/build.sh"
done
tools/build_java.sh
[ "${1:-}" = mesa ] && gpu/mesa/build.sh
echo "done"
