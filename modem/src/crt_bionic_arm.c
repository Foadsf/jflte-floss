/*
 * crt_bionic_arm.c - Freestanding C11 ARMv7 PIE `_start` -> `__libc_init` shim.
 *
 * Provides the Bionic startup entry point used by the clean-room WP3B-1 MDM
 * daemons (ks, qcks, efsks). `_start` reads argc/argv off the entry stack
 * (r0 = sp, pointer to argc), loads `main`'s Thumb address via a PIC-safe
 * PC-relative literal pool (adr + ldr + add; no R_ARM_ABS32 relocation), then
 * branches to __libc_init(argc, argv, main_entry, preinit_array).
 *
 * The pre-init array is a real (non-NULL) pointer to {NULL, NULL, NULL} because
 * Bionic __libc_init dereferences preinit_array[2].
 *
 * Clean-room: written fresh for WP3B-1; no proprietary source read or copied.
 *
 * Built as part of each PIE executable with:
 *   clang -target armv7a-linux-androideabi30 ... -c crt_bionic_arm.c
 *
 * SPDX-License-Identifier: Apache-2.0
 */

extern int main(int argc, char **argv);
extern int __libc_init(int argc, char **argv, void (*main_entry)(void), void **preinit_array);
__attribute__((noreturn)) extern void _exit(int status);

__asm__(
    ".syntax unified\n"
    ".thumb\n"
    ".thumb_func\n"
    ".globl _start\n"
    ".type _start, %function\n"
    "_start:\n"
    "   mov r0, sp\n"          /* r0 = pointer to argc on stack (__libc_init reads *sp) */
    "   mov r1, sp\n"          /* r1 = argv (recomputed internally by __libc_init) */
    "   adr r3, .Lpreinit\n"   /* r3 = preinit_array (PC-relative, PIC-safe) */
    "   adr r4, .Lmainoff\n"   /* r4 = address of main's literal (PC-relative, PIC-safe) */
    "   ldr r2, [r4]\n"        /* r2 = main - .Lmainoff */
    "   add r2, r2, r4\n"      /* r2 = main (Thumb address, bit0 set) */
    "   bl __libc_init\n"
    "   bl _exit\n"
    "   .align 2\n"
    ".Lpreinit:\n"
    "   .word 0, 0, 0\n"       /* pre-init array[] = {NULL,NULL,NULL} */
    ".Lmainoff:\n"
    "   .word main - .Lmainoff\n"
    ".size _start, .-_start\n"
);
