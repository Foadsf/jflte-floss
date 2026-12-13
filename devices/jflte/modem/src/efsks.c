/*
 * efsks.c - FLOSS MDM9215 EFS-sync daemon (serves the modem's remote EFS writes).
 *
 * Spawned by qcks after every modem (re)load:
 *     efsks -p /dev/efs_hsic_bridge -w /dev/block/platform/msm_sdcc.1/by-name/
 *
 * Protocol (observed, see EFS_SYNC_PROTOCOL.md; packet formats per
 * linux-msm/qdl src/sahara.c (BSD-3) and Linux drivers/accel/qaic/sahara.c
 * (GPL-2.0); transport per GPL drivers/usb/misc/ks_bridge.c):
 *   - answer every HELLO (mode 2, memory debug) with HELLO_RESP, EXCEPT a
 *     HELLO immediately followed by MEM_DEBUG in the same burst;
 *   - MEM_DEBUG {u32 table_addr, u32 table_len} -> MEM_READ the table; each
 *     52-byte legacy entry {u32 pref, u32 base, u32 len, char desc[20],
 *     char file[20]} -> MEM_READ the region;
 *   - after the last region send RESET (cmd 7); target answers RESET_RESP.
 *   - ks_bridge poll() never reports POLLOUT and write() never blocks: write
 *     directly. One read() may carry several Sahara packets: split them.
 *
 * Persisting a region (only names m9kefs1..3, only into <savepath><name>):
 *   1. save the current partition contents to /data/qcks/<name>.prev
 *   2. write the region at offset 0, fsync
 *   3. read back and compare; mismatch -> restore .prev, log error.
 * RESET is sent before persisting so the modem's timing matches the tested
 * observe-only session.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
typedef __UINT8_TYPE__  uint8_t;
typedef __UINT32_TYPE__ uint32_t;
typedef __INT32_TYPE__  int32_t;
typedef __SIZE_TYPE__   size_t;
typedef __INT32_TYPE__  ssize_t;
typedef __INT32_TYPE__  off_t;
typedef long time_t;
#define NULL ((void *)0)

struct pollfd { int fd; short events; short revents; };
#define POLLIN   0x1
#define O_RDONLY 0x0
#define O_WRONLY 0x1
#define O_RDWR   0x2
#define O_CREAT  0x40
#define O_TRUNC  0x200
#define F_OK     0
#define SEEK_SET 0
#define SEEK_END 2

extern int open(const char *, int, ...);
extern int close(int);
extern ssize_t read(int, void *, size_t);
extern ssize_t write(int, const void *, size_t);
extern off_t lseek(int, off_t, int);
extern int fsync(int);
extern int poll(struct pollfd *, unsigned long, int);
extern int access(const char *, int);
extern int mkdir(const char *, unsigned int);
extern int usleep(unsigned long);
extern int getopt(int, char * const *, const char *);
extern char *optarg;
extern int __android_log_print(int, const char *, const char *, ...);
__attribute__((noreturn)) extern void _exit(int);

#define LOG_TAG   "kickstart-efsks"
#define LOG_INFO  4
#define LOG_ERROR 6

#define CMD_HELLO      1u
#define CMD_HELLO_RESP 2u
#define CMD_RESET      7u
#define CMD_RESET_RESP 8u
#define CMD_MEM_DEBUG  9u
#define CMD_MEM_READ   0xAu
#define ENTRY_LEN      52u
#define MAX_TABLE      (ENTRY_LEN * 16u)
#define MAX_REGION     (1024u * 1024u)

static uint8_t g_rx[65536];
static uint8_t g_table[MAX_TABLE];
static uint8_t g_region[MAX_REGION];
static uint8_t g_cmp[MAX_REGION];

/* ---- helpers ------------------------------------------------------------ */
static size_t e_strlen(const char *s) { size_t n = 0; while (s[n]) n++; return n; }
static uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static void wr32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}
static void cat(char *d, size_t cap, const char *a, const char *b, const char *c) {
    size_t k = 0;
    for (const char *s = a; s && *s && k + 1 < cap; s++) d[k++] = *s;
    for (const char *s = b; s && *s && k + 1 < cap; s++) d[k++] = *s;
    for (const char *s = c; s && *s && k + 1 < cap; s++) d[k++] = *s;
    d[k] = 0;
}
static int allowed_name(const char *n) {
    /* exactly m9kefs1, m9kefs2 or m9kefs3 */
    const char *p = "m9kefs";
    for (int i = 0; i < 6; i++) if (n[i] != p[i]) return 0;
    return (n[6] == '1' || n[6] == '2' || n[6] == '3') && n[7] == 0;
}
static ssize_t rd_timeout(int fd, uint8_t *p, size_t n, int ms) {
    struct pollfd pf = { fd, POLLIN, 0 };
    int r = poll(&pf, 1, ms);
    if (r == 0) return -2;
    if (r < 0 || (pf.revents & ~POLLIN)) return -1;
    return read(fd, p, n);
}
static ssize_t read_exact(int fd, uint8_t *p, size_t n, int ms) {
    size_t got = 0;
    while (got < n) {
        ssize_t r = rd_timeout(fd, p + got, n - got, ms);
        if (r <= 0) break;
        got += (size_t)r;
    }
    return (ssize_t)got;
}
static int send_pkt(int fd, const uint8_t *p, size_t n) {
    return write(fd, p, n) == (ssize_t)n ? 0 : -1;
}
static int send_mem_read(int fd, uint32_t addr, uint32_t len) {
    uint8_t pk[16];
    wr32(pk, CMD_MEM_READ); wr32(pk + 4, 16u); wr32(pk + 8, addr); wr32(pk + 12, len);
    return send_pkt(fd, pk, sizeof(pk));
}
static int write_all(int fd, const uint8_t *p, size_t n) {
    size_t w = 0;
    while (w < n) { ssize_t r = write(fd, p + w, n - w); if (r <= 0) return -1; w += (size_t)r; }
    return 0;
}
static ssize_t read_file(const char *path, uint8_t *p, size_t n) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    size_t got = 0;
    while (got < n) { ssize_t r = read(fd, p + got, n - got); if (r <= 0) break; got += (size_t)r; }
    close(fd);
    return (ssize_t)got;
}
static int bytes_eq(const uint8_t *a, const uint8_t *b, size_t n) {
    for (size_t i = 0; i < n; i++) if (a[i] != b[i]) return 0;
    return 1;
}

