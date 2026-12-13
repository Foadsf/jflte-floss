/*
 * ks.c - Clean-room MDM9215 Sahara/EFS server.
 *
 * Sahara v2 handshake (server side; the MDM PBL is the driver):
 *   ST_WAIT_HELLO  <- MDM Hello (cmd 0x01)
 *                  -> HelloResponse (cmd 0x02, plen 0x30)
 *                        +0x08 version=2, +0x0c version_supported=1,
 *                        +0x10 status=0, +0x14 echo PBL mode from Hello body
 *   ST_WAIT_COMMAND: MDM drives READ_DATA (0x03), EndImageTx (0x04),
 *                    MemoryDebug (0x09). Any other command -> RESET + fail.
 *   EndImageTx status==0 -> DONE (0x05) -> await DONE_RESP (0x06):
 *                    status 0 (IMAGE_TX_PENDING) => more images remain,
 *                    re-HELLO on the same link for sbl2/rpm/efs/acdb/dsp/apps.
 *                    status 1 (IMAGE_TX_COMPLETE) => all boot images
 *                    transferred -> close bridge FD and exit(0).
 *   EndImageTx status!=0 -> RESET + fail.
 *   All port reads are poll(POLLIN)-bounded by the -t timeout
 *   (default 30s; -t -1 = infinite poll, used by the EFS daemon).
 *   The bridge is opened blocking O_RDWR|O_NOCTTY (NO O_NONBLOCK,
 *   NO poll(POLLOUT), NO TIOCMBIS/termios). Writes are blocking write()
 *   loops until every byte is sent.
 *
 * CLI (stock getopt string "hp:vnd:s:w:micor:t:lg:"):
 *   -p port        (default /dev/ks_hsic_bridge)
 *   -t timeout     per-read poll timeout seconds (default 30)
 *   -w savepath    (default /data/qcks/)
 *   -s id:file     add Sahara image id->path (repeatable)
 *   -d file        add extra file entry (repeatable, informational)
 *   -m             flag: Sahara mode requested (mode fixed at 21)
 *   -r retry       session retry count (default -1 = infinite)
 *   -l             loop mode: serve Sahara sessions forever (EFS daemon)
 *   -i -g -o -c -n -v: parsed + logged, no-op
 *   -h             usage, exit 0
 *
 * Freestanding C11, links ONLY libc.so + liblog.so. PIE ET_DYN ARMv7 softfp.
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
#define NULL ((void *)0)

#define O_RDWR   0x00000002
#define O_RDONLY 0x00000000
#define O_NOCTTY 0x00000100
#define POLLIN   0x0001
#define POLLERR  0x0008
#define POLLHUP  0x0010
#define POLLNVAL 0x0020
#define ENODEV   19
typedef long   time_t;

/* Sahara v2 commands (wire values) */
#define SAHARA_HELLO           1u
#define SAHARA_HELLO_RESPONSE  2u
#define SAHARA_READ_DATA       3u
#define SAHARA_END_IMAGE_TX    4u
#define SAHARA_DONE            5u
#define SAHARA_RESET           6u
#define SAHARA_DONE_RESP       6u
#define SAHARA_MEMORY_DEBUG    9u
#define SAHARA_MEMORY_READ     0x0Au

/* run_session return codes */
#define KS_SESSION_DONE   0   /* SAHARA_DONE_RESP status == IMAGE_TX_COMPLETE -> exit 0 */
#define KS_SESSION_FAIL   1   /* protocol error */
#define KS_SESSION_DEVGONE 2  /* bridge fd hung up / ENODEV/EIO -> close + reopen */
#define KS_SESSION_FATAL  3   /* EndImageTx status!=0 -> RESET + RESET_RESP + exit(1) */

#define KS_MAX_IMAGES   64
#define KS_MAX_DFILES   16
#define KS_READ_CHUNK   4096u
#define KS_PKT_BUF      4096u   /* one HSIC bulk URB read() per control packet */

extern int     open(const char *, int, ...);
extern int     close(int);
extern ssize_t read(int, void *, size_t);
extern ssize_t write(int, const void *, size_t);
extern off_t   lseek(int, off_t, int);
extern int     poll(void *, unsigned int, int);
extern unsigned int sleep(unsigned int);
extern int     __android_log_print(int, const char *, const char *, ...);
extern void   *malloc(size_t);
extern void    free(void *);
extern void   *memcpy(void *, const void *, size_t);
extern void   *memmove(void *, const void *, size_t);
extern int     strcmp(const char *, const char *);
extern char   *strchr(const char *, int);
extern int     atoi(const char *);
extern int     getopt(int, char * const *, const char *);
extern char   *optarg;
extern time_t  time(time_t *);
extern int     optind;
extern void   *__errno(void);
__attribute__((noreturn)) extern void _exit(int);

