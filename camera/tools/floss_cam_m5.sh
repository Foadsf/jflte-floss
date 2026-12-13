#!/system/bin/sh
# floss_cam_m5.sh - make the FLOSS camera stack the permanent one (M5), or roll back.
#   install : FLOSS HAL becomes the primary camera module (/vendor/lib/hw/camera.msm8960.so,
#             replacing the LineageOS CameraWrapper, which only served the stock blob),
#             floss_camd becomes the vendor.qcamerasvr service in class late_start
#             (after /data and USB; the stock early_hal start, before USB, left the
#             phone on the boot logo with no USB on 2026-12-12), and the flashlight
#             init trigger is added. The proprietary files stay until purge.
#   purge   : after a verified boot on the FLOSS stack, delete the 53 proprietary files.
#             Every replaced or deleted file is first copied to $B with its mode,
#             owner and SELinux label, and checked against the stock manifest.
#   rollback: restores every file from $B exactly, removes the FLOSS files.
#   status  : which stack is installed.
# Both install and rollback take effect at the next boot.
# Inputs in $D: camera.msm8960.so floss_camd floss_torch.rc m5_stock.sha256, and
# backup/camera.vendor.msm8960.so.stock (taken by floss_cam_switch.sh).
# SPDX-License-Identifier: GPL-2.0-only
D=/data/local/tmp/floss
B=$D/m5backup
RC=/vendor/etc/init/hw/init.qcom.rc
RC_SHA=f47a9fec9970f6c64b0f7e16cc30a923662ae423c47cc817ff198cd41f0343e0
WRAP=/vendor/lib/hw/camera.msm8960.so
WRAP_SHA=96137e19f3fd1a0bee07455318deee43877fa83597740e14b63a5690991068de
VEND=/vendor/lib/hw/camera.vendor.msm8960.so
VEND_SHA=c097f371558d78b27a887e60bdc59d7a447e4306a51bcef7c332d1a609eb3f1a
TORCH_RC=/system/etc/init/floss_torch.rc
CAMD=/vendor/bin/floss_camd
die() { echo "FAIL: $*"; exit 1; }
sha() { sha256sum "$1" | cut -d' ' -f1; }
meta() { echo "$(stat -c '%a %u %g' "$1") $(ls -Z "$1" | cut -d' ' -f1)"; }   # mode uid gid label
wait_cameras_closed() {
  i=0; while dumpsys media.camera 2>/dev/null | grep -q "is open"; do
    [ $i -ge 100 ] && return 1; sleep 0.1; i=$((i+1)); done; return 0
}
install_file() {  # src dst mode label
  cp "$1" "$2.new" && chmod "$3" "$2.new" && chcon "$4" "$2.new" && mv "$2.new" "$2" || die "install $2"
  [ "$(sha "$1")" = "$(sha "$2")" ] || die "verify $2"
}
restore_file() {  # backup-copy dst "mode uid gid label"
  set -- "$1" "$2" $3
  cp "$1" "$2.new" && chmod "$3" "$2.new" && chown "$4:$5" "$2.new" && chcon "$6" "$2.new" && mv "$2.new" "$2" \
    || die "restore $2"
  [ "$(sha "$1")" = "$(sha "$2")" ] || die "verify restored $2"
}
rw() { mount -o rw,remount / || die remount; }
ro() { sync; mount -o ro,remount / 2>/dev/null; }
quiesce() {
  am force-stop org.lineageos.snap
  wait_cameras_closed || die "a camera is still open; close it first"
}

