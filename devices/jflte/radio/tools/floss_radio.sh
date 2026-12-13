#!/system/bin/sh
# floss_radio.sh - install the FLOSS radio/GPS stack in stages, or roll back.
#   gps      : FLOSS fqmuxd replaces /vendor/bin/qmuxd (same service, SELinux
#              domain and sockets) and the FLOSS QMI LOC HAL replaces
#              /vendor/lib/hw/gps.msm8960.so. Takes effect after restarting
#              the qmuxd and gnss services (done here) or a reboot.
#   ril      : FLOSS libril-floss.so (QMI RIL on fqmuxd) becomes the vendor RIL:
#              one line of /system/build.prop (rild.libpath) changes; rild restarts.
#   purge    : after a boot on the FLOSS stack, delete the 20 remaining proprietary
#              radio/GPS files (qmuxd is already FLOSS). Each is backed up to $B
#              first. init disables vendor.netmgrd once its binary is gone.
#   rollback : restores every replaced or deleted file from $B with its metadata
#              and removes the FLOSS-only files.
#   status   : which stack is installed.
# Inputs in $D: fqmuxd gps.msm8960.so libril-floss.so. Run as root.
# SPDX-License-Identifier: GPL-2.0-only
D=/data/local/tmp/floss
B=$D/radiobackup
QMUXD=/vendor/bin/qmuxd;        QMUXD_SHA=03e4546afd47487b
GPS=/vendor/lib/hw/gps.msm8960.so; GPS_SHA=729132c8297d1c2e
PROP=/system/build.prop;        PROP_SHA=25e9193b161f152c
RIL=/vendor/lib/libril-floss.so
BLOBS="/vendor/bin/netmgrd /vendor/lib/libdiag.so /vendor/lib/libdsi_netctrl.so /vendor/lib/libdsutils.so
 /vendor/lib/libidl.so /vendor/lib/libnetmgr.so /vendor/lib/libqcci_legacy.so /vendor/lib/libqdi.so
 /vendor/lib/libqdp.so /vendor/lib/libqmi_cci.so /vendor/lib/libqmi_client_qmux.so /vendor/lib/libqmi_common_so.so
 /vendor/lib/libqmi_csi.so /vendor/lib/libqmi_encdec.so /vendor/lib/libqmiservices.so /vendor/lib/libqmi.so
 /vendor/lib/libril-qc-qmi-1.so /vendor/lib/libril-qcril-hook-oem.so /vendor/lib/libloc_api_v02.so
 /vendor/lib/libloc_ds_api.so"
die() { echo "FAIL: $*"; exit 1; }
sha() { sha256sum "$1" | cut -c1-16; }
meta() { echo "$(stat -c '%a %u %g' "$1") $(ls -Z "$1" | cut -d' ' -f1)"; }
install_file() {  # src dst mode uid gid label
  cp "$1" "$2.new" && chmod "$3" "$2.new" && chown "$4:$5" "$2.new" && chcon "$6" "$2.new" && mv "$2.new" "$2" || die "install $2"
  [ "$(sha "$1")" = "$(sha "$2")" ] || die "verify $2"
}
backup() {  # path expected-sha
  [ "$(sha "$1")" = "$2" ] || die "$1 is not the known stock file"
  mkdir -p "$B/files$(dirname "$1")" && cp "$1" "$B/files$1" || die "backup $1"
  [ "$(sha "$B/files$1")" = "$2" ] || die "backup of $1 does not verify"
  grep -q "^$1 " $B/META 2>/dev/null || echo "$1 $(meta "$1")" >> $B/META
}
rw() { mount -o rw,remount / || die remount; }
ro() { sync; mount -o ro,remount / 2>/dev/null; }
[ "$(id -u)" = 0 ] || die "run as root"
case "$1" in
gps)
  for f in fqmuxd gps.msm8960.so; do [ -f $D/$f ] || die "missing $D/$f"; done
  [ -e $B/GPS ] && die "gps stage already installed"
  mkdir -p $B; backup $QMUXD $QMUXD_SHA; backup $GPS $GPS_SHA
  stop vendor.gnss_service; stop ril-daemon; stop vendor.netmgrd; stop vendor.qmuxd
  rw
  install_file $D/fqmuxd $QMUXD 755 0 2000 u:object_r:qmuxd_exec:s0
  install_file $D/gps.msm8960.so $GPS 644 0 0 u:object_r:vendor_file:s0
  ro
  touch $B/GPS
  start vendor.qmuxd; start vendor.gnss_service; start vendor.netmgrd; start ril-daemon
  echo "installed: FLOSS qmuxd + QMI LOC GPS HAL"
  ;;
