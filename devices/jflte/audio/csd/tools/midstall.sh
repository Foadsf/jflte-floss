# SPDX-License-Identifier: GPL-2.0-only
# midstall.sh: qmuxd paused during an established call, then a volume change
q=$(pidof qmuxd); h=$(pidof android.hardware.audio.service)
logcat -c
CLASSPATH=/data/local/tmp/csd/callmode.dex app_process / CallMode 2 16 >/dev/null 2>&1 &
until logcat -d -s csd-client-floss | grep -q "state 1 rx"; do sleep 0.2; done
sleep 2
kill -STOP $q
cmd media_session volume --stream 0 --set 2 >/dev/null 2>&1
sleep 4
kill -CONT $q
wait
sleep 3
echo "HAL $h now $(pidof android.hardware.audio.service); audioserver aborts: $(logcat -d -b crash | grep -c 'TimeCheck timeout')"
logcat -d -v monotonic -s csd-client-floss | cut -c1-140 | grep -v '^-'
