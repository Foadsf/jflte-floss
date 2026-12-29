#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Install the replacements straight into /vendor, without Magisk. For LineageOS 24 builds with "Rooted debugging" on.
#   install-vendor.sh backup DIR    copy every file this changes from the phone to DIR, with checksums
#   install-vendor.sh install DIR   needs that backup; writes the free files and removes the ones in hide.txt
#   install-vendor.sh restore DIR   puts the backed-up files back
# Restart the phone afterwards. Run module/build.sh first.
set -eu
[ $# = 2 ] || { sed -n '4,7p' "$0"; exit 1; }
H=$(cd "$(dirname "$0")" && pwd); M=$H/build/m/system/vendor; mkdir -p "$2"; D=$(cd "$2" && pwd); T=/data/local/tmp/floss-vendor
NEW="bin/mcDriverDaemon lib/libMcClient.so lib64/libMcClient.so lib64/hw/gatekeeper.exynos9810.so lib64/libbt-vendor.so"
HIDE=$(grep -vE '^(#|$)' "$H/hide.txt")
adb root >/dev/null; sleep 2; adb wait-for-device; [ "$(adb shell id -u | tr -d '\r')" = 0 ] || { echo "no root shell: turn on Rooted debugging" >&2; exit 1; }
case "$(adb shell getprop ro.product.vendor.device | tr -d '\r')" in starlte) ;; *) echo "not a starlte" >&2; exit 1;; esac
# put FILE...: copy from $T to /vendor through a temporary name, with the owner, mode and label each file needs
PUT='put() { case $1 in bin/mcDriverDaemon) o=0:2000 m=755 l=tee_exec;; *) o=0:0 m=644 l=vendor_file;; esac; cp $T/$1 /vendor/$1.new && chown $o /vendor/$1.new && chmod $m /vendor/$1.new && chcon u:object_r:$l:s0 /vendor/$1.new && mv -f /vendor/$1.new /vendor/$1; }'
run() { adb shell "set -e; T=$T; $PUT; mount -o remount,rw /vendor; $1; sync; mount -o remount,ro /vendor 2>/dev/null || true"; }
check() { (cd "$1" && sha256sum $2) | sort -k2 > "$D/.want"; adb shell "cd /vendor && sha256sum $(echo $2)" | tr -d '\r' | sort -k2 > "$D/.have"; cmp "$D/.want" "$D/.have"; rm -f "$D/.want" "$D/.have"; }
case $1 in
backup)
    [ ! -e "$D/SHA256SUMS" ] || { echo "$D already holds a backup" >&2; exit 1; }
    for f in $NEW $HIDE; do mkdir -p "$D/$(dirname $f)"; adb pull "/vendor/$f" "$D/$f" >/dev/null; done
    check "$D" "$NEW $HIDE"; (cd "$D" && sha256sum $NEW $HIDE > SHA256SUMS); echo "backed up $(wc -l < "$D/SHA256SUMS") files";;
install)
    (cd "$D" && sha256sum -c --quiet SHA256SUMS) || { echo "no complete backup in $D" >&2; exit 1; }
    adb shell rm -rf $T; adb push "$M/." $T >/dev/null
    run "for f in $(echo $NEW); do put \$f; done; for f in $(echo $HIDE); do rm -f /vendor/\$f; done"; adb shell rm -rf $T
    check "$M" "$NEW"; echo "installed; restart the phone, then test a PIN on a throwaway user before you rely on your own";;
restore)
    (cd "$D" && sha256sum -c --quiet SHA256SUMS); adb shell rm -rf $T; adb push "$D/." $T >/dev/null
    run "for f in $(echo $NEW $HIDE); do put \$f; done"; adb shell rm -rf $T; check "$D" "$NEW $HIDE"; echo "stock files are back; restart the phone";;
*) sed -n '4,7p' "$0"; exit 1;;
esac
