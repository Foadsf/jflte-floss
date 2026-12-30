#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Run test_hidlradio on the phone over adb (root shell), with Samsung's libraries from the folder STOCK (a copy made before the free ones were installed) and with build/lib64. Usage: run_test.sh STOCK It writes only to $R and removes it at the end.
set -eu
cd "$(dirname "$0")"
[ -f "${1:-}/vendor.samsung.hardware.radio.bridge@2.0.so" ] || { echo "usage: $0 STOCK"; exit 1; }
R=/data/nativetest/vendor/hidlradio; V=$R/stock/vendor.samsung.hardware.radio; F=$R/free/vendor.samsung.hardware.radio
trap 'adb shell rm -rf $R' EXIT
adb shell mkdir -p $R/stock $R/free $R/swapped $R/other
for l in channel bridge; do adb push "$1/vendor.samsung.hardware.radio.$l@2.0.so" $R/stock/ >/dev/null; done
adb push build/test_hidlradio $R/ >/dev/null; adb push build/lib64/*.so $R/free/ >/dev/null
[ ! -d build/swapped ] || adb push build/swapped/*.so $R/swapped/ >/dev/null
# Under other names, so that LD_LIBRARY_PATH permits the files without choosing them for the proxies
for l in channel bridge; do adb shell cp $F.$l@2.0.so $R/other/$l.so; adb shell cp $V.$l@2.0.so $R/other/stock_$l.so; [ ! -d build/swapped ] || adb shell cp $R/swapped/vendor.samsung.hardware.radio.$l@2.0.so $R/other/swapped_$l.so; done
adb shell "cd $R; chmod 755 test_hidlradio
run() { n=\$1; d=\$2; shift 2; LD_LIBRARY_PATH=\$d timeout 20 ./test_hidlradio \"\$@\" >\$n.txt 2>\$n.err; e=\$?; echo \"\$n: exit \$e, \$(tail -1 \$n.txt), \$(wc -l <\$n.txt) lines, \$(grep -c '^ call' \$n.txt) calls\"; cat \$n.err; }
same() { cmp -s \$1.txt \$2.txt && echo \"\$1 and \$2: same text\" || echo \"\$1 and \$2: DIFFERENT, \$(diff \$1.txt \$2.txt | grep -c '^-[^-]') lines\"; }
run stock $R/stock; run free $R/free; same stock free
run stock_to_free $R/stock:$R/other with $R/other/channel.so $R/other/bridge.so; same stock stock_to_free
run free_to_stock $R/free:$R/other with $R/other/stock_channel.so $R/other/stock_bridge.so; same stock free_to_stock
echo negative controls:; run changed $R/stock changed; same stock changed
[ ! -e $R/swapped/*bridge@2.0.so ] || { run swapped $R/swapped; same stock swapped; run stock_to_swapped $R/stock:$R/other with $R/other/channel.so $R/other/swapped_bridge.so; same stock stock_to_swapped; }"
adb shell cat $R/stock.txt >build/stock.txt; adb shell cat $R/free.txt >build/free.txt
