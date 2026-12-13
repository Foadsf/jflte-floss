/*
 * runas_camera.c - exec a program with the identity init gives
 * vendor.qcamerasvr (vendor/etc/init/hw/init.qcom.rc: user camera,
 * group camera system inet input graphics), so sockets and files it creates
 * have the ownership its clients expect. Must be started as root.
 * Usage: runas_camera <program> [args...]
 * SPDX-License-Identifier: GPL-2.0-only
 */
#include <fcntl.h>
#include <grp.h>
#include <string.h>
#include <stdio.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    /* camera=1006; system=1000, graphics=1003, input=1004, inet=3003 */
    const gid_t groups[] = { 1000, 1003, 1004, 3003 };
    if (argc < 2) { fprintf(stderr, "usage: %s prog [args]\n", argv[0]); return 2; }
    if (setgroups(sizeof groups / sizeof groups[0], groups) || setgid(1006) || setuid(1006)) {
        perror("drop privileges");
        return 1;
    }
    /* same SELinux domain init uses for the service (exec transition) */
    const char *ctx = "u:r:mm-qcamerad:s0";
    int fd = open("/proc/self/attr/exec", O_WRONLY);
    if (fd < 0 || write(fd, ctx, strlen(ctx)) < 0) perror("attr/exec");
    if (fd >= 0) close(fd);
    execv(argv[1], argv + 1);
    perror("execv");
    return 1;
}
