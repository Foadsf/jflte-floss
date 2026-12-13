#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Assemble the Magisk module zip from the built components.
set -eu
cd "$(dirname "$0")"
VERSION=${VERSION:-0.1}; VERSIONCODE=${VERSIONCODE:-1}
rm -rf build && mkdir -p build/m/system/vendor/lib64
cp ../bluetooth/build/libbt-vendor.so build/m/system/vendor/lib64/
sed -e "s/@VERSION@/$VERSION/" -e "s/@VERSIONCODE@/$VERSIONCODE/" module.prop.in > build/m/module.prop
cp customize.sh hide.txt build/m/
cp -r META-INF build/m/
# Fixed timestamps and order: the zip is reproducible.
find build/m -exec touch -h -d '2026-01-01 00:00:00 UTC' {} +
(cd build/m && find . -type f | LC_ALL=C sort | sed 's#^\./##' | TZ=UTC zip -q -X -D ../floss-starlte.zip -@)
ls -l build/floss-starlte.zip
