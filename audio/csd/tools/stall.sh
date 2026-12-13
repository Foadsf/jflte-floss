# SPDX-License-Identifier: GPL-2.0-only
# stall.sh: reproduce a CSD bring-up stall (qmuxd paused) during call start
q=$(pidof qmuxd); h=$(pidof android.hardware.audio.service)
logcat -c
kill -STOP $q
kill $h
until p=$(pidof android.hardware.audio.service) && [ "$p" != "$h" ] && logcat -d -s csd-client-floss | grep -q "thread started"; do sleep 0.2; done
sleep 0.5
CLASSPATH=/data/local/tmp/csd/callmode.dex app_process / CallMode 2 ${1:-4} >/dev/null 2>&1 &
sleep 9
kill -CONT $q
wait
sleep 3
echo "HAL before $h after-stall $p now $(pidof android.hardware.audio.service); audioserver aborts: $(logcat -d -b crash | grep -c 'TimeCheck timeout')"
logcat -d -v monotonic | grep -E "csd-client-floss|select_devices|TimeCheck|Requested dump" | cut -c1-140 | head -20