/* ---- persist one region into its partition, verified -------------------- */
static int persist(const char *savepath, const char *name, const uint8_t *data, size_t len) {
    char dev[160], prev[96];
    cat(dev, sizeof(dev), savepath, name, NULL);
    cat(prev, sizeof(prev), "/data/qcks/", name, ".prev");

    int bfd = open(dev, O_RDWR);
    if (bfd < 0) { __android_log_print(LOG_ERROR, LOG_TAG, "open %s failed", dev); return -1; }
    off_t size = lseek(bfd, 0, SEEK_END);
    if (size < 0 || (size_t)size < len) {
        __android_log_print(LOG_ERROR, LOG_TAG, "%s size %d < region %u; refusing", dev, (int)size, (unsigned)len);
        close(bfd); return -1;
    }
    lseek(bfd, 0, SEEK_SET);

    /* 1. keep the current contents */
    size_t got = 0;
    while (got < len) { ssize_t r = read(bfd, g_cmp + got, len - got); if (r <= 0) break; got += (size_t)r; }
    if (got != len) { __android_log_print(LOG_ERROR, LOG_TAG, "read old %s failed", dev); close(bfd); return -1; }
    if (bytes_eq(g_cmp, data, len)) {
        __android_log_print(LOG_INFO, LOG_TAG, "%s unchanged; nothing to write", name);
        close(bfd); return 0;
    }
    (void)mkdir("/data/qcks", 0771u);
    int pfd = open(prev, O_WRONLY | O_CREAT | O_TRUNC, 0600u);
    if (pfd < 0 || write_all(pfd, g_cmp, len) < 0 || fsync(pfd) < 0) {
        __android_log_print(LOG_ERROR, LOG_TAG, "cannot save %s; refusing to write", prev);
        if (pfd >= 0) close(pfd);
        close(bfd); return -1;
    }
    close(pfd);

    /* 2. write + fsync */
    lseek(bfd, 0, SEEK_SET);
    int wr_ok = write_all(bfd, data, len) == 0 && fsync(bfd) == 0;
    close(bfd);

    /* 3. read back through a fresh fd and compare */
    ssize_t rb = read_file(dev, g_cmp, len);
    if (wr_ok && rb == (ssize_t)len && bytes_eq(g_cmp, data, len)) {
        __android_log_print(LOG_INFO, LOG_TAG, "persisted %u bytes to %s (verified; previous in %s)",
                            (unsigned)len, dev, prev);
        return 0;
    }
    __android_log_print(LOG_ERROR, LOG_TAG, "write/verify of %s FAILED; restoring %s", dev, prev);
    if (read_file(prev, g_cmp, len) == (ssize_t)len) {
        bfd = open(dev, O_RDWR);
        if (bfd >= 0) { write_all(bfd, g_cmp, len); fsync(bfd); close(bfd); }
    }
    return -1;
}

