#!/system/bin/sh
# floss_gpu.sh - Mesa freedreno (FLOSS) GLES/EGL for the Adreno 320 over KGSL.
#   install  : copy Mesa into /vendor/lib/egl (libEGL/GLESv1_CM/GLESv2 _mesa)
#              and /vendor/lib/libgallium_dri.so. Selects nothing by itself.
#   try      : select Mesa until the next reboot (ro.hardware.egl is unset at
#              boot, so setprop works once) with GPU composition, and restart
#              the framework. A reboot returns to the stock driver.
#   commit   : make Mesa the driver at boot: two lines appended to
#              /vendor/build.prop (ro.hardware.egl=mesa, debug.composition.type=gpu).
#   c2d      : replace /vendor/lib/libC2D2.so (proprietary) with the FLOSS CPU
#              implementation used by the OMX video encoder/decoder colour converter.
#   purge    : after a boot on Mesa, back up and delete the other 9 proprietary GPU files.
#              (gralloc dlopens libadreno_utils for RGB stride padding and falls back
#              to ALIGN(width, 32) without it, which matches freedreno's a3xx pitch.)
#   rollback : restore every backed-up file and /vendor/build.prop, remove Mesa.
#   update   : reinstall the Mesa files (framework restart).
#   status   : what is installed and which driver SurfaceFlinger runs.
# Inputs in $D: libEGL_mesa.so libGLESv1_CM_mesa.so libGLESv2_mesa.so libgallium_dri.so
#               libC2D2.so (FLOSS, for the c2d stage)
# SPDX-License-Identifier: GPL-2.0-only
D=/data/local/tmp/mesa
B=/data/local/tmp/floss/gpubackup
VPROP=/vendor/build.prop; VPROP_SHA=f3c413b0cad03f65
EGL=/vendor/lib/egl
MESA="$EGL/libEGL_mesa.so $EGL/libGLESv1_CM_mesa.so $EGL/libGLESv2_mesa.so /vendor/lib/libgallium_dri.so"
BLOBS="$EGL/eglsubAndroid.so:662b47ec9a479848 $EGL/libEGL_adreno.so:562d5a974c1049b6
 $EGL/libGLESv1_CM_adreno.so:e236852b9c455c44 $EGL/libGLESv2_adreno.so:e5d612794559355f
 $EGL/libq3dtools_adreno.so:6e6a745404e766ec /vendor/lib/libgsl.so:0f5fc158ebbb3864
 /vendor/lib/libadreno_utils.so:db589544be925294
 /vendor/lib/libc2d30-a3xx.so:4ea5f6528eb72ce4 /vendor/lib/libsc-a3xx.so:490b69fb4bc0518b"
C2D=/vendor/lib/libC2D2.so; C2D_SHA=ccb3285fa38f07f0
LABEL=u:object_r:same_process_hal_file:s0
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
put_mesa() {
  for f in $MESA; do
    install_file $D/$(basename $f) $f 644 0 0 $LABEL
  done
}
put_c2d() {
  [ -f $D/libC2D2.so ] || die "missing $D/libC2D2.so"
  [ "$(sha $D/libC2D2.so)" = $C2D_SHA ] && die "$D/libC2D2.so is the proprietary file"
  install_file $D/libC2D2.so $C2D 644 0 0 u:object_r:vendor_file:s0
}
restart_fw() { stop; sleep 2; start; }
[ "$(id -u)" = 0 ] || die "run as root"
case "$1" in
install|update)
  for f in $MESA; do [ -f $D/$(basename $f) ] || die "missing $D/$(basename $f)"; done
  [ "$1" = update ] && { [ -e $B/INSTALLED ] || die "not installed"; }
  mkdir -p $B
  rw; put_mesa; [ -e $B/C2D ] && put_c2d; ro
  touch $B/INSTALLED
  echo "$1: mesa $(sha $EGL/libEGL_mesa.so | cut -c1-8) gallium $(sha /vendor/lib/libgallium_dri.so | cut -c1-8)"
  [ "$1" = update ] && [ "$(getprop ro.hardware.egl)" = mesa ] && restart_fw
  ;;
try)
  [ -e $B/INSTALLED ] || die "install first"
  [ -z "$(getprop ro.hardware.egl)" ] || [ "$(getprop ro.hardware.egl)" = mesa ] || die "ro.hardware.egl already set"
  setprop ro.hardware.egl mesa
  setprop debug.composition.type gpu
  restart_fw
  echo "trying Mesa until reboot"
  ;;
