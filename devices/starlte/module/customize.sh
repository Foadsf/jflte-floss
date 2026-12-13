# SPDX-License-Identifier: Apache-2.0
# Sourced by Magisk's module installer.
# Hide the stock /vendor files listed in hide.txt (a 0,0 character node
# hides a file).
grep -v -E '^(#|$)' "$MODPATH/hide.txt" | while read -r f; do
    mkdir -p "$MODPATH/system/vendor/$(dirname "$f")"
    mknod "$MODPATH/system/vendor/$f" c 0 0
done
ui_print "- Hiding $(grep -c -v -E '^(#|$)' "$MODPATH/hide.txt") stock files"
set_perm_recursive "$MODPATH/system/vendor" 0 0 0755 0644 u:object_r:vendor_file:s0
# The TEE daemon is started by init in the tee domain from this label.
set_perm "$MODPATH/system/vendor/bin/mcDriverDaemon" 0 2000 0755 u:object_r:tee_exec:s0