update)
  [ -e $B/GPS ] || die "gps stage not installed"
  stop vendor.gnss_service; stop ril-daemon; stop vendor.qmuxd
  rw
  install_file $D/fqmuxd $QMUXD 755 0 2000 u:object_r:qmuxd_exec:s0
  install_file $D/gps.msm8960.so $GPS 644 0 0 u:object_r:vendor_file:s0
  [ -e $B/RIL ] && install_file $D/libril-floss.so $RIL 644 0 0 u:object_r:vendor_file:s0
  ro
  start vendor.qmuxd; start vendor.gnss_service; start ril-daemon
  echo "updated: fqmuxd $(sha $QMUXD | cut -c1-8), gps HAL $(sha $GPS | cut -c1-8), RIL $(sha $RIL 2>/dev/null | cut -c1-8)"
  ;;
ril)
  [ -e $B/GPS ] || die "install the gps stage first"
  [ -e $B/RIL ] && die "ril stage already installed"
  [ -f $D/libril-floss.so ] || die "missing $D/libril-floss.so"
  [ "$(grep -c '^rild.libpath=/vendor/lib/libril-qc-qmi-1.so$' $PROP)" = 1 ] || die "rild.libpath line not found"
  backup $PROP $PROP_SHA
  sed 's#^rild.libpath=/vendor/lib/libril-qc-qmi-1.so$#rild.libpath=/vendor/lib/libril-floss.so#' $PROP > $D/build.prop.floss
  [ "$(diff $PROP $D/build.prop.floss | grep -c '^[-+<>][^-+]')" = 2 ] || die "build.prop edit is not exactly one line"
  stop ril-daemon
  rw
  install_file $D/libril-floss.so $RIL 644 0 0 u:object_r:vendor_file:s0
  set -- $(meta $PROP)
  install_file $D/build.prop.floss $PROP $1 $2 $3 $4
  ro
  touch $B/RIL
  setprop rild.libpath $RIL
  start ril-daemon
  echo "installed: FLOSS RIL ($(sha $RIL | cut -c1-8)); rild.libpath=$(getprop rild.libpath)"
  ;;
purge)
  [ -e $B/RIL ] && [ -e $B/GPS ] || die "install the gps and ril stages first"
  [ "$(getprop sys.boot_completed)" = 1 ] || die "boot first"
  p=$(pidof rild) && grep -q libril-floss.so /proc/$p/maps || die "rild is not running the FLOSS RIL"
  [ "$(sha $QMUXD)" != $QMUXD_SHA ] && pidof qmuxd >/dev/null || die "FLOSS qmuxd not running"
  for f in $BLOBS; do [ -f "$f" ] || die "missing $f (already purged?)"; done
  for f in $BLOBS; do
    h=$(sha "$f"); mkdir -p "$B/files$(dirname "$f")" && cp "$f" "$B/files$f" || die "backup $f"
    [ "$(sha "$B/files$f")" = "$h" ] || die "backup of $f does not verify"
    grep -q "^$f " $B/META || echo "$f $(meta "$f")" >> $B/META
  done
  stop vendor.netmgrd
  rw
  for f in $BLOBS; do rm -f "$f"; [ -e "$f" ] && die "$f still there"; done
  ro
  touch $B/PURGED
  echo "purged: $(echo $BLOBS | wc -w) proprietary radio/GPS files deleted (backups in $B)"
  ;;
rollback)
  [ -f $B/META ] || die "no backup in $B"
  stop vendor.gnss_service; stop ril-daemon; stop vendor.netmgrd; stop vendor.qmuxd
  rw
  while read -r p mode uid gid label; do
    cp "$B/files$p" "$p.new" && chmod $mode "$p.new" && chown $uid:$gid "$p.new" && chcon $label "$p.new" && mv "$p.new" "$p" || die "restore $p"
    cmp -s "$B/files$p" "$p" || die "verify restored $p"
  done < $B/META
  rm -f $RIL
  ro
  setprop rild.libpath /vendor/lib/libril-qc-qmi-1.so
  rm -f $B/GPS $B/RIL $B/PURGED
  start vendor.qmuxd; start vendor.gnss_service; start vendor.netmgrd; start ril-daemon
  echo "rolled back: $(wc -l < $B/META) files restored"
  ;;
status)
  echo "qmuxd: $( [ "$(sha $QMUXD)" = $QMUXD_SHA ] && echo stock || echo "FLOSS $(sha $QMUXD | cut -c1-8)")"
  echo "gps HAL: $( [ "$(sha $GPS)" = $GPS_SHA ] && echo LineageOS loc_eng || echo "FLOSS $(sha $GPS | cut -c1-8)")"
  echo "rild.libpath: $(getprop rild.libpath) (build.prop: $(grep '^rild.libpath' $PROP | cut -d= -f2))"
  n=0; for f in $BLOBS; do [ -e "$f" ] && n=$((n+1)); done; echo "proprietary radio/GPS files present: $n/20"
  echo "processes: qmuxd $(pidof qmuxd) rild $(pidof rild) netmgrd $(pidof netmgrd) gnss $(pidof android.hardware.gnss@1.0-service.legacy)"
  ;;
*) echo "usage: $0 gps|update|ril|purge|rollback|status"; exit 2;;
esac