typedef struct { int fd; short events; short revents; } ks_pollfd;
typedef __builtin_va_list va_list;
#define va_start(ap, p) __builtin_va_start(ap, p)
#define va_end(ap)   __builtin_va_end(ap)
#define va_arg(ap, t) __builtin_va_arg(ap, t)

static int ks_vsnprintf(char *buf, size_t len, const char *fmt, va_list ap);

#define LOG_TAG "kickstart-ks"
#define LOG_INFO  3
#define LOG_ERROR 6

static void ks_logf(int prio, const char *fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    ks_vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    __android_log_print(prio, LOG_TAG, "%s", buf);
}

static uint32_t ks_rd_le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}
static void ks_wr_le32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
    p[2] = (uint8_t)((v >> 16) & 0xffu);
    p[3] = (uint8_t)((v >> 24) & 0xffu);
}
static void ks_memset(void *dst, int c, size_t n) {
    uint8_t *p = (uint8_t *)dst;
    while (n-- > 0u) *p++ = (uint8_t)c;
}

/* ---- tiny vsnprintf (%d %u %x %s %c %%) ---------------------------------- */
static int ks_vsnprintf(char *buf, size_t len, const char *fmt, va_list ap) {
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

/* ---- image_id -> file table --------------------------------------------- */
typedef struct {
    uint32_t id;
    const char *path;
    int fd;
    uint32_t size;
    int opened;
} ks_image_t;

static ks_image_t ks_images[KS_MAX_IMAGES];
static int ks_nimages = 0;
static const char *ks_dfiles[KS_MAX_DFILES];
static int ks_ndfiles = 0;

static const char *ks_table_lookup(uint32_t id) {
    int i;
    for (i = 0; i < ks_nimages; i++)
        if (ks_images[i].id == id) return ks_images[i].path;
    return NULL;
}

static int ks_table_add(uint32_t id, const char *path) {
    if (ks_nimages >= KS_MAX_IMAGES) return -1;
    if (ks_table_lookup(id) != NULL) return 0;
    ks_images[ks_nimages].id = id;
    ks_images[ks_nimages].path = path;
    ks_images[ks_nimages].fd = -1;
    ks_images[ks_nimages].size = 0;
    ks_images[ks_nimages].opened = 0;
    ks_nimages++;
    return 0;
}

static void ks_table_defaults(void) {
    static const struct { uint32_t id; const char *name; } defaults[] = {
        { 6u,  "apps.mbn" },
        { 8u,  "dsp1.mbn" },
        { 12u, "dsp2.mbn" },
        { 21u, "sbl1.mbn" },
        { 22u, "sbl2.mbn" },
        { 23u, "rpm.mbn" },
        { 28u, "dsp3.mbn" }
    };
    unsigned int i;
    for (i = 0u; i < sizeof(defaults) / sizeof(defaults[0]); i++)
        (void)ks_table_add(defaults[i].id, defaults[i].name);
}

/* ---- port I/O ----------------------------------------------------------- */
/* errno observed by the last ks_rx_ensure() call (set on failure). */
static int ks_read_errno;

/* Coalesced-URB RX buffer: each read() may return several Sahara control
 * packets packed into one HSIC bulk URB. Leftovers are retained across
 * calls so the next ks_read_packet() can consume them without a new syscall.
 */
static uint8_t ks_rxbuf[KS_PKT_BUF];
static size_t  ks_rx_off = 0u;
static size_t  ks_rx_len = 0u;

/* Ensure at least `need` bytes are available in ks_rxbuf starting at
 * ks_rx_off. Returns 0 on success, -1 on failure (ks_read_errno set).
 * poll(POLLIN) only; blocking read() until data arrives or device is gone.
 */
static int ks_rx_ensure(int fd, size_t need, int timeout_ms) {
    if (ks_rx_off > 0) {
        {
            size_t mv = ks_rx_len - ks_rx_off;
            size_t mi = 0;
            while (mi < mv) { ks_rxbuf[mi] = ks_rxbuf[ks_rx_off + mi]; mi++; }
        }
        ks_rx_len -= ks_rx_off;
        ks_rx_off = 0;
    }
    time_t start = time(NULL);
    while (ks_rx_len < need) {
        if (timeout_ms >= 0) {
            long left = (long)timeout_ms - (long)(time(NULL) - start) * 1000L;
            if (left <= 0L) { ks_read_errno = 0; return -1; }           /* deadline */
            ks_pollfd pfd;
            pfd.fd = fd;
            pfd.events = POLLIN;
            pfd.revents = 0;
            int pr = poll(&pfd, 1u, (int)(left > 1000L ? 1000L : left));
            if (pr < 0) { if (*(int *)__errno() == 4) continue; ks_read_errno = *(int *)__errno(); return -1; }
            if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) { ks_read_errno = ENODEV; return -1; } /* device gone */
            if (pr == 0) continue;                                        /* recompute left */
        }
        ssize_t nr = read(fd, ks_rxbuf + ks_rx_len, KS_PKT_BUF - ks_rx_len);
        if (nr < 0) { if (*(int *)__errno() == 4) continue; ks_read_errno = *(int *)__errno(); return -1; } /* EINTR */
        if (nr == 0) { ks_read_errno = ENODEV; return -1; }               /* EOF -> device gone */
        ks_rx_len += (size_t)nr;
    }
    return 0;
}

