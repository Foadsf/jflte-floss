/*
 * qcks.c - Clean-room MDM9215 kickstart daemon.
 *
 * Boot flow (the PARENT keeps /dev/mdm open for its entire lifetime;
 * qcks must NEVER keep /dev/ks_hsic_bridge open -- ksb_open() is exclusive):
 *
 *   1. open /dev/mdm (blocking O_RDWR), keep it forever.
 *   2. WAKE_CHARM (ioctl 0xcc01) via a fork+timeout child until success.
 *   3. poll access("/dev/ks_hsic_bridge", F_OK) until the bridge appears.
 *   4. fork + exec ks with all -s <id>:<path> mappings (boot images from
 *      /firmware-mdm/image/, EFS images from /data/qcks/ per SAHARA_GROUND_TRUTH).
 *   5. waitpid(ks): exit(0) => Sahara OK (IMAGE_TX_COMPLETE / DONE_RESP status 1).
 *      On failure: sleep 2s, re-WAKE_CHARM, retry (max 3 attempts).
 *   6. NORMAL_BOOT_DONE (ioctl 0x4004cc05) on /dev/mdm -- NEVER on failure.
 *   7. poll access("/dev/efs_hsic_bridge", F_OK) until it appears.
 *   8. fork + exec efsks -p /dev/efs_hsic_bridge -w <by-name> -l
 *   9. stay resident in the kernel's subsystem-restart (SSR) loop:
 *      block in WAIT_FOR_RESTART; on CHARM_NORMAL_BOOT the kernel has
 *      already re-powered the MDM, so reload images with ks (no extra
 *      WAKE_CHARM) and answer NORMAL_BOOT_DONE; on CHARM_RAM_DUMPS answer
 *      RAM_DUMP_DONE. The kernel waits MDM_BOOT_TIMEOUT (60 s) for this and
 *      panics ("Failed to powerup external_modem!") if nobody answers.
 *
 * ioctl contract source (GPL, FLOSS): LineageOS android_kernel_samsung_jf
 * lineage-18.1, include/linux/msm_charm.h and arch/arm/mach-msm/mdm_common.c
 * (mdm_modem_ioctl, mdm_subsys_powerup, mdm_subsys_ramdumps).
 *
 * 3 bounded Sahara attempts; a dead MDM can never hang qcks forever.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

typedef __UINT8_TYPE__   uint8_t;
typedef __UINT32_TYPE__  uint32_t;
typedef __INT32_TYPE__   int32_t;
typedef __INT32_TYPE__   pid_t;
typedef __SIZE_TYPE__    size_t;
typedef __INT32_TYPE__   ssize_t;
typedef __INT32_TYPE__   off_t;
typedef long   time_t;
#define NULL ((void *)0)

#define O_RDONLY  0x00000000
#define O_RDWR    0x00000002
#define O_CREAT   0x00000040
#define O_TRUNC   0x00000200
#define F_OK      0x00

/* msm_charm.h: CHARM_CODE 0xCC */
#define IOCTL_WAKE_CHARM       0xcc01ul      /* _IO (0xCC, 1)      */
#define IOCTL_NORMAL_BOOT_DONE 0x4004cc05ul  /* _IOW(0xCC, 5, int) */
#define IOCTL_RAM_DUMP_DONE    0x4004cc06ul  /* _IOW(0xCC, 6, int) */
#define IOCTL_WAIT_FOR_RESTART 0x8004cc07ul  /* _IOR(0xCC, 7, int) */
#define CHARM_NORMAL_BOOT      0
#define CHARM_RAM_DUMPS        1

