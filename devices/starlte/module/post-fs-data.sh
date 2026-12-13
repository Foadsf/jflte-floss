#!/system/bin/sh
# SPDX-License-Identifier: Apache-2.0
# init starts the TEE daemon (service "mobicore") in post-fs, before Magisk
# mounts module files. Swap in the free daemon now, while boot is blocked
# and before the fingerprint, gatekeeper and DRM services start. Only the
# keymaster and the kernel have opened TEE sessions by now; those live in
# the kernel driver and survive the restart.
# The copy goes to a tmpfs: /data is mounted nosuid, which would stop init
# from starting the daemon in its SELinux domain.
MODDIR=${0%/*}
D=/mnt/floss-starlte
mkdir -p $D
mount -t tmpfs -o mode=0755 tmpfs $D || exit 0
cp "$MODDIR/system/vendor/bin/mcDriverDaemon" $D/mcDriverDaemon || exit 0
chown 0:2000 $D/mcDriverDaemon
chmod 0755 $D/mcDriverDaemon
chcon u:object_r:tee_exec:s0 $D/mcDriverDaemon || exit 0
stop mobicore
mount -o bind $D/mcDriverDaemon /vendor/bin/mcDriverDaemon
start mobicore
log -t floss-starlte "mobicore restarted with the free mcDriverDaemon"