/* Read one complete Sahara control packet (cmd+plen+body) in a single
 * read() syscall per URB. Coalesced URBs are drained via the rx buffer.
 * Returns plen (>= 8) on success, -1 on failure. pkt must hold KS_PKT_BUF.
 */
static int ks_read_packet(int fd, uint8_t *pkt, size_t cap, int timeout_ms) {
    if (cap < KS_PKT_BUF) { ks_read_errno = 0; return -1; }
    if (ks_rx_ensure(fd, 8u, timeout_ms) != 0) return -1;
    uint32_t cmd  = ks_rd_le32(ks_rxbuf + ks_rx_off + 0);
    uint32_t plen = ks_rd_le32(ks_rxbuf + ks_rx_off + 4);
    if (plen < 8u || plen > 0x4000u) {
        ks_logf(LOG_ERROR, "Sahara bad plen=%u cmd=%u", plen, cmd);
        ks_read_errno = 0;
        return -1;
    }
    if (ks_rx_ensure(fd, plen, timeout_ms) != 0) return -1;
    {
        size_t ci = 0;
        while (ci < plen) { pkt[ci] = ks_rxbuf[ks_rx_off + ci]; ci++; }
    }
    ks_rx_off += plen;
    return (int)plen;
}

/* Atomic single-write() syscall for Sahara control packets.
 * No poll(POLLOUT): the HSIC bridge (Linux 3.4 ksb_poll) never reports
 * POLLOUT, so guarding write() with it deadlocked the HelloResponse.
 * Short write = error (control packet must be sent atomically). */
static int ks_write_packet(int fd, const void *vbuf, size_t n) {
    const uint8_t *buf = (const uint8_t *)vbuf;
    ssize_t nr = write(fd, buf, n);
    if (nr < 0) { if (*(int *)__errno() == 4) nr = write(fd, buf, n); }  /* EINTR: one retry */
    if (nr < 0 || (size_t)nr != n) return -1;
    return 0;
}

/* Blocking write() loop retained only for READ_DATA bulk transfers
 * (chunk size = ReadData length from ks_dec evidence). */
static int ks_write_all(int fd, const void *vbuf, size_t n) {
    const uint8_t *buf = (const uint8_t *)vbuf;
    size_t w = 0;
    while (w < n) {
        ssize_t nr = write(fd, buf + w, n - w);
        if (nr < 0) { if (*(int *)__errno() == 4) continue; return -1; } /* EINTR */
        if (nr == 0) return -1;
        w += (size_t)nr;
    }
    return 0;
}

static void ks_send_reset(int fd) {
    uint8_t rb[8];
    ks_wr_le32(rb + 0, SAHARA_RESET);
    ks_wr_le32(rb + 4, 8u);
    if (ks_write_packet(fd, rb, sizeof(rb)) < 0)
        ks_logf(LOG_ERROR, "RESET write failed");
    ks_logf(LOG_INFO, "sent RESET");
}

static int ks_send_hello_response(int fd, uint32_t pbl_mode) {
    uint8_t resp[0x30];
    ks_memset(resp, 0, sizeof(resp));
    ks_wr_le32(resp + 0x00, SAHARA_HELLO_RESPONSE);
    ks_wr_le32(resp + 0x04, 0x30u);
    ks_wr_le32(resp + 0x08, 2u);                 /* version */
    ks_wr_le32(resp + 0x0c, 1u);                 /* version_supported */
    ks_wr_le32(resp + 0x10, 0u);                 /* status */
    ks_wr_le32(resp + 0x14, pbl_mode);           /* echo PBL mode */
    return ks_write_packet(fd, resp, sizeof(resp));
}

