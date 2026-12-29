#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Install the replacements straight into /vendor, without Magisk. For LineageOS 24 builds with "Rooted debugging" on.
#   install-vendor.sh backup DIR    copy every file this changes from the phone to DIR, with checksums
#   install-vendor.sh install DIR   needs that backup; writes the free files, removes the ones in hide*.txt
#   install-vendor.sh restore DIR   puts the backed-up files back
# Restart the phone afterwards. Run module/build.sh first.
set -eu
[ $# = 2 ] || { sed -n '4,7p' "$0"; exit 1; }
H=$(cd "$(dirname "$0")" && pwd); M=$H/build/m/system/vendor; mkdir -p "$2"; D=$(cd "$2" && pwd); T=/data/local/tmp/floss-vendor
NEW="bin/mcDriverDaemon lib/libMcClient.so lib64/libMcClient.so lib64/hw/gatekeeper.exynos9810.so lib64/libbt-vendor.so"; NEW24=lib64/sensors.sensorhub.so; L=$H/build/los24
HIDE=$(cat "$H/hide.txt" "$H/hide-los24.txt" | grep -vE '^(#|$)'); EDIT="etc/audio_effects.xml etc/sensors/hals.conf etc/selinux/vendor_file_contexts"
ALL="$NEW $NEW24 $HIDE $EDIT"
adb root >/dev/null; sleep 2; adb wait-for-device; [ "$(adb shell id -u | tr -d '\r')" = 0 ] || { echo "no root shell: turn on Rooted debugging" >&2; exit 1; }
case "$(adb shell getprop ro.product.vendor.device | tr -d '\r')" in starlte) ;; *) echo "not a starlte" >&2; exit 1;; esac
# put FILE...: copy from $T to /vendor through a temporary name, with the owner, mode and label each file needs
PUT='put() { case $1 in bin/mcDriverDaemon) o=0:2000 m=755 l=tee_exec;; etc/*) o=0:0 m=644 l=vendor_configs_file;; *) o=0:0 m=644 l=vendor_file;; esac; cp $T/$1 /vendor/$1.new && chown $o /vendor/$1.new && chmod $m /vendor/$1.new && chcon u:object_r:$l:s0 /vendor/$1.new && mv -f /vendor/$1.new /vendor/$1; }'
run() { adb shell "set -e; T=$T; $PUT; mount -o remount,rw /vendor; $1; sync; mount -o remount,ro /vendor 2>/dev/null || true"; }
check() { (cd "$1" && sha256sum $2) | sort -k2 > "$D/.want"; adb shell "cd /vendor && sha256sum $(echo $2)" | tr -d '\r' | sort -k2 > "$D/.have"; cmp "$D/.want" "$D/.have"; rm -f "$D/.want" "$D/.have"; }
# covered: the backup is intact and holds every file this script changes
covered() { [ -e "$D/SHA256SUMS" ] && (cd "$D" && sha256sum -c --quiet SHA256SUMS) && for f in $ALL; do grep -q "  $f\$" "$D/SHA256SUMS" || { echo "not in the backup: $f" >&2; return 1; }; done; }
# edit FILE < stock > new: drop the Dolby effect; one sensor library for all; let the sensor service set the optical sensor's rate
edit() { case $1 in
    */audio_effects.xml) grep -v 'name="dap"';;
    */hals.conf) grep -vE '/sensors[.](bio|grip)[.]so';;
    */vendor_file_contexts) cat; printf '\n/sys/devices/virtual/input(/.*)/poll_delay u:object_r:sysfs_sensors_writable:s0\n';;
    esac; }
case $1 in
backup)
    [ ! -e "$D/SHA256SUMS" ] || { echo "$D already holds a backup" >&2; exit 1; }
    for f in $ALL; do mkdir -p "$D/$(dirname $f)"; adb pull "/vendor/$f" "$D/$f" >/dev/null; done
    check "$D" "$ALL"; (cd "$D" && sha256sum $ALL > SHA256SUMS); echo "backed up $(wc -l < "$D/SHA256SUMS") files";;
install)
    covered || { echo "no complete backup in $D" >&2; exit 1; }
    adb shell rm -rf $T; adb push "$M/." $T >/dev/null
    for f in $EDIT; do mkdir -p "$D/.edit/$(dirname $f)"; edit $f < "$D/$f" > "$D/.edit/$f"; done; adb push "$L/." $T >/dev/null; adb push "$D/.edit/." $T >/dev/null
    run "for f in $(echo $NEW $NEW24 $EDIT); do put \$f; done; for f in $(echo $HIDE); do rm -f /vendor/\$f; done"; adb shell rm -rf $T
    check "$M" "$NEW"; check "$L" "$NEW24"; check "$D/.edit" "$EDIT"; rm -r "$D/.edit"; echo "installed; restart the phone, then test a PIN on a throwaway user before you rely on your own";;
restore)
    covered || { echo "no complete backup in $D" >&2; exit 1; }; adb shell rm -rf $T; adb push "$D/." $T >/dev/null
    run "for f in $(echo $ALL); do put \$f; done"; adb shell rm -rf $T; check "$D" "$ALL"; echo "stock files are back; restart the phone";;
*) sed -n '4,7p' "$0"; exit 1;;
esac
