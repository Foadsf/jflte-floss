#!/system/bin/sh
# floss_csd.sh - FLOSS libcsd-client (QMI CSD client for in-call audio on fusion3).
#   install  : back up the current /vendor/lib/libcsd-client.so (once) and install
#              $D/libcsd-client.so; restart the audio HAL to load it.
#   rollback : restore the backed-up library; restart the audio HAL.
#   status   : installed hash and the CSD state the HAL logged.
# SPDX-License-Identifier: GPL-2.0-only
D=/data/local/tmp/csd
B=/data/local/tmp/floss/csdbackup
F=/vendor/lib/libcsd-client.so
die() { echo "FAIL: $*"; exit 1; }
sha() { sha256sum "$1" | cut -c1-16; }
[ "$(id -u)" = 0 ] || die "run as root"
restart_hal() { p=$(pidof android.hardware.audio.service) && kill $p; sleep 4; pidof android.hardware.audio.service >/dev/null || die "audio HAL did not restart"; }
case "$1" in
install)
  [ -f $D/libcsd-client.so ] || die "missing $D/libcsd-client.so"
  mkdir -p $B
  if [ ! -f $B/libcsd-client.so.orig ]; then
    cp $F $B/libcsd-client.so.orig || die backup
    echo "$F $(stat -c '%a %u %g' $F) $(ls -Z $F | cut -d' ' -f1)" > $B/META
  fi
  mount -o rw,remount / || die remount
  cp $D/libcsd-client.so $F.new && chmod 644 $F.new && chown root:root $F.new && chcon u:object_r:vendor_file:s0 $F.new && mv $F.new $F || die "install $F"
  sync; mount -o ro,remount / 2>/dev/null
  [ "$(sha $D/libcsd-client.so)" = "$(sha $F)" ] || die "verify $F"
  restart_hal
  echo "installed: libcsd-client $(sha $F | cut -c1-8) (backup $(sha $B/libcsd-client.so.orig | cut -c1-8))"
  ;;
rollback)
  [ -f $B/libcsd-client.so.orig ] || die "no backup"
  read -r p mode uid gid label < $B/META
  mount -o rw,remount / || die remount
  cp $B/libcsd-client.so.orig $F.new && chmod $mode $F.new && chown $uid:$gid $F.new && chcon $label $F.new && mv $F.new $F || die "restore $F"
  sync; mount -o ro,remount / 2>/dev/null
  cmp -s $B/libcsd-client.so.orig $F || die "verify restore"
  restart_hal
  echo "rolled back: $(sha $F | cut -c1-8)"
  ;;
status)
  echo "libcsd-client: $(sha $F | cut -c1-8) ($(strings $F | grep -q csd-client-floss && echo FLOSS QMI client || echo other))"
  logcat -d -s csd-client-floss | grep -E "CSD ready|service thread|QMUX link" | tail -2
  ;;
*) echo "usage: $0 install|rollback|status"; exit 2;;
esac