/* ---- READ_DATA server --------------------------------------------------- */
static int ks_serve_read_data(int fd, const char *path,
                              uint32_t offset, uint32_t length, int timeout_ms) {
    (void)timeout_ms;
    int fdf = open(path, O_RDONLY);
    if (fdf < 0) {
        ks_logf(LOG_ERROR, "cannot open %s", path);
        return -1;
    }
    if (offset != 0u) {
        if (lseek(fdf, (off_t)offset, 0) < 0) {
            ks_logf(LOG_ERROR, "lseek %s offset=%u failed", path, offset);
            close(fdf);
            return -1;
        }
    }
    uint8_t buf[KS_READ_CHUNK];
    uint32_t left = length;
    while (left > 0u) {
        uint32_t chunk = left > KS_READ_CHUNK ? KS_READ_CHUNK : left;
        ssize_t nr = read(fdf, buf, chunk);
        if (nr < 0) { if (*(int *)__errno() == 4) continue; break; }
        if (nr == 0) break;
        if (ks_write_all(fd, buf, (size_t)nr) < 0) break;
        left -= (uint32_t)nr;
    }
    /* Pad short reads with zeros so the MDM receives exactly `length` bytes. */
    while (left > 0u) {
        uint32_t chunk = left > KS_READ_CHUNK ? KS_READ_CHUNK : left;
        ks_memset(buf, 0, chunk);
        if (ks_write_all(fd, buf, chunk) < 0) break;
        left -= chunk;
    }
    close(fdf);
    return 0;
}

/* ---- Sahara session state machine --------------------------------------- */
/* returns KS_SESSION_DONE on IMAGE_TX_COMPLETE, KS_SESSION_FAIL on protocol
 * error, KS_SESSION_DEVGONE when the bridge fd disappears mid-session,
 * KS_SESSION_FATAL when EndImageTx status!=0 (RESET + exit(1)). */
