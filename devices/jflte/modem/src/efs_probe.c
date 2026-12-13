/*
 * efs_probe.c - Stage-1 OBSERVE-ONLY capture of the MDM9215 EFS-sync session.
 *
 * Opens /dev/efs_hsic_bridge (efsks must not be holding it), waits for the
 * modem's Sahara HELLO, answers HELLO_RESP echoing the requested mode, and
 * records every packet. If the modem enters memory-debug (cmd 0x9), the debug
 * table and each region it lists are fetched with MEM_READ (cmd 0xA) and
 * stored as files under OUTDIR. Nothing is written anywhere else: no block
 * devices are opened. The session ends without DONE/RESET; the modem is
 * expected to error-fatal afterwards and be reloaded by qcks' SSR loop.
 *
 * Protocol references (FLOSS): linux-msm/qdl src/sahara.c (BSD-3-Clause),
 * Linux drivers/accel/qaic/sahara.c (GPL-2.0). Legacy 32-bit memory-debug
 * (Sahara v2): MEM_DEBUG body {u32 table_addr, u32 table_len};
 * MEM_READ body {u32 addr, u32 len}; target answers MEM_READ with raw bytes.
 *
 * usage: efs_probe [port] [outdir] [hello_wait_s]
 * SPDX-License-Identifier: Apache-2.0
 */
typedef __UINT8_TYPE__  uint8_t;
typedef __UINT32_TYPE__ uint32_t;
typedef __INT32_TYPE__  int32_t;
typedef __SIZE_TYPE__   size_t;
typedef __INT32_TYPE__  ssize_t;
typedef long time_t;
#define NULL ((void *)0)

struct pollfd { int fd; short events; short revents; };
#define POLLIN  0x1
#define POLLOUT 0x4
#define O_RDWR   0x2
#define O_WRONLY 0x1
#define O_CREAT  0x40
#define O_TRUNC  0x200

extern int open(const char *, int, ...);
extern int close(int);
extern ssize_t read(int, void *, size_t);
extern ssize_t write(int, const void *, size_t);
extern int poll(struct pollfd *, unsigned long, int);
extern int mkdir(const char *, unsigned int);
extern int atoi(const char *);
extern time_t time(time_t *);
__attribute__((noreturn)) extern void _exit(int);

#define CMD_HELLO      1u
#define CMD_HELLO_RESP 2u
#define CMD_MEM_DEBUG  9u
#define CMD_MEM_READ   0xAu
#define MAX_TABLE      4096u
#define MAX_REGION     (8u * 1024u * 1024u)

static uint8_t g_buf[65536];
static uint8_t g_region[MAX_REGION];
static int g_log = -1;

static size_t slen(const char *s) { size_t n = 0; while (s[n]) n++; return n; }
static void out(const char *s) {
    write(1, s, slen(s));
    if (g_log >= 0) write(g_log, s, slen(s));
}
static void hex32(char *d, uint32_t v) {
    static const char h[] = "0123456789abcdef";
    d[0] = '0'; d[1] = 'x';
    for (int i = 0; i < 8; i++) d[2 + i] = h[(v >> (28 - 4 * i)) & 0xf];
    d[10] = 0;
}
static void outkv(const char *k, uint32_t v) {
    char b[12]; hex32(b, v); out(k); out("="); out(b); out(" ");
}
static void outhex(const uint8_t *p, size_t n) {
    static const char h[] = "0123456789abcdef";
    char line[3 * 16 + 2];
    for (size_t i = 0; i < n; i += 16) {
        size_t k = 0;
        for (size_t j = i; j < n && j < i + 16; j++) {
            line[k++] = h[p[j] >> 4]; line[k++] = h[p[j] & 0xf]; line[k++] = ' ';
        }
        line[k++] = '\n'; line[k] = 0;
        out("  "); out(line);
    }
}
static uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static void wr32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}
static void save(const char *dir, const char *name, const uint8_t *p, size_t n) {
    char path[160]; size_t k = 0;
    for (size_t i = 0; dir[i] && k < 100; i++) path[k++] = dir[i];
    path[k++] = '/';
    for (size_t i = 0; name[i] && k < 158; i++) {
        char c = name[i];
        int ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                 (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
        path[k++] = ok ? c : '_';
    }
    path[k] = 0;
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600u);
    if (fd < 0) { out("save failed: "); out(path); out("\n"); return; }
    size_t w = 0;
    while (w < n) { ssize_t r = write(fd, p + w, n - w); if (r <= 0) break; w += (size_t)r; }
    close(fd);
    out("saved "); out(path); outkv(" bytes", (uint32_t)w); out("\n");
}
/* one read() = one USB transfer on the HSIC bridge */
static ssize_t rd_timeout(int fd, uint8_t *p, size_t n, int ms) {
    struct pollfd pf = { fd, POLLIN, 0 };
    int r = poll(&pf, 1, ms);
    if (r <= 0) return r == 0 ? -2 : -1;
    return read(fd, p, n);
}
/* ks_bridge.c ksb_fs_poll() never reports POLLOUT; ksb_fs_write() only queues
 * the packet to to_mdm_list and never blocks, so write directly. */
