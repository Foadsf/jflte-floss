#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Assemble the Magisk module zip from the built components.
set -eu
cd "$(dirname "$0")"
VERSION=${VERSION:-0.1}; VERSIONCODE=${VERSIONCODE:-1}
rm -rf build && mkdir -p build/m/system/vendor/lib64/hw build/m/system/vendor/lib build/m/system/vendor/bin
cp ../bluetooth/build/libbt-vendor.so build/m/system/vendor/lib64/
cp ../gatekeeper/build/gatekeeper.exynos9810.so build/m/system/vendor/lib64/hw/
cp ../tee/build/lib64/libMcClient.so build/m/system/vendor/lib64/
cp ../tee/build/lib/libMcClient.so build/m/system/vendor/lib/
cp ../tee/build/bin/mcDriverDaemon build/m/system/vendor/bin/
# Only for install-vendor.sh: tested on LineageOS 24, not in the Magisk zip.
mkdir -p build/los24 && cp -r ../helpers/build/bin ../helpers/build/lib ../helpers/build/lib64 build/los24/ && cp ../sensors/build/sensors.sensorhub.so build/los24/lib64/
mkdir -p build/los24/lib/hw && cp ../camera/build/camera.exynos9810.so build/los24/lib/hw/
cp ../sound/build/lib/lib_SoundBooster_ver900.so build/los24/lib/
cp ../gnss/build/libwrappergps.so ../fingerprint/build/libbauthtzcommon.so ../radio/build/lib64/*.so build/los24/lib64/
mkdir -p build/los24/lib64/hw && cp ../keymaster/build/keystore.mdfpp.so build/los24/lib64/hw/ && cp ../gnss-hal/out/android.hardware.gnss@2.0-impl.so build/los24/lib64/hw/
sed -e "s/@VERSION@/$VERSION/" -e "s/@VERSIONCODE@/$VERSIONCODE/" module.prop.in > build/m/module.prop
cp customize.sh hide.txt post-fs-data.sh service.sh build/m/
mkdir -p build/m/licenses && cp ../tee/NOTICE.trustonic build/m/licenses/
cp -r META-INF build/m/
# Fixed timestamps and order: the zip is reproducible.
find build/m -exec touch -h -d '2026-01-01 00:00:00 UTC' {} +
(cd build/m && find . -type f | LC_ALL=C sort | sed 's#^\./##' | TZ=UTC zip -q -X -D ../floss-starlte.zip -@)
ls -l build/floss-starlte.zip