/* ---- one MEM_DEBUG transaction ------------------------------------------ */
static int serve_mem_debug(int fd, const char *savepath, uint32_t taddr, uint32_t tlen) {
    if (tlen == 0 || tlen > MAX_TABLE || tlen % ENTRY_LEN) {
        __android_log_print(LOG_ERROR, LOG_TAG, "bad debug table len %u", (unsigned)tlen);
        return -1;
    }
    if (send_mem_read(fd, taddr, tlen) < 0) return -1;
    if (read_exact(fd, g_table, tlen, 5000) != (ssize_t)tlen) {
        __android_log_print(LOG_ERROR, LOG_TAG, "debug table read short");
        return -1;
    }
    /* read every region first (modem timing), then RESET, then persist */
    static char names[16][21];
    static uint32_t lens[16];
    static uint32_t offs[16];
    uint32_t n = tlen / ENTRY_LEN, used = 0;
    for (uint32_t i = 0; i < n; i++) {
        const uint8_t *e = g_table + i * ENTRY_LEN;
        uint32_t base = rd32(e + 4), len = rd32(e + 8);
        for (int k = 0; k < 20; k++) names[i][k] = (char)e[32 + k];
        names[i][20] = 0;
        __android_log_print(LOG_INFO, LOG_TAG, "region %u: %s base=0x%x len=0x%x",
                            (unsigned)i, names[i], (unsigned)base, (unsigned)len);
        if (len == 0 || used + len > MAX_REGION) {
            __android_log_print(LOG_ERROR, LOG_TAG, "region %s too large; aborting", names[i]);
            return -1;
        }
        if (send_mem_read(fd, base, len) < 0) return -1;
        if (read_exact(fd, g_region + used, len, 10000) != (ssize_t)len) {
            __android_log_print(LOG_ERROR, LOG_TAG, "region %s read short", names[i]);
            return -1;
        }
        offs[i] = used; lens[i] = len; used += len;
    }
    uint8_t rs[8];
    wr32(rs, CMD_RESET); wr32(rs + 4, 8u);
    if (send_pkt(fd, rs, sizeof(rs)) < 0) return -1;
    __android_log_print(LOG_INFO, LOG_TAG, "sync read complete (%u regions); RESET sent", (unsigned)n);

    int rc = 0;
    for (uint32_t i = 0; i < n; i++) {
        if (!allowed_name(names[i])) {
            const char *keep = "/data/qcks/unhandled_region.bin";
            int kf = open(keep, O_WRONLY | O_CREAT | O_TRUNC, 0600u);
            if (kf >= 0) { write_all(kf, g_region + offs[i], lens[i]); close(kf); }
            __android_log_print(LOG_ERROR, LOG_TAG, "region name '%s' not allowed; kept in %s", names[i], keep);
            rc = -1;
            continue;
        }
        if (persist(savepath, names[i], g_region + offs[i], lens[i]) < 0) rc = -1;
    }
    return rc;
}