[ "$(id -u)" = 0 ] || die "run as root"
case "$1" in
install)
  for f in camera.msm8960.so floss_camd floss_torch.rc m5_stock.sha256 backup/camera.vendor.msm8960.so.stock; do
    [ -f $D/$f ] || die "missing $D/$f"; done
  [ "$(wc -l < $D/m5_stock.sha256)" = 53 ] || die "manifest is not 53 files"
  [ -e $B/DONE ] && die "$B exists: already installed (rollback first)"
  [ "$(sha $RC)" = "$RC_SHA" ] || die "$RC is not the known stock rc"
  [ "$(sha $WRAP)" = "$WRAP_SHA" ] || die "$WRAP is not the known LineageOS wrapper"
  [ "$(sha $D/backup/camera.vendor.msm8960.so.stock)" = "$VEND_SHA" ] || die "stock module backup does not verify"
  [ "$(grep -c '^service vendor.qcamerasvr /vendor/bin/mm-qcamera-daemon$' $RC)" = 1 ] || die "rc service line not found"
  for f in /data/media/0/RS_M10MO.bin /data/media/0/RS_M9MO.bin; do [ -e $f ] && die "$f exists"; done
  # backup: every file that is replaced or deleted, with its metadata
  rm -rf $B; mkdir -p $B/files || die mkdir
  : > $B/META
  while read -r h p; do
    if [ "$p" = "$VEND" ]; then src=$D/backup/camera.vendor.msm8960.so.stock; m="644 0 0 u:object_r:vendor_file:s0"
    else [ -f "$p" ] || die "missing $p"; [ "$(sha "$p")" = "$h" ] || die "$p differs from the stock manifest"
      src=$p; m=$(meta "$p"); fi
    mkdir -p "$B/files$(dirname "$p")" && cp "$src" "$B/files$p" || die "backup $p"
    [ "$(sha "$B/files$p")" = "$h" ] || die "backup of $p does not verify"
    echo "$p $m" >> $B/META
  done < $D/m5_stock.sha256
  for p in $RC $WRAP; do
    mkdir -p "$B/files$(dirname "$p")" && cp "$p" "$B/files$p" || die "backup $p"
    echo "$p $(meta "$p")" >> $B/META
  done
  [ "$(sha $B/files$RC)" = "$RC_SHA" ] && [ "$(sha $B/files$WRAP)" = "$WRAP_SHA" ] || die "rc/wrapper backup"
  [ "$(wc -l < $B/META)" = 55 ] || die "backup META is not 55 entries"
  echo "backup: 55 files verified in $B"
  quiesce
  sed '/^service vendor.qcamerasvr /{s#/vendor/bin/mm-qcamera-daemon$#/vendor/bin/floss_camd#;n;s#^    class early_hal$#    class late_start#;}' $RC > $D/init.qcom.rc.floss
  [ "$(diff $RC $D/init.qcom.rc.floss | grep -c '^[-+][^-+]')" = 4 ] || die "rc edit is not exactly two lines"
  grep -A1 '^service vendor.qcamerasvr /vendor/bin/floss_camd$' $D/init.qcom.rc.floss | grep -qx '    class late_start' || die "rc class edit"
  rw
  install_file $D/camera.msm8960.so $WRAP 644 u:object_r:vendor_file:s0
  install_file $D/floss_camd $CAMD 755 u:object_r:mm-qcamerad_exec:s0
  install_file $D/init.qcom.rc.floss $RC 644 u:object_r:vendor_configs_file:s0
  install_file $D/floss_torch.rc $TORCH_RC 644 u:object_r:system_file:s0
  ro
  touch $B/DONE
  echo "installed: FLOSS camera stack (proprietary files kept until purge). Reboot to apply."
  ;;
purge)
  [ -f $B/DONE ] || die "not installed"
  [ "$(getprop sys.boot_completed)" = 1 ] && pidof floss_camd >/dev/null || die "boot on the FLOSS stack first"
  [ "$(sha $WRAP)" = "$(sha $D/camera.msm8960.so)" ] || die "FLOSS HAL not in place"
  quiesce
  rw
  while read -r h p; do rm -f "$p" || die "rm $p"; [ -e "$p" ] && die "$p still there"; done < $D/m5_stock.sha256
  ro
  touch $B/PURGED
  echo "purged: 53 proprietary camera files deleted. Reboot to apply."
  ;;
rollback)
  [ -f $B/DONE ] || die "no complete backup in $B"
  quiesce
  rw
  while read -r p mode uid gid label; do
    mkdir -p "$(dirname "$p")"
    restore_file "$B/files$p" "$p" "$mode $uid $gid $label"
  done < $B/META
  rm -f $TORCH_RC $CAMD
  ro
  rm -f $B/DONE $B/PURGED
  echo "rolled back: stock camera stack restored (55 files). Reboot to apply."
  ;;
status)
  echo "camera module: $( [ "$(sha $WRAP)" = "$WRAP_SHA" ] && echo LineageOS wrapper || echo "FLOSS HAL $(sha $WRAP | cut -c1-8)")"
  echo "service: $(grep '^service vendor.qcamerasvr' $RC)"
  echo "torch rc: $( [ -f $TORCH_RC ] && echo present || echo absent)"
  n=0; while read -r h p; do [ -e "$p" ] && n=$((n+1)); done < $D/m5_stock.sha256; echo "proprietary camera files present: $n/53"
  echo "daemon: $(pidof floss_camd mm-qcamera-daemon)  cameras: $(dumpsys media.camera | sed -n 's/^Number of camera devices: //p')"
  ;;
*) echo "usage: $0 install|purge|rollback|status"; exit 2;;
esac