static int run_session(int fd, int timeout_ms) {
    int state = 0;              /* 0 = WAIT_HELLO, 1 = WAIT_COMMAND */
    uint32_t pbl_mode = 0;
    int run = 1;
    int image_sessions = 0;
    int hello_retries = 0;      /* re-HELLO attempts after non-Hello first packet */
    int hello_done = 0;         /* Sahara Hello handshake completed */
    uint8_t pkt[KS_PKT_BUF];

    while (run) {
        int plen;
        int is_probe = (state == 0 && !hello_done);
        plen = ks_read_packet(fd, pkt, sizeof(pkt), is_probe ? 3000 : timeout_ms);
        if (plen < 0) {
            if (is_probe) {
                /* MDM silent: host-initiated Sahara Hello (capped retries) */
                if (++hello_retries > 5) {
                    ks_logf(LOG_ERROR, "MDM never sent Hello; giving up");
                    return KS_SESSION_FAIL;
                }
                ks_logf(LOG_INFO, "no Hello from MDM; sending Hello first (retry %d/5)", hello_retries);
                {
                    uint8_t hello[48];
                    ks_memset(hello, 0, sizeof(hello));
                    ks_wr_le32(hello + 0, SAHARA_HELLO);
                    ks_wr_le32(hello + 4, 0x30u);
                    ks_wr_le32(hello + 8, 2u);   /* version */
                    ks_wr_le32(hello + 0xc, 1u);  /* mode */
                    if (ks_write_packet(fd, hello, sizeof(hello)) < 0) return KS_SESSION_FAIL;
                    ks_logf(LOG_INFO, "sent Hello");
                }
                /* loop back: re-probe for the MDM response */
                continue;
            }
            ks_logf(LOG_ERROR, "Sahara packet read failed (state=%d)", state);
            return (ks_read_errno == ENODEV) ? KS_SESSION_DEVGONE : KS_SESSION_FAIL;
        }
        uint32_t cmd  = ks_rd_le32(pkt + 0);
        uint32_t pkplen = ks_rd_le32(pkt + 4);
        size_t body_len = (size_t)(pkplen - 8u);
        uint8_t *body = pkt + 8;

        ks_logf(LOG_INFO, "Sahara cmd=%u plen=%u", cmd, pkplen);

        if (state == 0) {
            if (cmd == SAHARA_HELLO) {
                hello_done = 1;
                /* proceed to Hello handling below */
            } else if (cmd == SAHARA_HELLO_RESPONSE) {
                /* response to our host-initiated Hello */
                ks_logf(LOG_INFO, "HelloResponse accepted");
                state = 1;
                hello_done = 1;
                continue;
            } else if (cmd == SAHARA_END_IMAGE_TX) {
                /* MDM may announce an image complete before the first Hello
                 * (PBL pre-loaded image). Ack with DONE; PENDING => re-HELLO,
                 * COMPLETE => session done. */
                if (body_len < 8u) {
                    ks_logf(LOG_ERROR, "EndImageTx body too small in WAIT_HELLO; sending RESET");
                    ks_send_reset(fd);
                    return KS_SESSION_FAIL;
                }
                uint32_t eoi_image = ks_rd_le32(body + 0);
                uint32_t eoi_status = ks_rd_le32(body + 4);
                ks_logf(LOG_INFO, "unsolicited EndImageTx img=%u status=%u in WAIT_HELLO; sending DONE",
                        eoi_image, eoi_status);
                {
                    uint8_t done[8];
                    ks_wr_le32(done + 0, SAHARA_DONE);
                    ks_wr_le32(done + 4, 8u);
                    if (ks_write_packet(fd, done, sizeof(done)) < 0) return KS_SESSION_FAIL;
                    ks_logf(LOG_INFO, "sent DONE");
                }
                {
                    uint8_t resp[KS_PKT_BUF];
                    int rplen = ks_read_packet(fd, resp, sizeof(resp), 5000);
                    if (rplen < 0) {
                        ks_logf(LOG_ERROR, "no DONE_RESP after unsolicited EndImageTx; failing");
                        return KS_SESSION_DEVGONE;
                    }
                    uint32_t dr_cmd   = ks_rd_le32(resp + 0);
                    uint32_t dr_plen  = ks_rd_le32(resp + 4);
                    uint32_t dr_f0    = (dr_plen >= 12u) ? ks_rd_le32(resp + 8) : 0u;
                    uint32_t dr_f1    = (dr_plen >= 16u) ? ks_rd_le32(resp + 12) : 0u;
                    ks_logf(LOG_INFO, "after-DONE pkt cmd=%u plen=%u f0=%u f1=%u raw %02x%02x%02x%02x-%02x%02x%02x%02x-%02x%02x%02x%02x-%02x%02x%02x%02x",
                            dr_cmd, dr_plen, dr_f0, dr_f1,
                            resp[0],resp[1],resp[2],resp[3], resp[4],resp[5],resp[6],resp[7],
                            resp[8],resp[9],resp[10],resp[11], resp[12],resp[13],resp[14],resp[15]);
                    uint32_t dr_status = 0u;
                    if (dr_cmd == SAHARA_DONE) {
                        /* real DONE_RESP: body+0 = status */
                        dr_status = (dr_plen >= 12u) ? ks_rd_le32(resp + 8) : 0u;
                    } else if (dr_cmd == SAHARA_END_IMAGE_TX && dr_plen >= 16u) {
                        /* MDM signals session completion via EndImageTx(status) */
                        dr_status = ks_rd_le32(resp + 12);   /* body+4 */
                    }
                    ks_logf(LOG_INFO, "after-DONE pkt cmd=%u plen=%u status=%u", dr_cmd, dr_plen, dr_status);
                    if (dr_status == 0u) {
                        /* IMAGE_TX_PENDING: more images; re-HELLO on this link */
                        if (++hello_retries > 5) {
                            ks_logf(LOG_ERROR, "too many unsolicited EndImageTx; failing session");
                            return KS_SESSION_FAIL;
                        }
                        state = 0;
                        ks_logf(LOG_INFO, "unsolicited EndImageTx PENDING; re-entering WAIT_HELLO");
                        continue;
                    }
                    if (dr_status == 1u) {
                        ks_logf(LOG_INFO, "Sahara session completed (COMPLETE) after unsolicited EndImageTx");
                        return KS_SESSION_DONE;
                    }
                    ks_logf(LOG_ERROR, "unhandled after-DONE pkt cmd=%u status=%u; failing", dr_cmd, dr_status);
                    return KS_SESSION_FAIL;
                }
            } else {
                uint32_t nimg = 0, nst = 0;
                if (body_len >= 8u) { nimg = ks_rd_le32(body + 0); nst = ks_rd_le32(body + 4); }
                ks_logf(LOG_ERROR, "expected Hello(0x01), got cmd=%u img=%u status=%u; sending RESET",
                        cmd, nimg, nst);
                ks_send_reset(fd);
                {
                    uint8_t rr[KS_PKT_BUF];
                    int rplen = ks_read_packet(fd, rr, sizeof(rr), 3000);
                    if (rplen > 0) {
                        uint32_t rrcmd = ks_rd_le32(rr + 0);
                        uint32_t rrplen = ks_rd_le32(rr + 4);
                        ks_logf(LOG_INFO, "RESET_RESP cmd=%u plen=%u", rrcmd, rrplen);
                    } else {
                        ks_logf(LOG_ERROR, "no RESET_RESP within 3s; failing");
                        return KS_SESSION_FAIL;
                    }
                }
                if (++hello_retries > 5) {
                    ks_logf(LOG_ERROR, "too many non-Hello first packets; failing session");
                    return KS_SESSION_FAIL;
                }
                /* loop back: MDM may send Hello after the RESET_RESP exchange */
                continue;
            }
            {
                uint32_t version = ks_rd_le32(body + 0);
                uint32_t version_supported = ks_rd_le32(body + 4);
                pbl_mode = ks_rd_le32(body + 0xc);
                ks_logf(LOG_INFO, "Hello version=%u version_supported=%u pbl_mode=%u",
                        version, version_supported, pbl_mode);
                if (version != 2u) {
                    ks_logf(LOG_ERROR, "Hello version %u != 2; sending RESET", version);
                    ks_send_reset(fd);
                    return KS_SESSION_FAIL;
                }
            }
            /* MDM may not enable RX immediately after its Hello; keep
             * re-answering until the HelloResponse lands or we give up. */
            {
                int hello_tries = 0;
                for (;;) {
                    if (ks_send_hello_response(fd, pbl_mode) == 0) break;
                    if (++hello_tries > 6) {
                        ks_logf(LOG_ERROR, "HelloResponse not accepted; failing session");
                        return KS_SESSION_FAIL;
                    }
                    ks_logf(LOG_ERROR, "HelloResponse not accepted; waiting for next Hello");
                    int rplen = ks_read_packet(fd, pkt, sizeof(pkt), 30000);
                    if (rplen < 0) return KS_SESSION_DEVGONE;
                    cmd  = ks_rd_le32(pkt + 0);
                    pkplen = ks_rd_le32(pkt + 4);
                    body = pkt + 8;
                    body_len = (size_t)(pkplen - 8u);
                    if (pkplen < 8u || pkplen > 0x4000u) {
                        ks_logf(LOG_ERROR, "Sahara bad plen=%u cmd=%u", pkplen, cmd);
                        return KS_SESSION_FAIL;
                    }
                    if (cmd != SAHARA_HELLO) {
                        ks_logf(LOG_ERROR, "expected Hello(0x01), got cmd=%u; sending RESET", cmd);
                        ks_send_reset(fd);
                        return KS_SESSION_FAIL;
                    }
                    pbl_mode = ks_rd_le32(body + 0xc);
                    ks_logf(LOG_INFO, "re-Hello pbl_mode=%u", pbl_mode);
                }
            }
            ks_logf(LOG_INFO, "sent HelloResponse (version=2 version_supported=1 status=0 mode=%u)",
                    pbl_mode);
            state = 1;
        } else {
            switch (cmd) {
            case SAHARA_HELLO:
                if (ks_send_hello_response(fd, pbl_mode) < 0) return KS_SESSION_FAIL;
                ks_logf(LOG_INFO, "re-Hello mid-stream; resent HelloResponse");
                break;
            case SAHARA_READ_DATA: {
                if (body_len < 12u) {
                    ks_logf(LOG_ERROR, "ReadData body too small (%u)", (unsigned)body_len);
                    ks_send_reset(fd);
                    return KS_SESSION_FAIL;
                }
                uint32_t image_id = ks_rd_le32(body + 0);
                uint32_t offset   = ks_rd_le32(body + 4);
                uint32_t length   = ks_rd_le32(body + 8);
                const char *path = ks_table_lookup(image_id);
                if (!path) {
                    ks_logf(LOG_ERROR, "ReadData image_id=%u not in image table", image_id);
                    ks_send_reset(fd);
                    return KS_SESSION_FAIL;
                }
                ks_logf(LOG_INFO, "Requested ID %u file %s offset=%u length=%u",
                        image_id, path, offset, length);
                if (ks_serve_read_data(fd, path, offset, length, timeout_ms) < 0) {
                    ks_send_reset(fd);
                    return KS_SESSION_FAIL;
                }
                break;
            }
            case SAHARA_END_IMAGE_TX: {
                if (body_len < 8u) {
                    ks_logf(LOG_ERROR, "EndImageTx body too small (%u)", (unsigned)body_len);
                    ks_send_reset(fd);
                    return KS_SESSION_FAIL;
                }
                uint32_t eoi_image = ks_rd_le32(body + 0);
                uint32_t status    = ks_rd_le32(body + 4);
                ks_logf(LOG_INFO, "EndImageTx eoi_image=%u status=%u mode=%u",
                        eoi_image, status, pbl_mode);
                if (status != 0u) {
                    if (status == 1u) {
                        /* MDM NAKs this image (status=1). Per the stock state
                         * machine, reply RESET, wait for RESET_RESP, then keep
                         * the link alive in WAIT_COMMAND to see what comes next
                         * (Hello / ReadData / EndImageTx / DONE_RESP). */
                        ks_logf(LOG_INFO, "EndImageTx image=%u status=1 (NAK); sending RESET", eoi_image);
                        ks_send_reset(fd);
                        {
                            uint8_t rr[KS_PKT_BUF];
                            int rplen = ks_read_packet(fd, rr, sizeof(rr), 3000);
                            if (rplen > 0) {
                                uint32_t rrcmd = ks_rd_le32(rr + 0);
                                uint32_t rrplen = ks_rd_le32(rr + 4);
                                ks_logf(LOG_INFO, "RESET_RESP cmd=%u plen=%u", rrcmd, rrplen);
                            } else {
                                ks_logf(LOG_ERROR, "no RESET_RESP; proceeding");
                            }
                        }
                        break;
                    }
                    ks_logf(LOG_ERROR, "EndImageTx not accepted (eoi_image=%u status=%u); sending RESET",
                            eoi_image, status);
                    ks_send_reset(fd);
                    /* Read RESET_RESP with a short poll timeout, then exit(1)
                     * so qcks resets /dev/mdm instead of looping inside ks. */
                    {
                        uint8_t rr[KS_PKT_BUF];
                        int rplen = ks_read_packet(fd, rr, sizeof(rr), 3000);
                        if (rplen > 0) {
                            uint32_t rrcmd = ks_rd_le32(rr + 0);
                            uint32_t rrplen = ks_rd_le32(rr + 4);
                            ks_logf(LOG_INFO, "RESET_RESP cmd=%u plen=%u", rrcmd, rrplen);
                        } else {
                            ks_logf(LOG_ERROR, "no RESET_RESP; proceeding to exit");
                        }
                    }
                    return KS_SESSION_FATAL;
                }
                {
                    uint8_t done[8];
                    ks_wr_le32(done + 0, SAHARA_DONE);
                    ks_wr_le32(done + 4, 8u);
                    if (ks_write_packet(fd, done, sizeof(done)) < 0) return KS_SESSION_FAIL;
                    ks_logf(LOG_INFO, "sent DONE");
                }
                /* Await DONE_RESP:
                 *   status 0 = IMAGE_TX_PENDING  -> more images, re-HELLO
                 *   status 1 = IMAGE_TX_COMPLETE -> all done, exit 0
                 * (the wire inverts the intuitive 0=success encoding). */
                {
                    uint8_t resp[KS_PKT_BUF];
                    int rplen = ks_read_packet(fd, resp, sizeof(resp), 5000);
                    if (rplen < 0) {
                        ks_logf(LOG_ERROR, "no DONE_RESP within 5s; failing session");
                        return KS_SESSION_DEVGONE;
                    }
                    uint32_t dr_cmd   = ks_rd_le32(resp + 0);
                    uint32_t dr_plen  = ks_rd_le32(resp + 4);
                    uint32_t dr_status = (dr_plen >= 12u) ? ks_rd_le32(resp + 8) : 0u;
                    ks_logf(LOG_INFO, "DONE_RESP cmd=%u plen=%u status=%u",
                            dr_cmd, dr_plen, dr_status);
                    if (dr_status == 0u) {
                        /* IMAGE_TX_PENDING: more images remain (sbl2, rpm,
                         * efs1..3, acdb, dsp2, dsp3, dsp1, apps). Re-HELLO. */
                        if (++image_sessions > 16) {
                            ks_logf(LOG_ERROR, "too many image sessions; failing");
                            return KS_SESSION_FAIL;
                        }
                        state = 0; /* re-HELLO for the next image on this link */
                        ks_logf(LOG_INFO, "more images pending (PENDING); re-entering WAIT_HELLO");
                        continue;
                    }
                    if (dr_status == 1u) {
                        ks_logf(LOG_INFO, "Sahara session completed successfully (COMPLETE)");
                        return KS_SESSION_DONE;
                    }
                    ks_logf(LOG_ERROR, "DONE_RESP status=%u; failing", dr_status);
                    return KS_SESSION_FAIL;
                }
            }
            case SAHARA_MEMORY_DEBUG: {
                if (body_len < 8u) {
                    ks_logf(LOG_ERROR, "MemoryDebug body too small (%u)", (unsigned)body_len);
                    ks_send_reset(fd);
                    return KS_SESSION_FAIL;
                }
                uint32_t mdb_addr = ks_rd_le32(body + 0);
                uint32_t mdb_len  = ks_rd_le32(body + 4);
                ks_logf(LOG_INFO, "MemoryDebug address=%08X length=%u", mdb_addr, mdb_len);
                {
                    uint8_t mr[0x10];
                    ks_memset(mr, 0, sizeof(mr));
                    ks_wr_le32(mr + 0x00, SAHARA_MEMORY_READ);
                    ks_wr_le32(mr + 0x04, 0x10u);
                    ks_wr_le32(mr + 0x08, mdb_addr);
                    ks_wr_le32(mr + 0x0c, mdb_len);
                    if (ks_write_packet(fd, mr, sizeof(mr)) < 0) return KS_SESSION_FAIL;
                    ks_logf(LOG_INFO, "sent MEMORY_READ addr=%08X len=%u", mdb_addr, mdb_len);
                }
                break;
            }
            default:
                ks_logf(LOG_ERROR, "unknown Sahara cmd=%u plen=%u; sending RESET", cmd, pkplen);
                ks_send_reset(fd);
                return KS_SESSION_FAIL;
            }
        }
    }
    return KS_SESSION_FAIL; /* not reached */
}