/* ---- session on an open bridge; returns when the link drops ------------- */
static void serve(int fd, const char *savepath) {
    uint8_t hr[0x30];
    for (int i = 0; i < 0x30; i++) hr[i] = 0;
    wr32(hr, CMD_HELLO_RESP); wr32(hr + 4, 0x30u);
    wr32(hr + 8, 2u); wr32(hr + 12, 1u); wr32(hr + 16, 0u);
    for (;;) {
        ssize_t n = rd_timeout(fd, g_rx, sizeof(g_rx), 60000);
        if (n == -2) continue;
        if (n <= 0) { __android_log_print(LOG_INFO, LOG_TAG, "bridge closed/err (%d)", (int)n); return; }
        for (size_t off = 0; off + 8u <= (size_t)n; ) {
            uint8_t *pk = g_rx + off;
            uint32_t cmd = rd32(pk), plen = rd32(pk + 4);
            if (plen < 8u || off + plen > (size_t)n) {
                __android_log_print(LOG_ERROR, LOG_TAG, "unparseable packet at %u", (unsigned)off);
                break;
            }
            off += plen;
            if (cmd == CMD_HELLO && plen >= 0x30u) {
                if (off + 16u <= (size_t)n && rd32(g_rx + off) == CMD_MEM_DEBUG) continue;
                wr32(hr + 20, rd32(pk + 20));
                send_pkt(fd, hr, sizeof(hr));
                __android_log_print(LOG_INFO, LOG_TAG, "HELLO mode=%u seq=%u answered",
                                    (unsigned)rd32(pk + 20), (unsigned)rd32(pk + 24));
            } else if (cmd == CMD_MEM_DEBUG && plen >= 16u) {
                int rc = serve_mem_debug(fd, savepath, rd32(pk + 8), rd32(pk + 12));
                __android_log_print(rc ? LOG_ERROR : LOG_INFO, LOG_TAG,
                                    "EFS sync %s", rc ? "FAILED" : "done");
            } else if (cmd == CMD_RESET_RESP) {
                __android_log_print(LOG_INFO, LOG_TAG, "RESET_RESP");
            } else {
                __android_log_print(LOG_ERROR, LOG_TAG, "unexpected cmd 0x%x len %u",
                                    (unsigned)cmd, (unsigned)plen);
            }
        }
    }
}

int main(int argc, char **argv) {
    const char *port = "/dev/efs_hsic_bridge";
    const char *savepath = "/dev/block/platform/msm_sdcc.1/by-name/";
    int ch;
    while ((ch = getopt(argc, argv, "p:w:t:r:s:")) != -1) {
        if (ch == 'p') port = optarg;
        else if (ch == 'w') savepath = optarg;
        /* -t -r -s accepted for CLI compatibility; unused */
    }
    if (e_strlen(savepath) == 0 || savepath[e_strlen(savepath) - 1] != '/') {
        __android_log_print(LOG_ERROR, LOG_TAG, "savepath must end with '/'");
        _exit(2);
    }
    __android_log_print(LOG_INFO, LOG_TAG, "efsks starting (port=%s savepath=%s)", port, savepath);
    for (;;) {
        int fd = -1;
        while (fd < 0) {
            if (access(port, F_OK) == 0) fd = open(port, O_RDWR);
            if (fd < 0) usleep(200000u);
        }
        __android_log_print(LOG_INFO, LOG_TAG, "serving %s", port);
        serve(fd, savepath);
        close(fd);
        usleep(500000u);
    }
}
