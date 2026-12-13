/*
 * fqmuxd.c - FLOSS QMUX multiplexer for the GT-I9505 MDM9215 (replaces the
 * proprietary qmuxd; installed as /vendor/bin/qmuxd so the existing service,
 * SELinux domain `qmuxd` and socket labels apply unchanged).
 *
 * Only the qmuxd domain may open the HSIC QMUX ports (hsic_device), and
 * rild / hal_gnss may connect to qmuxd sockets (vendor_sepolicy.cil), so the
 * daemon owns /dev/hsicctl0..2 and serves clients over SOCK_SEQPACKET unix
 * sockets at /dev/socket/qmux_{radio,gps,audio,bluetooth}/qmux_connect_socket.
 *
 * Client protocol: every packet is one raw QMUX frame (see fqmi.h). An optional
 * first packet {0xF0, port} selects the modem port (default 0); WDS clients
 * that drive data interface rmnet_usbN must use port N. The daemon:
 *  - forwards CTL requests with its own per-port CTL transaction ids and maps
 *    the responses back; records CIDs granted by Allocate CID to the client;
 *  - routes service responses and indications by (port, service, cid);
 *    broadcast indications (cid 0xFF) go to every client of that service;
 *  - CTL Sync from a client is answered here (it would reset every client's
 *    ids on the modem); fqmuxd itself syncs each port when it opens it;
 *  - releases a client's CIDs when it disconnects;
 *  - when a port fails (modem restart) it drops every client of that port,
 *    which then reconnects, and reopens the port when it is ready again.
 * SPDX-License-Identifier: GPL-2.0-only
 */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#include <android/log.h>

#define NPORTS 3
#define MAXCLI 32
#define MAXCID 64
#define BUF 9000
static const char *sock_dirs[] = { "/dev/socket/qmux_radio", "/dev/socket/qmux_gps",
                                   "/dev/socket/qmux_audio", "/dev/socket/qmux_bluetooth" };
#define NSOCK (sizeof sock_dirs / sizeof *sock_dirs)

static void lg(int prio, const char *fmt, ...)
{
    va_list ap; va_start(ap, fmt); __android_log_vprint(prio, "fqmuxd", fmt, ap); va_end(ap);
}
#define LOGI(...) lg(ANDROID_LOG_INFO, __VA_ARGS__)
#define LOGW(...) lg(ANDROID_LOG_WARN, __VA_ARGS__)

struct port { int fd; uint8_t ctl_txn; long long retry_at; };
struct cidrec { int used, client, port; uint8_t svc, cid; };
struct ctlmap { int used, client, port; uint8_t mytxn, cltxn; uint16_t msg; long long at; };
struct client { int fd, port; };

static struct port ports[NPORTS];
static struct client cli[MAXCLI];
static struct cidrec cids[MAXCID];
static struct ctlmap ctl[64];
static int lsock[NSOCK];
static ino_t lino[NSOCK];

static long long now_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000LL + t.tv_nsec / 1000000; }
static uint16_t le16(const uint8_t *p) { return p[0] | p[1] << 8; }

static void port_open(int i)
{
    char path[32]; snprintf(path, sizeof path, "/dev/hsicctl%d", i);
    int fd = open(path, O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) { ports[i].retry_at = now_ms() + 2000; return; }
    int bits = TIOCM_DTR;
    if (ioctl(fd, TIOCMBIS, &bits) < 0) { int b = 0; ioctl(fd, TIOCMGET, &b); b |= TIOCM_DTR; ioctl(fd, TIOCMSET, &b); }
    ports[i].fd = fd; ports[i].ctl_txn = 0;
    /* CTL Sync: the modem forgets every client id on this port (stale ones from a
     * previous AP boot or qmuxd instance); no client can be attached yet */
    uint8_t f[12] = { 0x01, 11, 0, 0x00, 0x00, 0x00, 0x00, 1, 0x27, 0x00, 0, 0 };
    ports[i].ctl_txn = 1;
    if (write(fd, f, sizeof f) != (ssize_t)sizeof f) LOGW("%s: sync: %s", path, strerror(errno));
    LOGI("port %s open (client ids reset)", path);
}

static void release_cid_on_modem(int port, uint8_t svc, uint8_t cid)
{
    if (ports[port].fd < 0) return;
    uint8_t f[17] = { 0x01, 16, 0, 0x00, 0x00, 0x00, 0x00, 0, 0x23, 0x00, 5, 0, 0x01, 2, 0, svc, cid };
    if (!++ports[port].ctl_txn) ports[port].ctl_txn = 1;
    f[7] = ports[port].ctl_txn;   /* response is dropped: no ctlmap entry */
    if (write(ports[port].fd, f, sizeof f) != (ssize_t)sizeof f) LOGW("release cid %u/%u: %s", svc, cid, strerror(errno));
}

static void client_drop(int c, int release)
{
    for (int i = 0; i < MAXCID; i++)
        if (cids[i].used && cids[i].client == c) {
            if (release) release_cid_on_modem(cids[i].port, cids[i].svc, cids[i].cid);
            cids[i].used = 0;
        }
    for (int i = 0; i < 64; i++) if (ctl[i].used && ctl[i].client == c) ctl[i].used = 0;
    close(cli[c].fd); cli[c].fd = -1;
}

