#!/usr/bin/env bash
# m2_gate.sh LABEL SECONDS - M2 gate: Snap preview on the FLOSS stack for
# SECONDS; records daemon identity, HAL fps stats, SurfaceFlinger display fps,
# kernel errors and ISP firmware before/after. Numbers only (no images).
# SPDX-License-Identifier: GPL-2.0-only
set -u
L="$1"; S="${2:-300}"; OUT="${OUT_DIR:-.}/gate_$L.txt"
a() { adb shell "$@"; }
{
echo "== M2 gate $L, $S s, $(date -Is)"
echo "firmware before: $(a cat /sys/class/camera/rear/rear_camfw)"
a sh /data/local/tmp/floss/floss_cam_switch.sh status
a 'p=$(pidof floss_camd); echo "floss_camd $p $(cat /proc/$p/attr/current) exe $(sha256sum /proc/$p/exe | cut -c1-16)"'
a 'dmesg -c >/dev/null; logcat -c'
a 'input keyevent KEYCODE_WAKEUP; am start -n org.lineageos.snap/com.android.camera.CameraLauncher >/dev/null 2>&1'
sleep 8
LAYER=$(a 'dumpsys SurfaceFlinger --list' | grep '^SurfaceView - org.lineageos.snap' | head -1)
echo "layer: $LAYER"
declare -A seen; n=0; first=0; last=0; t_end=$(( $(date +%s) + S )); stock_seen=0; max_gap=0; prev=0
while [ "$(date +%s)" -lt "$t_end" ]; do
  while read -r x y z; do
    [ -z "$z" ] || [ "$x" = 0 ] || [ -n "${seen[$x]:-}" ] && continue
    seen[$x]=1; n=$((n+1)); [ $first = 0 ] && first=$x; [ "$x" -gt $last ] && last=$x
  done < <(adb shell "dumpsys SurfaceFlinger --latency '$LAYER'" | tail -n +2 | sort -n)
  a pidof mm-qcamera-daemon >/dev/null && stock_seen=1
  sleep 2
done
python3 -c "import sys;n,f,l=map(int,sys.argv[1:]);print(f'SurfaceFlinger: {n} frames displayed over {(l-f)/1e9:.1f} s = {(n-1)/((l-f)/1e9):.2f} fps')" $n $first $last
echo "mm-qcamera-daemon seen during run: $stock_seen"
echo "-- HAL stats (5 s windows)"
a logcat -d -s floss_camhal | grep "stats:" | sed -E 's/^.*stats: //' > "${TMPDIR:-/tmp}"/m2_stats_$L.txt
cat "${TMPDIR:-/tmp}"/m2_stats_$L.txt
python3 - "${TMPDIR:-/tmp}"/m2_stats_$L.txt <<'PY'
import re,sys
r=[list(map(float,re.findall(r'[\d.]+',l)[:5])) for l in open(sys.argv[1]) if l.strip()]
if r:
  v=[x[0] for x in r]; w=[x[1] for x in r]
  print(f"windows {len(r)}: VFE fps min {min(v):.1f} mean {sum(v)/len(v):.1f}; window fps min {min(w):.1f} mean {sum(w)/len(w):.1f}; window failures {sum(x[2] for x in r):.0f}; sequence gaps {sum(x[3] for x in r):.0f}; copy ms max {max(x[4] for x in r):.2f}")
PY
echo "-- kernel: errors / IOMMU faults / BUG / firmware writes"
a 'dmesg | grep -cE "iommu.*fault|page fault"; dmesg | grep -c "BUG"; dmesg | grep -ciE "fw.*(update|write)|flash.*firmware"; dmesg | grep -iE " err|error|fail" | grep -viE "debug" | head -5'
echo "-- floss_camd errors"; a logcat -d -s floss_camd | grep -E "rc -|ABORT|REFUSE|CTRL_CMD_DONE" | head
echo "-- HAL errors"; a logcat -d -s floss_camhal | grep " E " | head
echo "-- crashes"; a logcat -d -b crash | tail -3
echo "firmware after: $(a cat /sys/class/camera/rear/rear_camfw)"
a 'am force-stop org.lineageos.snap'
} 2>&1 | tee "$OUT"
