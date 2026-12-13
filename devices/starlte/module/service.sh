#!/system/bin/sh
# SPDX-License-Identifier: Apache-2.0
# The keymaster starts before /data is mounted (vold needs it to unlock
# /data), so it loads the stock libMcClient.so before Magisk can mount this
# module's copy. Once boot has completed, restart it on the free library,
# then restart keystore2, which otherwise keeps the dead keymaster handle.
until [ "$(getprop sys.boot_completed)" = 1 ]; do sleep 2; done
sleep 5
km=android.hardware.keymaster@3.0-service
vdev=$(stat -c %d /vendor/etc)
pid=$(pidof $km)
[ -n "$pid" ] || exit 0
# Is the mapped libMcClient.so the stock one (on the vendor partition)?
stock=0
for f in /proc/$pid/map_files/*; do
    case "$(readlink "$f")" in
        */libMcClient.so) [ "$(stat -L -c %d "$f")" = "$vdev" ] && stock=1; break ;;
    esac
done
[ $stock = 1 ] || exit 0
kill "$pid"
for i in 1 2 3 4 5 6 7 8 9 10; do
    sleep 1
    new=$(pidof $km)
    [ -n "$new" ] && [ "$new" != "$pid" ] && break
done
sleep 2
kill "$(pidof keystore2)"
log -t floss-starlte "keymaster and keystore2 restarted on the free libMcClient"