static int wr_timeout(int fd, const uint8_t *p, size_t n) {
    return write(fd, p, n) == (ssize_t)n ? 0 : -1;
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
static int mem_read(int fd, uint32_t addr, uint32_t len) {
    uint8_t pk[16];
    wr32(pk, CMD_MEM_READ); wr32(pk + 4, 16u); wr32(pk + 8, addr); wr32(pk + 12, len);
    out("-> MEM_READ "); outkv("addr", addr); outkv("len", len); out("\n");
    return wr_timeout(fd, pk, sizeof(pk));
}

int main(int argc, char **argv) {
    const char *port = argc > 1 ? argv[1] : "/dev/efs_hsic_bridge";
    const char *dir  = argc > 2 ? argv[2] : "/data/local/tmp/efscap";
    int wait_s       = argc > 3 ? atoi(argv[3]) : 180;
    mkdir(dir, 0700u);
    {
        char lp[128]; size_t k = 0;
        for (size_t i = 0; dir[i] && k < 100; i++) lp[k++] = dir[i];
        const char *t = "/probe.log"; for (size_t i = 0; t[i]; i++) lp[k++] = t[i];
        lp[k] = 0;
        g_log = open(lp, O_WRONLY | O_CREAT | O_TRUNC, 0600u);
    }
    int fd = -1;
    for (int i = 0; i < 100 && fd < 0; i++) {   /* node appears ~1 s after reload */
        fd = open(port, O_RDWR);
        if (fd < 0) poll(NULL, 0, 100);
    }
    if (fd < 0) { out("cannot open port after 10 s\n"); _exit(2); }
    out("opened "); out(port); outkv(" t", (uint32_t)time(NULL)); out("\n");

    /* 1. wait for HELLO */
    ssize_t n = rd_timeout(fd, g_buf, sizeof(g_buf), wait_s * 1000);
    if (n <= 0) { out("no HELLO within wait window\n"); _exit(3); }
    out("<- first packet"); outkv(" n", (uint32_t)n); outkv("t", (uint32_t)time(NULL)); out("\n");
    outhex(g_buf, (size_t)n > 64u ? 64u : (size_t)n);
    save(dir, "pkt0_hello.bin", g_buf, (size_t)n);
    if (n < 0x30 || rd32(g_buf) != CMD_HELLO) { out("not a HELLO; stopping\n"); _exit(4); }
    uint32_t ver = rd32(g_buf + 8), compat = rd32(g_buf + 12), mode = rd32(g_buf + 20);
    outkv("version", ver); outkv("compatible", compat); outkv("max_len", rd32(g_buf + 16));
    outkv("mode", mode); out("\n");

    /* 2. HELLO_RESP echoing the target's mode */
    uint8_t hr[0x30];
    for (int i = 0; i < 0x30; i++) hr[i] = 0;
    wr32(hr, CMD_HELLO_RESP); wr32(hr + 4, 0x30u);
    wr32(hr + 8, 2u); wr32(hr + 12, 1u); wr32(hr + 16, 0u); wr32(hr + 20, mode);
    if (wr_timeout(fd, hr, sizeof(hr)) < 0) { out("HELLO_RESP write failed\n"); _exit(5); }
    out("-> HELLO_RESP sent\n");

    /* 3. record what follows. One read() may carry several Sahara packets
     * (observed: HELLO + MEM_DEBUG in one 0x40-byte read), so split them. */
    static uint8_t table[MAX_TABLE];
    int nsync = 0, nread = 0;
    for (int rd = 1; rd < 64; rd++) {
        n = rd_timeout(fd, g_buf, sizeof(g_buf), 15000);
        if (n == -2) { out("."); rd--; continue; }      /* idle: keep listening */
        if (n <= 0) { out("read error; end\n"); break; }
        nread++;
        out("<- read"); outkv(" t", (uint32_t)time(NULL)); outkv("n", (uint32_t)n); out("\n");
        outhex(g_buf, (size_t)n > 96u ? 96u : (size_t)n);
        {
            char nm[24] = "readNN.bin";
            nm[4] = (char)('0' + nread / 10); nm[5] = (char)('0' + nread % 10);
            save(dir, nm, g_buf, (size_t)n);
        }
        int stop = 0;
        for (size_t off = 0; off + 8u <= (size_t)n && !stop; ) {
            uint8_t *pk = g_buf + off;
            uint32_t cmd = rd32(pk), plen = rd32(pk + 4);
            if (plen < 8u || off + plen > (size_t)n) {
                out("unparseable remainder"); outkv(" off", (uint32_t)off); out("\n");
                break;
            }
            out("   pkt"); outkv(" cmd", cmd); outkv("len", plen); out("\n");
            off += plen;
            if (cmd == CMD_HELLO && plen >= 0x30) {
                /* Observed: HELLO immediately followed by MEM_DEBUG in the same
                 * burst means the target is already in memory-debug state and
                 * does not wait for HELLO_RESP; answering it kills the session. */
                if (off + 16u <= (size_t)n && rd32(g_buf + off) == CMD_MEM_DEBUG) {
                    out("   HELLO followed by MEM_DEBUG: not answering HELLO\n");
                    continue;
                }
                wr32(hr + 20, rd32(pk + 20));
                if (wr_timeout(fd, hr, sizeof(hr)) < 0) { out("HELLO_RESP write failed\n"); stop = 1; break; }
                out("-> HELLO_RESP"); outkv(" for_reserved0", rd32(pk + 24)); out("\n");
                continue;
            }
            if (cmd != CMD_MEM_DEBUG || plen < 16u) { out("   (observed only)\n"); continue; }
            uint32_t taddr = rd32(pk + 8), tlen = rd32(pk + 12);
            nsync++;
            outkv("MEM_DEBUG table_addr", taddr); outkv("table_len", tlen); out("\n");
            if (tlen == 0 || tlen > MAX_TABLE) { out("table length out of range\n"); stop = 1; break; }
            if (mem_read(fd, taddr, tlen) < 0) { out("MEM_READ write failed\n"); stop = 1; break; }
            ssize_t got = read_exact(fd, table, tlen, 5000);
            outkv("table bytes", (uint32_t)got); out("\n");
            outhex(table, (size_t)got);
            {
                char nm[24] = "syncN_table.bin";
                nm[4] = (char)('0' + nsync % 10);
                save(dir, nm, table, (size_t)got);
            }
            if (got != (ssize_t)tlen || tlen % 52u != 0) { out("table short or not k*52; stop fetching\n"); continue; }
            /* legacy 32-bit entry: {u32 save_pref, u32 base, u32 len, char desc[20], char name[20]} */
            for (uint32_t e = 0; e < tlen; e += 52u) {
                uint32_t pref = rd32(table + e), base = rd32(table + e + 4), len = rd32(table + e + 8);
                char desc[21], name[21];
                for (int i = 0; i < 20; i++) { desc[i] = (char)table[e + 12 + i]; name[i] = (char)table[e + 32 + i]; }
                desc[20] = 0; name[20] = 0;
                out("entry "); outkv("pref", pref); outkv("base", base); outkv("len", len);
                out("desc="); out(desc); out(" file="); out(name); out("\n");
                if (len == 0 || len > MAX_REGION || name[0] == 0) { out("  skip\n"); continue; }
                if (mem_read(fd, base, len) < 0) { out("MEM_READ write failed\n"); break; }
                got = read_exact(fd, g_region, len, 10000);
                outkv("  got", (uint32_t)got); outkv("t", (uint32_t)time(NULL)); out("\n");
                char fn[40] = "syncN_"; size_t k = 6;
                fn[4] = (char)('0' + nsync % 10);
                for (int i = 0; name[i] && k < 39; i++) fn[k++] = name[i];
                fn[k] = 0;
                save(dir, fn, g_region, (size_t)got);
                if (got != (ssize_t)len) break;
            }
            {
                /* End of memory-debug session: RESET, as qdl (sahara.c) and
                 * Linux qaic (sahara_send_reset after the last image) do. */
                uint8_t rs[8];
                wr32(rs, 7u); wr32(rs + 4, 8u);
                if (wr_timeout(fd, rs, sizeof(rs)) < 0) out("RESET write failed\n");
                else out("-> RESET sent; observing\n");
            }
        }
        if (stop) break;
    }
    out("end"); outkv(" t", (uint32_t)time(NULL)); out("\n");
    close(fd);
    _exit(0);
}
