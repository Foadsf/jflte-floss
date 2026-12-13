#!/system/bin/sh
# readback_speaker.sh - play a tone on the speaker and read every audproc
# parameter of the live COPP back through RTAC (acdbtest), for comparison with
# the calibration data (see ACDB_FORMAT.md). Run as root from /data/local/tmp/csd,
# with spk.txt from: tools/acdb_dump.py out/data/floss_acdb.bin 3 15 48000 0x11130 > spk.txt
# SPDX-License-Identifier: Apache-2.0
cd /data/local/tmp/csd
(CLASSPATH=tone.dex app_process / Tone 1000 8 0.2 >/dev/null 2>&1 &)
sleep 3
c=$(./acdbtest info | sed -n "2s/.*copp \([0-9]*\).*/\1/p")
./acdbtest info | sed -n 2p
while read m p s h; do echo "$m $p $s $(./acdbtest get $c $m $p 4000 | tail -n +2 | tr -d '\n')"; done < /data/local/tmp/csd/spk.txt
