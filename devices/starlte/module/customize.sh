# SPDX-License-Identifier: Apache-2.0
# Sourced by Magisk's module installer.
# Stock files that nothing loads, or that a file in this module makes
# unnecessary, are hidden from /vendor (a 0,0 character node hides a file).
for f in \
    lib/hw/power.exynos9810.so \
    lib64/hw/power.exynos9810.so
do
    mkdir -p "$MODPATH/system/vendor/$(dirname "$f")"
    mknod "$MODPATH/system/vendor/$f" c 0 0
    ui_print "- Hide /vendor/$f"
done
set_perm_recursive "$MODPATH/system/vendor" 0 0 0755 0644 u:object_r:vendor_file:s0
