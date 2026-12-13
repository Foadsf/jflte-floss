#!/system/bin/sh
# floss_acdb.sh - FLOSS libacdbloader + calibration data file for the audio HAL.
#   install  : back up the current /vendor/lib/libacdbloader.so (once), install
#              $D/libacdbloader.so and $D/floss_acdb.bin (/vendor/etc), restart the HAL.
#   rollback : restore the backed-up loader, remove the data file, restart the HAL.
#   status   : installed hashes and the loader's last log lines.
# SPDX-License-Identifier: Apache-2.0
D=/data/local/tmp/csd
B=/data/local/tmp/floss/acdbbackup
L=/vendor/lib/libacdbloader.so
F=/vendor/etc/floss_acdb.bin
die() { echo "FAIL: $*"; exit 1; }
sha() { sha256sum "$1" | cut -c1-16; }
[ "$(id -u)" = 0 ] || die "run as root"
put() {  # src dst mode label
  cp "$1" "$2.new" && chmod $3 "$2.new" && chown root:root "$2.new" && chcon $4 "$2.new" && mv "$2.new" "$2" || die "install $2"
  [ "$(sha "$1")" = "$(sha "$2")" ] || die "verify $2"
}
restart_hal() { p=$(pidof android.hardware.audio.service) && kill $p; sleep 4; pidof android.hardware.audio.service >/dev/null || die "audio HAL did not restart"; }
case "$1" in
install)
  [ -f $D/libacdbloader.so ] && [ -f $D/floss_acdb.bin ] || die "missing inputs in $D"
  mkdir -p $B
  if [ ! -f $B/libacdbloader.so.orig ]; then
    cp $L $B/libacdbloader.so.orig || die backup
    echo "$L $(stat -c '%a %u %g' $L) $(ls -Z $L | cut -d' ' -f1)" > $B/META
  fi
  mount -o rw,remount / || die remount
  put $D/floss_acdb.bin $F 644 u:object_r:vendor_configs_file:s0
  put $D/libacdbloader.so $L 644 u:object_r:vendor_file:s0
  sync; mount -o ro,remount / 2>/dev/null
  restart_hal
  echo "installed: libacdbloader $(sha $L | cut -c1-8), data $(sha $F | cut -c1-8) (backup $(sha $B/libacdbloader.so.orig | cut -c1-8))"
  ;;
rollback)
  [ -f $B/libacdbloader.so.orig ] || die "no backup"
  read -r p mode uid gid label < $B/META
  mount -o rw,remount / || die remount
  cp $B/libacdbloader.so.orig $L.new && chmod $mode $L.new && chown $uid:$gid $L.new && chcon $label $L.new && mv $L.new $L || die "restore $L"
  rm -f $F
  sync; mount -o ro,remount / 2>/dev/null
  cmp -s $B/libacdbloader.so.orig $L || die "verify restore"
  restart_hal
  echo "rolled back: $(sha $L | cut -c1-8), data file removed"
  ;;
status)
  echo "libacdbloader: $(sha $L | cut -c1-8) ($(strings $L | grep -q acdb-floss && echo FLOSS loader || echo other)); data: $( [ -f $F ] && sha $F | cut -c1-8 || echo absent)"
  logcat -d -s acdb-floss | tail -3
  ;;
*) echo "usage: $0 install|rollback|status"; exit 2;;
esac
