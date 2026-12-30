#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Install the replacements straight into /vendor, without Magisk. For LineageOS 24 builds with "Rooted debugging" on.
#   install-vendor.sh backup DIR    copy every file this changes from the phone to DIR, with checksums; adds to an earlier backup
#   install-vendor.sh install DIR   needs that backup; writes the free files, removes the ones in hide*.txt
#   install-vendor.sh restore DIR   puts the backed-up files back
# Restart the phone afterwards. Run module/build.sh first.
set -eu
[ $# = 2 ] || { sed -n '4,7p' "$0"; exit 1; }
H=$(cd "$(dirname "$0")" && pwd); M=$H/build/m/system/vendor; mkdir -p "$2"; D=$(cd "$2" && pwd); T=/data/local/tmp/floss-vendor
NEW="bin/mcDriverDaemon lib/libMcClient.so lib64/libMcClient.so lib64/hw/gatekeeper.exynos9810.so lib64/libbt-vendor.so"; L=$H/build/los24
NEW24=$(cd "$L" && find . -type f | sed 's#^\./##' | LC_ALL=C sort)
HIDE=$(cat "$H/hide.txt" "$H/hide-los24.txt" | grep -vE '^(#|$)'); EDIT="etc/audio_effects.xml etc/sensors/hals.conf etc/selinux/vendor_file_contexts etc/vintf/manifest.xml"
ALL="$NEW $NEW24 $HIDE $EDIT"
adb root >/dev/null; sleep 2; adb wait-for-device; [ "$(adb shell id -u | tr -d '\r')" = 0 ] || { echo "no root shell: turn on Rooted debugging" >&2; exit 1; }
case "$(adb shell getprop ro.product.vendor.device | tr -d '\r')" in starlte) ;; *) echo "not a starlte" >&2; exit 1;; esac
# put FILE: copy from $T to /vendor through a temporary name, with the owner and mode it needs; the label comes from the phone's file_contexts
PUT='put() { case $1 in bin/*) o=0:2000 m=755;; *) o=0:0 m=644;; esac; cp $T/$1 /vendor/$1.new && chown $o /vendor/$1.new && chmod $m /vendor/$1.new && mv -f /vendor/$1.new /vendor/$1 && restorecon -F /vendor/$1 2>/dev/null; }'
run() { adb shell "set -e; T=$T; $PUT; mount -o remount,rw /vendor; $1; sync; mount -o remount,ro /vendor 2>/dev/null || true"; }
check() { (cd "$1" && sha256sum $2) | sort -k2 > "$D/.want"; adb shell "cd /vendor && sha256sum $(echo $2)" | tr -d '\r' | sort -k2 > "$D/.have"; cmp "$D/.want" "$D/.have"; rm -f "$D/.want" "$D/.have"; }
# covered: the backup is intact and holds every file this script changes
covered() { [ -e "$D/SHA256SUMS" ] && (cd "$D" && sha256sum -c --quiet SHA256SUMS) && for f in $ALL; do grep -q "  $f\$" "$D/SHA256SUMS" || { echo "not in the backup: $f" >&2; return 1; }; done; }
# edit FILE < stock > new: drop the Dolby effect; drop the services hide-los24.txt removes from the manifest; one sensor library for all; let the sensor service set the optical sensor's rate
edit() { case $1 in
    */audio_effects.xml) grep -v 'name="dap"';;
    */manifest.xml) awk '/<hal /{b=""; h=1} h{b=b $0 "\n"} !h{print} /<\/hal>/{h=0; if (b !~ /samsung[.]hardware[.](gnss|security[.]widevine[.]keyprovisioning)</) printf "%s", b}';;
    */hals.conf) grep -vE '/sensors[.](bio|grip)[.]so';;
    */vendor_file_contexts) cat; printf '\n/sys/devices/virtual/input(/.*)/poll_delay u:object_r:sysfs_sensors_writable:s0\n';;
    esac; }
case $1 in
backup)
    touch "$D/SHA256SUMS"; (cd "$D" && [ ! -s SHA256SUMS ] || sha256sum -c --quiet SHA256SUMS)
    ADD=$(for f in $ALL; do grep -q "  $f\$" "$D/SHA256SUMS" || echo $f; done); [ -n "$ADD" ] || { echo "nothing to add"; exit 0; }
    for f in $ADD; do mkdir -p "$D/$(dirname $f)"; adb pull "/vendor/$f" "$D/$f" >/dev/null; done
    check "$D" "$ADD"; (cd "$D" && sha256sum $ADD >> SHA256SUMS); echo "added $(echo $ADD | wc -w), now $(wc -l < "$D/SHA256SUMS") files";;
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