extern int     open(const char *, int, ...);
extern int     close(int);
extern int     ioctl(int, unsigned long, ...);
extern int     access(const char *, int);
extern int     mkdir(const char *, unsigned int);
extern ssize_t read(int, void *, size_t);
extern ssize_t write(int, const void *, size_t);
extern pid_t   fork(void);
extern int     execve(const char *, char * const *, char * const *);
extern int     waitpid(pid_t, int *, int);
extern int     usleep(unsigned long);
extern unsigned int sleep(unsigned int);
extern int     __android_log_print(int, const char *, const char *, ...);
extern int     strcmp(const char *, const char *);
extern int     atoi(const char *);
extern time_t  time(time_t *);
extern int     getopt(int, char * const *, const char *);
extern char   *optarg;
extern int     optind;
__attribute__((noreturn)) extern void _exit(int);
extern int kill(int, int);

#define WIFEXITED(s) (((s) & 0xff) == 0)
#define WEXITSTATUS(s) (((s) >> 8) & 0xff)

#define LOG_TAG "kickstart-qcks"
#define LOG_INFO  3
#define LOG_ERROR 6

typedef __builtin_va_list va_list;
#define va_start(ap, p) __builtin_va_start(ap, p)
#define va_end(ap)   __builtin_va_end(ap)
#define va_arg(ap, t) __builtin_va_arg(ap, t)

static int q_vsnprintf(char *buf, size_t len, const char *fmt, va_list ap);

static void q_logf(int prio, const char *fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    q_vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    __android_log_print(prio, LOG_TAG, "%s", buf);
}

