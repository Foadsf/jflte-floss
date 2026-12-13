/*
 * mdm_force_ssr.c - test tool: ask the kernel to restart the external modem.
 *
 * Issues USER_FORCE_CRASH (_IOW(0xCC, 11, int)) on /dev/mdm. In the jf kernel
 * (LineageOS android_kernel_samsung_jf lineage-18.1, mdm_common.c) this calls
 * mdm_force_crash() -> mdm_start_ssr() -> subsystem_restart_dev(). The case
 * falls through to `default`, so the ioctl itself returns -EINVAL even though
 * the restart was started; the caller must judge success from the system.
 *
 * Used by a forced-restart test as a negative control for qcks' restart
 * handling: without a WAIT_FOR_RESTART servicer the kernel panics 60 s later.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
extern int open(const char *, int, ...);
extern int ioctl(int, unsigned long, ...);
extern int close(int);
__attribute__((noreturn)) extern void _exit(int);

#define O_RDWR 0x2
#define USER_FORCE_CRASH 0x4004cc0bul

int main(void) {
    int fd = open("/dev/mdm", O_RDWR);
    if (fd < 0) _exit(2);
    int arg = 0;
    (void)ioctl(fd, USER_FORCE_CRASH, &arg);
    close(fd);
    _exit(0);
}