int main(int argc, char **argv) {
    const char *port = NULL;
    const char *save_path = NULL;
    uint32_t mode = 21u;
    int timeout_s = 30;
    int retry = -1;      /* -1 = infinite (EFS daemon) */
    int loop_forever = 0;
    int verbose = 0;
    int ch;

    while ((ch = getopt(argc, argv, "hp:vnd:s:w:micor:t:lg:")) != -1) {
        switch (ch) {
        case 'h':
            ks_logf(LOG_INFO,
                    "usage: ks [-p port] [-t timeout] [-w savepath] [-s id:file]... [-d file] [-m] [-r retry] [-l] [-v]");
            _exit(0);
        case 'p': port = optarg; break;
        case 't': timeout_s = atoi(optarg); break;
        case 'w': save_path = optarg; break;
        case 's': {
            uint32_t id = 0;
            const char *colon = strchr(optarg, ':');
            if (colon != NULL) {
                id = (uint32_t)atoi(optarg);
                (void)ks_table_add(id, colon + 1);
            }
            break;
        }
        case 'd':
            if (ks_ndfiles < KS_MAX_DFILES) ks_dfiles[ks_ndfiles++] = optarg;
            break;
        case 'm': mode = 21u; break;
        case 'r': retry = atoi(optarg); break;
        case 'l': loop_forever = 1; break;
        case 'v': verbose = 1; break;
        case 'i': case 'g': case 'o': case 'c': case 'n':
            ks_logf(LOG_INFO, "ks: option -%c accepted (no-op)", ch);
            break;
        default:
            ks_logf(LOG_ERROR, "ks: unknown or malformed option");
            _exit(1);
        }
    }
    if (port == NULL) port = "/dev/ks_hsic_bridge";
    if (save_path == NULL) save_path = "/data/qcks/";
    ks_table_defaults();
    int timeout_ms = (timeout_s < 0) ? -1 : timeout_s * 1000;
    ks_logf(LOG_INFO, "ks starting (port=%s mode=%u timeout=%d loop=%d retry=%d)",
            port, mode, timeout_s, loop_forever ? 1 : 0, retry);
    if (verbose) ks_logf(LOG_INFO, "ks verbose mode on");

    for (int attempt = 0; retry < 0 || attempt < retry; attempt++) {
        int fd = open(port, O_RDWR | O_NOCTTY);
        if (fd < 0) {
            ks_logf(LOG_ERROR, "cannot open %s; retrying in 2s", port);
            sleep(2u);
            continue;
        }
        int rc = run_session(fd, timeout_ms);
        close(fd);
        if (rc == KS_SESSION_FATAL) {
            ks_logf(LOG_ERROR, "Sahara session FATAL (EndImageTx failed); exiting so qcks can reset /dev/mdm");
            _exit(1);
        }
        if (rc == KS_SESSION_DONE) {
            ks_logf(LOG_INFO, "Sahara session completed successfully");
            if (!loop_forever) _exit(0);
            continue; /* EFS daemon: serve the next session */
        }
        if (rc == KS_SESSION_DEVGONE) {
            /* HSIC re-enumeration (SBL1 rebooted the bridge): close and
             * reopen /dev/ks_hsic_bridge with bounded retries until it
             * reappears, then serve the next session on the same link. */
            ks_logf(LOG_ERROR, "bridge fd gone; reopening %s", port);
            int fd2 = -1;
            for (int r = 0; r < 30; r++) {
                sleep(1u);
                fd2 = open(port, O_RDWR | O_NOCTTY);
                if (fd2 >= 0) break;
            }
            if (fd2 < 0) {
                ks_logf(LOG_ERROR, "%s did not reappear; failing", port);
                break;
            }
            int rc2 = run_session(fd2, timeout_ms);
            close(fd2);
            if (rc2 == KS_SESSION_DONE) {
                ks_logf(LOG_INFO, "Sahara session completed successfully after reopen");
                if (!loop_forever) _exit(0);
                continue;
            }
            ks_logf(LOG_ERROR, "Sahara session failed after reopen");
            break;
        }
        ks_logf(LOG_ERROR, "Sahara session failed; retrying in 2s");
        sleep(2u);
    }
    _exit(1);
}