static void port_fail(int i)
{
    LOGW("port /dev/hsicctl%d failed: dropping its clients", i);
    for (int c = 0; c < MAXCLI; c++) if (cli[c].fd >= 0 && cli[c].port == i) client_drop(c, 0);
    close(ports[i].fd); ports[i].fd = -1; ports[i].retry_at = now_ms() + 2000;
}

static void send_client(int c, const uint8_t *b, size_t n)
{
    if (send(cli[c].fd, b, n, MSG_DONTWAIT | MSG_NOSIGNAL) != (ssize_t)n) {
        LOGW("client %d send: %s; dropping", c, strerror(errno));
        client_drop(c, 1);
    }
}

static void from_modem(int p, uint8_t *b, size_t n)
{
    if (n < 6 || b[0] != 0x01 || le16(b + 1) + 1u != n) { LOGW("port %d: bad frame %zu", p, n); return; }
    uint8_t svc = b[4], cid = b[5];
    if (svc == 0) {
        if (n < 12) return;
        if (b[6] & 0x02) return;                       /* CTL indication: none needed */
        for (int i = 0; i < 64; i++)
            if (ctl[i].used && ctl[i].port == p && ctl[i].mytxn == b[7]) {
                uint16_t msg = le16(b + 8);
                int c = ctl[i].client; ctl[i].used = 0;
                if (cli[c].fd < 0) return;
                if (msg == 0x0022) {                   /* Allocate CID: record ownership */
                    const uint8_t *t = b + 12, *e = b + n; int ok = 0; uint8_t s = 0, k = 0;
                    while (t + 3 <= e) { uint16_t l = le16(t + 1); if (t + 3 + l > e) break;
                        if (t[0] == 0x02 && l >= 4 && !le16(t + 3)) ok = 1;
                        if (t[0] == 0x01 && l >= 2) { s = t[3]; k = t[4]; }
                        t += 3 + l; }
                    if (ok) {
                        int j; for (j = 0; j < MAXCID && cids[j].used; j++) ;
                        if (j < MAXCID) cids[j] = (struct cidrec){ 1, c, p, s, k };
                        else { LOGW("cid table full"); release_cid_on_modem(p, s, k); }
                    }
                } else if (msg == 0x0023) {            /* Release CID */
                    const uint8_t *t = b + 12;
                    if (n >= 17 && t[0] == 0x01)
                        for (int j = 0; j < MAXCID; j++)
                            if (cids[j].used && cids[j].port == p && cids[j].svc == t[3] && cids[j].cid == t[4]) cids[j].used = 0;
                }
                b[7] = ctl[i].cltxn;
                send_client(c, b, n);
                return;
            }
        return;
    }
    for (int j = 0; j < MAXCID; j++) {
        if (!cids[j].used || cids[j].port != p || cids[j].svc != svc) continue;
        if (cid != 0xFF && cids[j].cid != cid) continue;
        int c = cids[j].client;
        if (cli[c].fd >= 0) send_client(c, b, n);
        if (cid != 0xFF) return;
    }
}

static void from_client(int c, uint8_t *b, size_t n)
{
    if (n == 2 && b[0] == 0xF0) {
        if (b[1] < NPORTS) cli[c].port = b[1];
        return;
    }
    int p = cli[c].port;
    if (n < 6 || b[0] != 0x01 || le16(b + 1) + 1u != n) { LOGW("client %d: bad frame", c); client_drop(c, 1); return; }
    if (ports[p].fd < 0) { LOGW("client %d: port %d not ready", c, p); client_drop(c, 1); return; }
    uint8_t svc = b[4], cid = b[5];
    if (svc == 0) {
        if (n < 12) return;
        if (le16(b + 8) == 0x0027) {                    /* Sync would wipe every other client's ids: */
            uint8_t r[19] = { 0x01, 18, 0, 0x80, 0x00, 0x00, 0x01, b[7], 0x27, 0x00, 7, 0,   /* answer it here */
                              0x02, 4, 0, 0, 0, 0, 0 };
            LOGI("client %d: CTL sync answered locally", c);
            send_client(c, r, sizeof r);
            return;
        }
        int i; for (i = 0; i < 64 && ctl[i].used; i++) ;
        if (i == 64) {                                  /* expire stale entries */
            long long t = now_ms();
            for (i = 0; i < 64; i++) if (t - ctl[i].at > 10000) ctl[i].used = 0;
            for (i = 0; i < 64 && ctl[i].used; i++) ;
            if (i == 64) { LOGW("ctl table full"); return; }
        }
        if (!++ports[p].ctl_txn) ports[p].ctl_txn = 1;
        ctl[i] = (struct ctlmap){ 1, c, p, ports[p].ctl_txn, b[7], le16(b + 8), now_ms() };
        b[7] = ports[p].ctl_txn;
    } else {
        int j; for (j = 0; j < MAXCID; j++)
            if (cids[j].used && cids[j].client == c && cids[j].port == p && cids[j].svc == svc && cids[j].cid == cid) break;
        if (j == MAXCID) { LOGW("client %d: svc %u cid %u not owned", c, svc, cid); return; }
    }
    for (int tries = 0; tries < 50; tries++) {
        ssize_t w = write(ports[p].fd, b, n);
        if (w == (ssize_t)n) return;
        if (w < 0 && (errno == EAGAIN || errno == EINTR)) { usleep(10000); continue; }
        LOGW("port %d write: %s", p, w < 0 ? strerror(errno) : "short");
        port_fail(p);
        return;
    }
}

