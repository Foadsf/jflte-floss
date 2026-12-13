#!/system/bin/sh
# floss_cam_switch.sh floss|stock|status - switch the jflte rear camera between
# the FLOSS stack (floss_camd + FLOSS HAL1 module) and the stock blobs.
# Runs on the device as root. Backs up the stock module before the first
# switch and refuses to continue if any copy does not verify.
# Inputs (floss): $D/camera.vendor.msm8960.so $D/floss_camd $D/runas_camera
# SPDX-License-Identifier: GPL-2.0-only
D=/data/local/tmp/floss
B=$D/backup
MOD=/vendor/lib/hw/camera.vendor.msm8960.so
STOCK_SHA=c097f371558d78b27a887e60bdc59d7a447e4306a51bcef7c332d1a609eb3f1a
die() { echo "FAIL: $*"; exit 1; }
sha() { sha256sum "$1" | cut -d' ' -f1; }
ncams() { dumpsys media.camera | sed -n 's/^Number of camera devices: //p'; }
wait_gone() { i=0; while pidof "$1" >/dev/null && [ $i -lt 50 ]; do sleep 0.1; i=$((i+1)); done; ! pidof "$1" >/dev/null; }
# Camera clients close asynchronously in mediaserver, and the kernel's close
# path needs the current camera daemon to answer it: stop no daemon until the
# camera service reports every device closed (2026-12-12: killing floss_camd
# during a pending close was followed by jc i2c timeouts and a kernel oops).
wait_cameras_closed() {
  i=0; while dumpsys media.camera 2>/dev/null | grep -q "is open"; do
    [ $i -ge 100 ] && return 1; sleep 0.1; i=$((i+1)); done; return 0
}
restart_mediaserver() {
  old=$(pidof mediaserver); kill "$old"
  i=0; while [ $i -lt 100 ]; do n=$(pidof mediaserver); [ -n "$n" ] && [ "$n" != "$old" ] && break; sleep 0.1; i=$((i+1)); done
  sleep 3; echo "mediaserver $old -> $(pidof mediaserver)"
}
install_file() {  # src dst mode label
  cp "$1" "$2.new" && chmod "$3" "$2.new" && chcon "$4" "$2.new" && mv "$2.new" "$2" || die "install $2"
  [ "$(sha "$1")" = "$(sha "$2")" ] || die "verify $2"
}
[ "$(id -u)" = 0 ] || die "run as root"
case "$1" in
floss)
  for f in camera.vendor.msm8960.so floss_camd runas_camera; do [ -f $D/$f ] || die "missing $D/$f"; done
  # strict firmware/ISP preconditions as root (the kernel reflashes the ISP
  # only from an SD image or a newer /system image at first power-up)
  for f in /data/media/0/RS_M10MO.bin /data/media/0/RS_M9MO.bin; do [ -e $f ] && die "$f exists"; done
  case "$(cat /sys/class/video4linux/video0/name)" in jc*) ;; *) die "video0 is not the jc ISP";; esac
  set -- $(cat /sys/class/camera/rear/rear_checkfw 2>/dev/null)
  [ -n "$1" ] && [ "$1" != "$2" ] && die "rear_checkfw: ISP $1 != phone $2"
  mkdir -p $B
  if [ ! -f $B/camera.vendor.msm8960.so.stock ]; then
    [ "$(sha $MOD)" = "$STOCK_SHA" ] || die "$MOD is not the known stock module; refusing to take it as backup"
    cp $MOD $B/camera.vendor.msm8960.so.stock
  fi
  [ "$(sha $B/camera.vendor.msm8960.so.stock)" = "$STOCK_SHA" ] || die "backup does not verify"
  am force-stop org.lineageos.snap
  wait_cameras_closed || die "a camera is still open; close it first"
  sleep 3   # let the kernel finish the client close before the daemon goes (msm_close_server race)
  setprop ctl.stop vendor.qcamerasvr
  wait_gone mm-qcamera-daemon || die "stock daemon still running"
  mount -o rw,remount / || die remount
  install_file $D/camera.vendor.msm8960.so $MOD 644 u:object_r:vendor_file:s0
  install_file $D/floss_camd /vendor/bin/floss_camd 755 u:object_r:mm-qcamerad_exec:s0
  sync; mount -o ro,remount / 2>/dev/null
  chmod 755 $D/runas_camera
  p=$(pidof floss_camd); [ -n "$p" ] && kill $p && wait_gone floss_camd
  setsid $D/runas_camera /vendor/bin/floss_camd </dev/null >/dev/null 2>&1 &
  sleep 1
  p=$(pidof floss_camd) || die "floss_camd did not start"
  echo "floss_camd pid $p: $(cat /proc/$p/attr/current | tr -d '\0') uid $(stat -c %u /proc/$p)"
  restart_mediaserver
  echo "cameras: $(ncams)"
  ;;
stock)
  [ -f $B/camera.vendor.msm8960.so.stock ] || die "no backup"
  [ "$(sha $B/camera.vendor.msm8960.so.stock)" = "$STOCK_SHA" ] || die "backup does not verify"
  am force-stop org.lineageos.snap
  wait_cameras_closed || die "a camera is still open; close it first"
  # floss_camd defers SIGTERM until 3 s after the last CLOSE (kernel close race)
  p=$(pidof floss_camd); [ -n "$p" ] && kill $p
  i=0; while pidof floss_camd >/dev/null && [ $i -lt 100 ]; do sleep 0.1; i=$((i+1)); done
  pidof floss_camd >/dev/null && die "floss_camd still running"
  mount -o rw,remount / || die remount
  install_file $B/camera.vendor.msm8960.so.stock $MOD 644 u:object_r:vendor_file:s0
  sync; mount -o ro,remount / 2>/dev/null
  [ -e /data/cam_socket0 ] && [ "$(stat -c %C /data/cam_socket0)" != "u:object_r:camera_socket:s0" ] && rm /data/cam_socket0
  setprop ctl.start vendor.qcamerasvr
  sleep 1
  restart_mediaserver
  echo "stock daemon: $(pidof mm-qcamera-daemon) cameras: $(ncams)"
  ;;
status)
  echo "module sha $(sha $MOD) ($([ "$(sha $MOD)" = "$STOCK_SHA" ] && echo stock || echo FLOSS/other))"
  echo "mm-qcamera-daemon: $(pidof mm-qcamera-daemon || echo none)  floss_camd: $(pidof floss_camd || echo none)"
  echo "cameras: $(ncams)"
  ;;
*) echo "usage: $0 floss|stock|status"; exit 2;;
esac