commit)
  [ -e $B/INSTALLED ] || die "install first"
  [ -e $B/COMMITTED ] && die "already committed"
  backup $VPROP $VPROP_SHA
  grep -q '^ro.hardware.egl=' $VPROP && die "ro.hardware.egl already in $VPROP"
  { cat $VPROP; echo "ro.hardware.egl=mesa"; echo "debug.composition.type=gpu"; } > $D/build.prop.vendor
  [ "$(diff $VPROP $D/build.prop.vendor | grep -c '^[-+<>][^-+]')" = 2 ] || die "vendor build.prop edit is not exactly two added lines"
  set -- $(meta $VPROP)
  rw; install_file $D/build.prop.vendor $VPROP $1 $2 $3 $4; ro
  touch $B/COMMITTED
  echo "committed: Mesa at boot"
  ;;
c2d)
  [ -e $B/C2D ] && die "already replaced (use update)"
  backup $C2D $C2D_SHA
  rw; put_c2d; ro
  touch $B/C2D
  echo "c2d: FLOSS libC2D2 $(sha $C2D | cut -c1-8) installed (stock backed up); restart media.codec to load it"
  ;;
purge)
  [ -e $B/COMMITTED ] || die "commit first"
  [ -e $B/C2D ] && [ "$(sha $C2D)" != $C2D_SHA ] || die "replace libC2D2 first (c2d)"
  [ "$(getprop sys.boot_completed)" = 1 ] || die "boot first"
  p=$(pidof surfaceflinger) && grep -q libgallium_dri.so /proc/$p/maps || die "surfaceflinger is not running Mesa"
  grep -q -E 'lib(EGL|GLESv1_CM|GLESv2)_adreno|eglsubAndroid|libq3dtools' /proc/$p/maps && die "surfaceflinger still runs the proprietary GL driver"
  for e in $BLOBS; do f=${e%%:*}; [ -f "$f" ] || die "missing $f (already purged?)"; done
  for e in $BLOBS; do backup ${e%%:*} ${e##*:}; done
  rw
  for e in $BLOBS; do f=${e%%:*}; rm -f "$f"; [ -e "$f" ] && die "$f still there"; done
  ro
  touch $B/PURGED
  echo "purged: $(echo $BLOBS | wc -w) proprietary GPU files deleted, libC2D2 replaced (backups in $B)"
  ;;
rollback)
  rw
  if [ -f $B/META ]; then
    while read -r p mode uid gid label; do
      cp "$B/files$p" "$p.new" && chmod $mode "$p.new" && chown $uid:$gid "$p.new" && chcon $label "$p.new" && mv "$p.new" "$p" || die "restore $p"
      cmp -s "$B/files$p" "$p" || die "verify restored $p"
    done < $B/META
  fi
  for f in $MESA; do rm -f $f; done
  ro
  rm -f $B/INSTALLED $B/COMMITTED $B/PURGED $B/C2D
  echo "rolled back: $(cat $B/META 2>/dev/null | wc -l) files restored, Mesa removed; reboot to apply"
  ;;
status)
  n=0; for e in $BLOBS; do [ -e "${e%%:*}" ] && n=$((n+1)); done
  [ -e $C2D ] && [ "$(sha $C2D)" = $C2D_SHA ] && n=$((n+1))
  echo "proprietary GPU files present: $n/10 (libC2D2: $( [ -e $B/C2D ] && echo "FLOSS $(sha $C2D | cut -c1-8)" || echo stock))"
  echo "mesa: $( [ -e $EGL/libEGL_mesa.so ] && echo "installed $(sha /vendor/lib/libgallium_dri.so | cut -c1-8)" || echo absent)"
  echo "ro.hardware.egl=$(getprop ro.hardware.egl) debug.composition.type=$(getprop debug.composition.type) (vendor build.prop: $(grep -c -E '^(ro.hardware.egl|debug.composition.type)=' $VPROP) lines)"
  p=$(pidof surfaceflinger); echo "surfaceflinger $p maps: $(grep -o -E 'libgallium_dri.so|libGLESv2_adreno.so' /proc/$p/maps 2>/dev/null | sort -u | tr '\n' ' ')"
  ;;
*) echo "usage: $0 install|try|commit|c2d|purge|update|rollback|status"; exit 2;;
esac