/* ---- tiny vsnprintf (%d %u %x %s %c %%) ---------------------------------- */
static int q_vsnprintf(char *buf, size_t len, const char *fmt, va_list ap) {
    size_t pos = 0;
    while (*fmt != '\0' && pos + 1u < len) {
        if (*fmt != '%') { buf[pos++] = *fmt++; continue; }
        fmt++;
        if (*fmt == '%') { buf[pos++] = '%'; fmt++; continue; }
        if (*fmt == '\0') break;
        while (*fmt == '#' || *fmt == '0' || *fmt == '-' || *fmt == ' ' ||
               *fmt == '+')
            fmt++;
        while (*fmt >= '0' && *fmt <= '9') fmt++;
        if (*fmt == '.') { fmt++; while (*fmt >= '0' && *fmt <= '9') fmt++; }
        while (*fmt == 'l' || *fmt == 'h' || *fmt == 'L' || *fmt == 'j' ||
               *fmt == 'z' || *fmt == 't')
            fmt++;
        {
            char spec = *fmt;
            if (spec != '\0') fmt++;
            int is_signed = 0;
            uint32_t mag = 0;
            if (spec == 'd' || spec == 'i') {
                int32_t num = va_arg(ap, int);
                if (num < 0) { is_signed = 1; mag = (uint32_t)(-(num + 1)) + 1u; }
                else mag = (uint32_t)num;
            } else if (spec == 'u' || spec == 'x' || spec == 'X') {
                mag = va_arg(ap, unsigned int);
            } else if (spec == 's') {
                const char *s = va_arg(ap, const char *);
                if (!s) s = "(null)";
                while (*s != '\0' && pos + 1u < len) buf[pos++] = *s++;
                continue;
            } else if (spec == 'c') {
                buf[pos++] = (char)va_arg(ap, int);
                continue;
            } else {
                buf[pos++] = '?';
                continue;
            }
            {
                uint32_t base = (spec == 'x' || spec == 'X') ? 16u : 10u;
                char tmp[24];
                int tpos = 0;
                uint32_t m = mag;
                if (m == 0u) { tmp[tpos++] = '0'; }
                else {
                    while (m > 0u) {
                        uint32_t dq = m / base;
                        uint32_t dr = m - dq * base;
                        tmp[tpos++] =
                            (dr < 10u) ? (char)('0' + (int)dr)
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
    else if (len > 0u) buf[len - 1u] = '\0';
    return (int)pos;
}

static int q_snprintf(char *buf, size_t len, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int n = q_vsnprintf(buf, len, fmt, ap);
    va_end(ap);
    return n;
}

/* ---- Sahara image table (IDs + paths per SAHARA_GROUND_TRUTH.txt) -------- */
typedef struct { uint32_t id; const char *path; } q_image_t;

static const q_image_t q_images[] = {
    {  2u, "/firmware-mdm/image/amss.mbn" },
    {  6u, "/firmware-mdm/image/apps.mbn" },
    {  8u, "/firmware-mdm/image/dsp1.mbn" },
    { 11u, "/firmware-mdm/image/osbl.mbn" },
    { 12u, "/firmware-mdm/image/dsp2.mbn" },
    { 21u, "/firmware-mdm/image/sbl1.mbn" },
    { 22u, "/firmware-mdm/image/sbl2.mbn" },
    { 23u, "/firmware-mdm/image/rpm.mbn" },
    { 28u, "/firmware-mdm/image/dsp3.mbn" },
    { 16u, "/data/qcks/efs1.bin" },
    { 17u, "/data/qcks/efs2.bin" },
    { 20u, "/data/qcks/efs3.bin" },
    { 29u, "/data/qcks/acdb.bin" }
};
#define Q_NIMAGES (sizeof(q_images) / sizeof(q_images[0]))

/* ---- WAKE_CHARM via fork+timeout child (never hangs on a dead MDM) ------- */
static int q_wake_with_deadline(int mfd, int deadline_sec) {
    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        int rc = ioctl(mfd, IOCTL_WAKE_CHARM, 0);
        _exit(rc == 0 ? 0 : 1);
    }
    time_t start = time(NULL);
    for (;;) {
        int status = 0;
        pid_t w = waitpid(pid, &status, 1); /* WNOHANG */
        if (w == pid) {
            return WIFEXITED(status) && WEXITSTATUS(status) == 0 ? 0 : -1;
        }
        if ((long)(time(NULL) - start) >= (long)deadline_sec) {
            kill(pid, 9);
            waitpid(pid, &status, 0);
            q_logf(LOG_ERROR, "qcks: WAKE_CHARM timed out after %ds", deadline_sec);
            return -1;
        }
        usleep(200000u);
    }
}


/* ---- reap all already-reaped children ------------------------------------ */
static void q_reap(void) {
    int status = 0;
    while (waitpid(-1, &status, 1) > 0) { /* WNOHANG */ }
}

/* ---- q_prepend: build /data/qcks/efsN.bin + acdb.bin ----------------------
 * Each .bin = 40-byte .mbn header prepended to the raw EFS partition dump.
 * mkdir ignores EEXIST; files are never unlinked. Best-effort: logs errors
 * but never aborts boot (ks simply cannot serve images whose .bin is absent). */
static int q_write_all(int fd, const void *vbuf, size_t n) {
    const uint8_t *buf = (const uint8_t *)vbuf;
    size_t w = 0;
    while (w < n) {
        ssize_t nr = write(fd, buf + w, n - w);
        if (nr <= 0) return -1;
        w += (size_t)nr;
    }
    return 0;
}

static int q_prepend_one(const char *hdr_path, const char *part_path,
                         const char *out_path) {
    int hfd = open(hdr_path, O_RDONLY);
    if (hfd < 0) return -1;
    uint8_t hdr[40];
    ssize_t nr = read(hfd, hdr, sizeof(hdr));
    close(hfd);
    if (nr != (ssize_t)sizeof(hdr)) return -1;

    int pfd = open(part_path, O_RDONLY);
    if (pfd < 0) return -1;

    int ofd = open(out_path, O_RDWR | O_CREAT | O_TRUNC, 0666u);
    if (ofd < 0) { close(pfd); return -1; }

    if (q_write_all(ofd, hdr, sizeof(hdr)) < 0) { close(pfd); close(ofd); return -1; }

    uint8_t buf[4096];
    ssize_t got;
    while ((got = read(pfd, buf, sizeof(buf))) > 0) {
        if (q_write_all(ofd, buf, (size_t)got) < 0) { close(pfd); close(ofd); return -1; }
    }
    close(pfd);
    if (close(ofd) < 0) return -1;
    return 0;
}

static void q_prepend(void) {
    (void)mkdir("/data/qcks/", 0771u); /* ignore EEXIST */
    int ok = 1;
    for (unsigned int n = 1u; n <= 3u; n++) {
        char hdr[64], part[96], out[96];
        q_snprintf(hdr, sizeof(hdr), "/firmware-mdm/image/efs%u.mbn", n);
        q_snprintf(part, sizeof(part), "/dev/block/platform/msm_sdcc.1/by-name/m9kefs%u", n);
        q_snprintf(out, sizeof(out), "/data/qcks/efs%u.bin", n);
        if (q_prepend_one(hdr, part, out) < 0) {
            q_snprintf(part, sizeof(part), "/dev/mmcblk0p%u", 12u + n);
            if (q_prepend_one(hdr, part, out) < 0) {
                q_logf(LOG_ERROR, "qcks: prepend efs%u failed", n);
                ok = 0;
            }
        }
    }
    {
        char hdr[64], img[96], out[64];
        q_snprintf(hdr, sizeof(hdr), "/firmware-mdm/image/acdb.mbn");
        q_snprintf(img, sizeof(img), "/firmware-mdm/image/mdm_acdb.img");
        q_snprintf(out, sizeof(out), "/data/qcks/acdb.bin");
        if (q_prepend_one(hdr, img, out) < 0) {
            q_logf(LOG_ERROR, "qcks: prepend acdb failed");
            ok = 0;
        }
    }
    q_logf(LOG_INFO, "qcks: EFS prepend %s", ok ? "done" : "completed with errors");
}

/* ---- run one ks Sahara session; 0 on success ----------------------------- */
static int q_run_ks(void) {
    char spec_buf[Q_NIMAGES][128];
    char *args[8 + Q_NIMAGES * 2 + 2];
    int na = 0;
    args[na++] = (char *)"/system/vendor/bin/ks";
    args[na++] = (char *)"-w"; args[na++] = (char *)"/data/qcks";
    args[na++] = (char *)"-p"; args[na++] = (char *)"/dev/ks_hsic_bridge";
    args[na++] = (char *)"-t"; args[na++] = (char *)"30";
    args[na++] = (char *)"-r"; args[na++] = (char *)"21";
    for (unsigned int i = 0; i < Q_NIMAGES; i++) {
        q_snprintf(spec_buf[i], sizeof(spec_buf[i]), "%u:%s",
                    q_images[i].id, q_images[i].path);
        args[na++] = (char *)"-s";
        args[na++] = spec_buf[i];
    }
    args[na++] = NULL;

    q_logf(LOG_INFO, "qcks: launching ks for Sahara boot");
    pid_t pid = fork();
    if (pid < 0) {
        q_logf(LOG_ERROR, "qcks: fork failed");
        return -1;
    }
    if (pid == 0) {
        execve((char *)"/system/vendor/bin/ks", args, (char * const *)NULL);
        q_logf(LOG_ERROR, "qcks: execve ks failed");
        _exit(127);
    }
    int status = 0;
    pid_t w = waitpid(pid, &status, 0);
    if (w == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0) {
        q_logf(LOG_INFO, "qcks: ks exited 0 (Sahara boot OK)");
        return 0;
    }
    q_logf(LOG_ERROR, "qcks: ks failed (w=%d status=%d)", (int)w, status);
    return -1;
}

/* ---- wait up to tenths*100ms for a device node -------------------------- */
static int q_wait_node(const char *path, int tenths) {
    for (int r = 0; r < tenths; r++) {
        if (access(path, F_OK) == 0) return 0;
        usleep(100000u);
    }
    return access(path, F_OK) == 0 ? 0 : -1;
}

/* ---- spawn efsks EFS daemon --------------------------------------------- */
static pid_t q_spawn_efsks(const char *efsks_bin) {
    char *eargv[8];
    eargv[0] = (char *)efsks_bin;
    eargv[1] = (char *)"-p";
    eargv[2] = (char *)"/dev/efs_hsic_bridge";
    eargv[3] = (char *)"-w";
    eargv[4] = (char *)"/dev/block/platform/msm_sdcc.1/by-name/";
    eargv[5] = NULL;
    pid_t epid = fork();
    if (epid == 0) {
        execve((char *)efsks_bin, eargv, (char * const *)NULL);
        _exit(127);
    }
    q_logf(LOG_INFO, "qcks: efsks EFS daemon spawned pid=%d", (int)epid);
    return epid;
}

/* ---- kernel SSR service loop (never returns) -----------------------------
 * mdm_subsys_powerup(): power_on_mdm_cb(); boot_type = CHARM_NORMAL_BOOT;
 * complete(mdm_needs_reload); wait <= 60 s for NORMAL_BOOT_DONE.
 * mdm_subsys_ramdumps(): boot_type = CHARM_RAM_DUMPS; complete(...);
 * wait for RAM_DUMP_DONE. Both are woken through WAIT_FOR_RESTART. */
static void q_ssr_loop(int mfd, const char *efsks_bin, pid_t epid) {
    for (;;) {
        int boot_type = -1;
        q_logf(LOG_INFO, "qcks: waiting in WAIT_FOR_RESTART");
        int rc = ioctl(mfd, IOCTL_WAIT_FOR_RESTART, &boot_type);
        if (rc < 0) {
            /* interrupted wait (-EINTR) or transient error: retry */
            q_logf(LOG_ERROR, "qcks: WAIT_FOR_RESTART rc=%d; retrying", rc);
            sleep(1u);
            continue;
        }
        time_t t0 = time(NULL);
        q_logf(LOG_INFO, "qcks: MDM restart requested, boot_type=%d", boot_type);

        if (boot_type == CHARM_RAM_DUMPS) {
            /* No ramdump collector implemented: report done so the kernel
             * proceeds to power the MDM down and back up (next wake is a
             * CHARM_NORMAL_BOOT). */
            int st = 0;
            rc = ioctl(mfd, IOCTL_RAM_DUMP_DONE, &st);
            q_logf(LOG_INFO, "qcks: RAM_DUMP_DONE(no dumps) rc=%d", rc);
            continue;
        }

        /* CHARM_NORMAL_BOOT: the HSIC link was torn down; efsks' fd is dead. */
        if (epid > 0) {
            kill(epid, 9);
            waitpid(epid, NULL, 0);
            epid = -1;
        }
        q_reap();

        int ok = -1;
        if (q_wait_node("/dev/ks_hsic_bridge", 150) == 0) {
            ok = q_run_ks();
        } else {
            q_logf(LOG_ERROR, "qcks: ks bridge absent after restart");
        }
        int nb = ok == 0 ? 0 : 1; /* status!=0 => kernel records -EIO */
        rc = ioctl(mfd, IOCTL_NORMAL_BOOT_DONE, &nb);
        q_logf(LOG_INFO, "qcks: restart reload %s in %ds; NORMAL_BOOT_DONE(%d) rc=%d",
               ok == 0 ? "OK" : "FAILED", (int)(time(NULL) - t0), nb, rc);
        if (ok == 0)
            epid = q_spawn_efsks(efsks_bin);
    }
}

/* ---- main ---------------------------------------------------------------- */
int main(int argc, char **argv) {
    const char *efsks_bin = "/system/vendor/bin/efsks";
    const char *pathtoimages = "/firmware-mdm/image/";
    int timeout_sec = 30;
    int max_attempts = 3;
    int ch;

    while ((ch = getopt(argc, argv, "d:s:i:r:1:2:3:e:")) != -1) {
        switch (ch) {
        case 'd': /* efsraw path (stored for logging only) */ break;
        case 's': /* save path (kept for compat; ks uses -s paths) */ break;
        case 'i': pathtoimages = optarg; break;
        case 'r': timeout_sec = atoi(optarg); break;
        case '1': case '2': case '3': /* efs partition override (compat) */ break;
        case 'e': efsks_bin = optarg; break;
        default:
            q_logf(LOG_ERROR, "qcks: unknown or malformed option");
            _exit(2);
        }
    }

    q_logf(LOG_INFO, "qcks starting (pathtoimages=%s efsks_bin=%s timeout=%d max_attempts=%d)",
           pathtoimages, efsks_bin, timeout_sec, max_attempts);

    /* ---- build /data/qcks/efsN.bin + acdb.bin before Sahara ------------- */
    q_prepend();

    /* ---- /dev/mdm stays open in the parent for the whole lifetime ------- */
    int mfd = open("/dev/mdm", O_RDWR);
    if (mfd < 0) {
        q_logf(LOG_ERROR, "qcks: cannot open /dev/mdm");
        _exit(1);
    }

    /* ---- wake the modem ------------------------------------------------- */
    int woke = 0;
    for (int try = 0; try < 3 && !woke; try++) {
        if (q_wake_with_deadline(mfd, 5) == 0) { woke = 1; break; }
        usleep(500000u);
    }
    if (!woke) {
        q_logf(LOG_ERROR, "qcks: WAKE_CHARM never succeeded (MDM unresponsive)");
        close(mfd);
        _exit(1);
    }
    q_logf(LOG_INFO, "qcks: WAKE_CHARM succeeded");
    usleep(2000000u); /* 2s settle after wake */

    /* ---- wait for /dev/ks_hsic_bridge to appear -------------------------- */
    for (int r = 0; r < 50; r++) {
        if (access("/dev/ks_hsic_bridge", F_OK) == 0) break;
        usleep(200000u);
    }
    if (access("/dev/ks_hsic_bridge", F_OK) != 0) {
        q_logf(LOG_ERROR, "qcks: /dev/ks_hsic_bridge never appeared");
        close(mfd);
        _exit(1);
    }
    q_logf(LOG_INFO, "qcks: /dev/ks_hsic_bridge present");

    q_reap();

    /* ---- Sahara boot-image transfer (bounded 3 attempts) ----------------- */
    int sahara_ok = 0;
    for (int attempt = 0; attempt < max_attempts && !sahara_ok; attempt++) {
        q_logf(LOG_INFO, "qcks: Sahara attempt %d/%d", attempt + 1, max_attempts);

        int woke2 = 0;
        for (int try = 0; try < 3 && !woke2; try++) {
            if (q_wake_with_deadline(mfd, 5) == 0) { woke2 = 1; break; }
            usleep(500000u);
        }
        if (!woke2) {
            q_logf(LOG_ERROR, "qcks: WAKE_CHARM failed on attempt %d", attempt + 1);
            sleep(2u);
            continue;
        }
        usleep(2000000u);
        q_reap();

        if (q_run_ks() == 0)
            sahara_ok = 1;
        else
            sleep(2u);
    }

    if (!sahara_ok) {
        q_logf(LOG_ERROR, "qcks: Sahara boot failed after %d attempts; "
                 "NORMAL_BOOT_DONE NOT sent", max_attempts);
        close(mfd);
        _exit(1);
    }

    q_logf(LOG_INFO, "qcks: spawning efsks EFS daemon");
    pid_t epid = q_spawn_efsks(efsks_bin);

    /* ---- NORMAL_BOOT_DONE only after ks exited 0 ------------------------ */
    int nb_arg = 0;
    int rc = ioctl(mfd, IOCTL_NORMAL_BOOT_DONE, &nb_arg);
    q_logf(LOG_INFO, "qcks: NORMAL_BOOT_DONE rc=%d nb_arg=%d", rc, nb_arg);
    if (rc < 0 || nb_arg != 0) {
        q_logf(LOG_ERROR, "qcks: NORMAL_BOOT_DONE not accepted (rc=%d nb_arg=%d)",
               rc, nb_arg);
        close(mfd);
        _exit(1);
    }
    if (q_wait_node("/dev/efs_hsic_bridge", 100) != 0)
        q_logf(LOG_ERROR, "qcks: /dev/efs_hsic_bridge not present 10s after boot");

    /* ---- stay resident servicing kernel subsystem restarts --------------- */
    q_ssr_loop(mfd, efsks_bin, epid);
    /* not reached */
    close(mfd);
    _exit(0);
}