static int listen_at(const char *dir)
{
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    snprintf(a.sun_path, sizeof a.sun_path, "%s/qmux_connect_socket", dir);
    int s = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (s < 0) return -1;
    unlink(a.sun_path);
    if (bind(s, (struct sockaddr *)&a, sizeof a) || listen(s, 8)) { LOGW("listen %s: %s", a.sun_path, strerror(errno)); close(s); return -1; }
    chmod(a.sun_path, 0660);
    LOGI("listening on %s", a.sun_path);
    return s;
}

/* the proprietary QMUX client library (still linked by stock rild/netmgrd
 * until they are replaced) removes sockets in these directories: re-create ours
 * whenever its path is gone or now names another file */
static void check_sockets(void)
{
    for (unsigned i = 0; i < NSOCK; i++) {
        char path[108]; struct stat st;
        snprintf(path, sizeof path, "%s/qmux_connect_socket", sock_dirs[i]);
        if (lsock[i] >= 0 && !stat(path, &st) && st.st_ino == lino[i]) continue;
        if (lsock[i] >= 0) { LOGW("%s vanished: re-creating", path); close(lsock[i]); }
        lsock[i] = listen_at(sock_dirs[i]);
        lino[i] = (lsock[i] >= 0 && !stat(path, &st)) ? st.st_ino : 0;
    }
}

int main(void)
{
    signal(SIGPIPE, SIG_IGN);
    for (int i = 0; i < NPORTS; i++) { ports[i].fd = -1; ports[i].retry_at = 0; }
    for (int c = 0; c < MAXCLI; c++) cli[c].fd = -1;
    for (unsigned i = 0; i < NSOCK; i++) lsock[i] = -1;
    check_sockets();
    static uint8_t buf[BUF];
    long long next_check = now_ms() + 1000;
    for (;;) {
        if (now_ms() >= next_check) { check_sockets(); next_check = now_ms() + 1000; }
        struct pollfd pf[NPORTS + NSOCK + MAXCLI]; int who[NPORTS + NSOCK + MAXCLI], n = 0;
        long long t = now_ms(); int timeout = 1000;
        for (int i = 0; i < NPORTS; i++) {
            if (ports[i].fd < 0 && t >= ports[i].retry_at) port_open(i);
            if (ports[i].fd >= 0) { pf[n] = (struct pollfd){ ports[i].fd, POLLIN }; who[n++] = i; }
        }
        for (unsigned i = 0; i < NSOCK; i++) if (lsock[i] >= 0) { pf[n] = (struct pollfd){ lsock[i], POLLIN }; who[n++] = 100 + i; }
        for (int c = 0; c < MAXCLI; c++) if (cli[c].fd >= 0) { pf[n] = (struct pollfd){ cli[c].fd, POLLIN }; who[n++] = 200 + c; }
        if (poll(pf, n, timeout) <= 0) continue;
        for (int k = 0; k < n; k++) {
            if (!pf[k].revents) continue;
            int w = who[k];
            if (w < 100) {
                if (ports[w].fd < 0) continue;
                if (pf[k].revents & (POLLERR | POLLHUP | POLLNVAL)) { port_fail(w); continue; }
                ssize_t r = read(ports[w].fd, buf, sizeof buf);
                if (r > 0) from_modem(w, buf, r);
                else if (r < 0 && errno != EAGAIN && errno != EINTR) port_fail(w);
            } else if (w < 200) {
                int s = accept4(lsock[w - 100], NULL, NULL, SOCK_CLOEXEC | SOCK_NONBLOCK);
                if (s < 0) continue;
                int c; for (c = 0; c < MAXCLI && cli[c].fd >= 0; c++) ;
                if (c == MAXCLI) { LOGW("too many clients"); close(s); continue; }
                cli[c].fd = s; cli[c].port = 0;
                struct ucred cr; socklen_t cl = sizeof cr;
                if (!getsockopt(s, SOL_SOCKET, SO_PEERCRED, &cr, &cl)) LOGI("client %d: pid %d uid %d via %s", c, cr.pid, cr.uid, sock_dirs[w - 100]);
            } else {
                int c = w - 200;
                if (cli[c].fd < 0) continue;
                ssize_t r = recv(cli[c].fd, buf, sizeof buf, 0);
                if (r <= 0) { if (r == 0 || (errno != EAGAIN && errno != EINTR)) { LOGI("client %d gone", c); client_drop(c, 1); } continue; }
                from_client(c, buf, r);
            }
        }
    }
}
