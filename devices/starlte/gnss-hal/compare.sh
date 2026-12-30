#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Runs the test on the phone with the stock and with the new library, each in its own process, and compares what they wrote.
# Usage: compare.sh STOCK.so (a copy of Samsung's file from before the free one was installed)
# Uses only /data/nativetest/vendor/gnssimpl, which it removes at the end. The real GPS driver is not touched.
set -u
[ -f "${1:-}" ] || { echo "usage: $0 STOCK.so"; exit 1; }; STOCK=$(realpath "$1")
cd "$(dirname "$0")"
D=/data/nativetest/vendor/gnssimpl
N=android.hardware.gnss@2.0-impl.so
R=build/result
rm -rf $R; mkdir -p $R
trap 'adb shell rm -rf $D' EXIT
adb shell mkdir -p $D
adb push out/$N out/test/gnsstest out/test/libhardware.so $D/ >/dev/null || exit 2
adb push "$STOCK" $D/stock.so >/dev/null || exit 2
adb shell chmod 755 $D/gnsstest

run() {  # library scenario file; the exit status goes to the end of the file
  adb shell "cd $D && LD_LIBRARY_PATH=$D ./gnsstest $1 $2; echo exit=\$?" > "$3" 2>&1
}
compare() {  # scenario
  run $D/stock.so "$1" $R/stock-"$1"
  run $D/$N "$1" $R/free-"$1"
}
bad=0
for s in 1.0 1.1 2.0 nomodule nodevice noiface noextensions death1.0 death2.0; do
  compare $s
  if ! grep -q '^exit=0$' $R/stock-$s || ! grep -q '^exit=0$' $R/free-$s; then echo "FAIL $s: did not finish"; bad=1
  elif cmp -s $R/stock-$s $R/free-$s; then echo "same $s: $(wc -l < $R/free-$s) lines, sha256 $(sha256sum < $R/free-$s | cut -c1-16)"
  else echo "DIFFERENT $s: $(diff $R/stock-$s $R/free-$s | grep -c '^[<>]') lines"; bad=1; fi
done
compare intended
echo "different on purpose, see NOTES.md:"
diff $R/stock-intended $R/free-intended | grep '^[<>]' | cut -c1-200 | sed 's/^/    /' | head -${LINES_SHOWN:-30}
# The stock library aborts here, which leaves a crash report in /data/tombstones, so only the new one runs.
run $D/$N robust $R/free-robust
if grep -q '^survived$' $R/free-robust; then echo "client gone during a question: survived"; else echo "FAIL robust"; bad=1; fi

# Would the comparison notice a mistake? Libraries with one mistake each, see faults.sh.
for f in build/faults/*.so; do
  [ -f "$f" ] || continue
  n=$(basename "$f" .so)
  adb push "$f" $D/$N >/dev/null
  run $D/$N 2.0 $R/fault-$n
  if cmp -s $R/stock-2.0 $R/fault-$n; then echo "FAIL fault $n not noticed"; bad=1
  else echo "fault $n noticed: $(diff $R/stock-2.0 $R/fault-$n | grep -c '^>') lines"; fi
done
[ $bad = 0 ] && echo PASS || echo FAIL
exit $bad
