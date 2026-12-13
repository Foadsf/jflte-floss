/*
 * qcks_test.c - Isolation test: WAKE_CHARM + NORMAL_BOOT_DONE only,
 * no efsks/ks Sahara session. Waits 60s after NORMAL_BOOT_DONE so we
 * can observe whether the mdm leaves download mode / baseband appears.
 * Links ONLY libc.so + liblog.so. Freestanding C11 ARMv7 PIE.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
typedef __UINT8_TYPE__   uint8_t;
typedef __UINT32_TYPE__  uint32_t;
typedef __INT32_TYPE__   int32_t;
typedef __INT32_TYPE__   pid_t;
typedef __SIZE_TYPE__    size_t;
#define NULL ((void *)0)

#define O_RDWR   0x00000002

extern int     open(const char *, int);
extern int     close(int);
extern int     ioctl(int, unsigned long, ...);
extern int     usleep(unsigned long);
extern unsigned int sleep(unsigned int);
extern int     __android_log_print(int, const char *, const char *, ...);
__attribute__((noreturn)) extern void _exit(int);

typedef __builtin_va_list va_list;
#define va_start(ap, p) __builtin_va_start(ap, p)
#define va_end(ap) __builtin_va_end(ap)
#define va_arg(ap, t) __builtin_va_arg(ap, t)

static int q_vsnprintf(char *buf, size_t len, const char *fmt, va_list ap);

#define LOG_TAG "kickstart-qcks-test"
#define LOG_INFO  3
#define LOG_ERROR 6

static void q_logf(int prio, const char *fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    q_vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    __android_log_print(prio, LOG_TAG, "%s", buf);
}

static void q_udivmod(uint32_t n, uint32_t base, uint32_t *q, uint32_t *r) {
    uint32_t quot = 0, rem = 0;
    int i;
    for (i = 31; i >= 0; i--) {
        rem = (rem << 1) | ((n >> (uint32_t)i) & 1u);
        if (rem >= base) { rem -= base; quot |= (1u << (uint32_t)i); }
    }
    if (q) *q = quot;
    if (r) *r = rem;
}

static int q_vsnprintf(char *buf, size_t len, const char *fmt, va_list ap) {
    size_t pos = 0;
    while (*fmt && pos + 1u < len) {
        if (*fmt != '%') { buf[pos++] = *fmt++; continue; }
        fmt++;
        if (*fmt == '%') { buf[pos++] = '%'; fmt++; continue; }
        if (*fmt == '\0') break;
        fmt++;
        while (*fmt=='l'||*fmt=='h'||*fmt=='L'||*fmt=='j'||*fmt=='z'||*fmt=='t') fmt++;
        {
            uint32_t un = 0; int is_signed = 0; uint32_t mag = 0;
            if (*fmt == 'd' || *fmt == 'i') {
                int32_t num = va_arg(ap, int);
                if (num < 0) { is_signed = 1; mag = (uint32_t)(-(num + 1)) + 1u; }
                else mag = (uint32_t)num;
                un = mag;
            } else if (*fmt == 'u' || *fmt == 'x' || *fmt == 'X') {
                un = va_arg(ap, unsigned int); mag = un;
            } else if (*fmt == 's') {
                const char *s = va_arg(ap, const char *);
                if (!s) s = "(null)";
                while (*s && pos + 1u < len) buf[pos++] = *s++;
                fmt++;
                continue;
            } else if (*fmt == 'c') {
                buf[pos++] = (char)va_arg(ap, int); fmt++; continue;
            } else { buf[pos++] = '?'; fmt++; continue; }
            {
                uint32_t base = (*(fmt - 1) == 'x' || *(fmt - 1) == 'X') ? 16u : 10u;
                char tmp[24]; int tpos = 0;
                uint32_t m = mag;
                if (m == 0) { tmp[tpos++] = '0'; }
                else {
                    while (m > 0u) {
                        uint32_t dq, dr;
                        q_udivmod(m, base, &dq, &dr);
                        tmp[tpos++] = (dr < 10u) ? (char)('0' + (int)dr)
                                                 : (char)('a' + (int)(dr - 10u));
                        m = dq;
                    }
                }
                if (is_signed) tmp[tpos++] = '-';
                while (tpos > 0 && pos + 1u < len) buf[pos++] = tmp[--tpos];
            }
        }
    }
    if (pos < len) buf[pos] = '\0';
    else if (len) buf[len - 1] = '\0';
    return (int)pos;
}

int main(int argc, char **argv) {
    (void)argc; (void)argv;
    q_logf(LOG_INFO, "qcks_test: WAKE_CHARM + NORMAL_BOOT_DONE only, no Sahara");

    int fd = open("/dev/mdm", O_RDWR);
    if (fd < 0) { q_logf(LOG_ERROR, "cannot open /dev/mdm"); _exit(1); }

    int tries, wake_rc = -1;
    for (tries = 0; tries < 30; tries++) {
        wake_rc = ioctl(fd, 0xcc01ul, 0);
        if (wake_rc == 0) break;
        usleep(500000u);
    }
    q_logf(LOG_INFO, "WAKE_CHARM rc=%d tries=%d", wake_rc, tries);
    usleep(2000000u);

    unsigned long nb_arg = 0xdeadbeeful;
    int nb_rc = ioctl(fd, 0x4004cc05ul, &nb_arg);
    q_logf(LOG_INFO, "NORMAL_BOOT_DONE rc=%d nb_arg=%lu", nb_rc, nb_arg);

    unsigned long state = 0;
    int s7 = ioctl(fd, 0x8004cc07ul, &state);
    q_logf(LOG_INFO, "0x8004cc07 rc=%d state=%lu", s7, state);

    close(fd);

    q_logf(LOG_INFO, "qcks_test: waiting 60s for mdm to leave download mode");
    sleep(60u);
    q_logf(LOG_INFO, "qcks_test: done waiting");
    _exit(0);
}
