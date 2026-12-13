/*
 * fqmi.c - minimal FLOSS QMI (QMUX) client. See fqmi.h.
 * SPDX-License-Identifier: GPL-2.0-only
 */
#include "fqmi.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

static void log_stderr(const char *fmt, ...)
{
    va_list ap; va_start(ap, fmt); vfprintf(stderr, fmt, ap); va_end(ap); fputc('\n', stderr);
}
void (*fqmi_log)(const char *fmt, ...) = log_stderr;

struct fqmi_pending {
    struct fqmi_pending *next;
    uint8_t svc, cid;
    uint16_t txn, id;
    int done;
    struct fqmi_msg *rsp;
};

void fqmi_init_msg(struct fqmi_msg *m) { memset(m, 0, offsetof(struct fqmi_msg, tlv)); }

int fqmi_put(struct fqmi_msg *m, uint8_t type, const void *v, uint16_t len)
{
    if ((size_t)m->len + 3 + len > sizeof m->tlv) return -ENOSPC;
    uint8_t *p = m->tlv + m->len;
    p[0] = type; p[1] = len & 0xff; p[2] = len >> 8;
    if (len) memcpy(p + 3, v, len);
    m->len += 3 + len;
    return 0;
}
int fqmi_put_u8(struct fqmi_msg *m, uint8_t t, uint8_t v) { return fqmi_put(m, t, &v, 1); }
int fqmi_put_u16(struct fqmi_msg *m, uint8_t t, uint16_t v) { uint8_t b[2] = { v & 0xff, v >> 8 }; return fqmi_put(m, t, b, 2); }
int fqmi_put_u32(struct fqmi_msg *m, uint8_t t, uint32_t v)
{ uint8_t b[4] = { v & 0xff, (v >> 8) & 0xff, (v >> 16) & 0xff, v >> 24 }; return fqmi_put(m, t, b, 4); }

const uint8_t *fqmi_get(const struct fqmi_msg *m, uint8_t type, uint16_t *len)
{
    size_t o = 0;
    while (o + 3 <= m->len) {
        uint16_t l = fqmi_le16(m->tlv + o + 1);
        if (o + 3 + l > m->len) return NULL;
        if (m->tlv[o] == type) { if (len) *len = l; return m->tlv + o + 3; }
        o += 3 + l;
    }
    return NULL;
}
int fqmi_get_u8(const struct fqmi_msg *m, uint8_t t, uint8_t *v)
{ uint16_t l; const uint8_t *p = fqmi_get(m, t, &l); if (!p || l < 1) return -1; *v = p[0]; return 0; }
int fqmi_get_u16(const struct fqmi_msg *m, uint8_t t, uint16_t *v)
{ uint16_t l; const uint8_t *p = fqmi_get(m, t, &l); if (!p || l < 2) return -1; *v = fqmi_le16(p); return 0; }
int fqmi_get_u32(const struct fqmi_msg *m, uint8_t t, uint32_t *v)
{ uint16_t l; const uint8_t *p = fqmi_get(m, t, &l); if (!p || l < 4) return -1; *v = fqmi_le32(p); return 0; }

static void trace(const char *dir, const uint8_t *b, size_t n)
{
    char s[3 * 48 + 1]; size_t k = 0;
    for (size_t i = 0; i < n && i < 48; i++) k += snprintf(s + k, sizeof s - k, "%02x ", b[i]);
    fqmi_log("%s %zu: %s%s", dir, n, s, n > 48 ? "..." : "");
}

/* parse one QMUX frame into m; returns 0 or -1 */
static int parse(const uint8_t *b, size_t n, struct fqmi_msg *m)
{
    if (n < 6 || b[0] != 0x01 || fqmi_le16(b + 1) + 1u != n) return -1;
    fqmi_init_msg(m);
    m->svc = b[4]; m->cid = b[5];
    size_t h;
    if (m->svc == QMI_CTL) {
        if (n < 12) return -1;
        m->type = b[6] & 0x01 ? 2 : b[6] & 0x02 ? 4 : 0;
        m->txn = b[7]; m->id = fqmi_le16(b + 8); m->len = fqmi_le16(b + 10); h = 12;
    } else {
        if (n < 13) return -1;
        m->type = b[6] & 0x06;
        m->txn = fqmi_le16(b + 7); m->id = fqmi_le16(b + 9); m->len = fqmi_le16(b + 11); h = 13;
    }
    if (h + m->len > n || m->len > sizeof m->tlv) return -1;
    memcpy(m->tlv, b + h, m->len);
    return 0;
}

static void *rx_thread(void *arg)
{
    struct fqmi *q = arg;
    static __thread uint8_t buf[FQMI_MAX_MSG + 16];
    struct fqmi_msg *m = malloc(sizeof *m);
    while (m) {
        struct pollfd p = { .fd = q->fd, .events = POLLIN };
        int r = poll(&p, 1, 500);
        pthread_mutex_lock(&q->lock);
        int dead = q->dead;
        pthread_mutex_unlock(&q->lock);
        if (dead) break;
        if (r <= 0) continue;
        ssize_t n = (p.revents & POLLIN) ? read(q->fd, buf, sizeof buf) : -1;
        if (n == 0 || (n < 0 && (p.revents & (POLLERR | POLLHUP)) && q->is_sock) ||
            (n < 0 && errno != EINTR && errno != EAGAIN && q->is_sock)) {
            fqmi_log("fqmi: link to %s lost", q->path);
            pthread_mutex_lock(&q->lock); q->dead = 1; pthread_cond_broadcast(&q->cond); pthread_mutex_unlock(&q->lock);
            if (q->ind_cb) q->ind_cb(q->ind_ctx, NULL);
            break;
        }
        if (n < 0) { usleep(p.revents & (POLLERR | POLLHUP) ? 200000 : 100000); continue; }  /* modem port not ready */
        if (q->trace) trace("rx", buf, n);
        if (parse(buf, n, m)) { fqmi_log("fqmi: bad frame (%zd bytes)", n); continue; }
        if (m->type == 2) {
            pthread_mutex_lock(&q->lock);
            struct fqmi_pending *w;
            for (w = q->pending; w; w = w->next)
                if (!w->done && w->svc == m->svc && w->txn == m->txn && (m->svc == QMI_CTL || w->cid == m->cid)) break;
            if (w) { memcpy(w->rsp, m, offsetof(struct fqmi_msg, tlv) + m->len); w->done = 1; pthread_cond_broadcast(&q->cond); }
            pthread_mutex_unlock(&q->lock);
            if (!w) fqmi_log("fqmi: unmatched response svc %u cid %u txn %u id 0x%04x", m->svc, m->cid, m->txn, m->id);
        } else if (m->type == 4 && q->ind_cb) {
            q->ind_cb(q->ind_ctx, m);
        }
    }
    free(m);
    return NULL;
}

int fqmi_open(struct fqmi *q, const char *path, fqmi_ind_cb cb, void *ctx)
{
    return fqmi_open_port(q, path, 0, cb, ctx);
}

int fqmi_open_port(struct fqmi *q, const char *path, int port, fqmi_ind_cb cb, void *ctx)
{
    memset(q, 0, sizeof *q);
    snprintf(q->path, sizeof q->path, "%s", path);
    if (!strncmp(path, "/dev/socket/", 12)) {
        struct sockaddr_un a = { .sun_family = AF_UNIX };
        snprintf(a.sun_path, sizeof a.sun_path, "%s", path);
        q->fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
        if (q->fd < 0) return -errno;
        if (connect(q->fd, (struct sockaddr *)&a, sizeof a)) { int e = errno; close(q->fd); return -e; }
        q->is_sock = 1;
        if (port) { uint8_t sel[2] = { 0xF0, (uint8_t)port }; if (send(q->fd, sel, 2, MSG_NOSIGNAL) != 2) { close(q->fd); return -EIO; } }
    } else {
        q->fd = open(path, O_RDWR | O_NONBLOCK | O_CLOEXEC);
        if (q->fd < 0) return -errno;
        int bits = TIOCM_DTR;      /* rmnet_usb_ctrl: DTR tells the modem a client is present */
        if (ioctl(q->fd, TIOCMBIS, &bits) < 0) {
            int b = 0; ioctl(q->fd, TIOCMGET, &b); b |= TIOCM_DTR;
            if (ioctl(q->fd, TIOCMSET, &b) < 0) fqmi_log("fqmi: DTR on %s: %s", path, strerror(errno));
        }
    }
    pthread_mutex_init(&q->lock, NULL);
    pthread_condattr_t ca; pthread_condattr_init(&ca); pthread_condattr_setclock(&ca, CLOCK_MONOTONIC);
    pthread_cond_init(&q->cond, &ca);
    q->next_txn = 1; q->ctl_txn = 1;
    q->ind_cb = cb; q->ind_ctx = ctx;
    if (pthread_create(&q->rx, NULL, rx_thread, q)) { close(q->fd); return -EAGAIN; }
    return 0;
}

void fqmi_close(struct fqmi *q)
{
    pthread_mutex_lock(&q->lock); q->dead = 1; pthread_cond_broadcast(&q->cond); pthread_mutex_unlock(&q->lock);
    if (q->is_sock) shutdown(q->fd, SHUT_RDWR);
    if (!pthread_equal(pthread_self(), q->rx)) pthread_join(q->rx, NULL); else pthread_detach(q->rx);
    close(q->fd);
}

static int send_frame(struct fqmi *q, uint8_t svc, uint8_t cid, uint16_t txn, uint16_t id, const struct fqmi_msg *req)
{
    uint8_t b[FQMI_MAX_MSG + 16];
    uint16_t tl = req ? req->len : 0;
    size_t h = svc == QMI_CTL ? 12 : 13, n = h + tl;
    if (n > sizeof b) return -EMSGSIZE;
    b[0] = 0x01; b[1] = (n - 1) & 0xff; b[2] = (n - 1) >> 8; b[3] = 0x00; b[4] = svc; b[5] = cid;
    if (svc == QMI_CTL) { b[6] = 0; b[7] = txn & 0xff; b[8] = id & 0xff; b[9] = id >> 8; b[10] = tl & 0xff; b[11] = tl >> 8; }
    else { b[6] = 0; b[7] = txn & 0xff; b[8] = txn >> 8; b[9] = id & 0xff; b[10] = id >> 8; b[11] = tl & 0xff; b[12] = tl >> 8; }
    if (tl) memcpy(b + h, req->tlv, tl);
    if (q->trace) trace("tx", b, n);
    for (int tries = 0; tries < 50; tries++) {
        ssize_t w = q->is_sock ? send(q->fd, b, n, MSG_NOSIGNAL) : write(q->fd, b, n);
        if (w == (ssize_t)n) return 0;
        if (w < 0 && (errno == EAGAIN || errno == EINTR)) { usleep(20000); continue; }
        return w < 0 ? -errno : -EIO;
    }
    return -ETIMEDOUT;
}

int fqmi_request(struct fqmi *q, uint8_t svc, uint8_t cid, uint16_t id,
                 const struct fqmi_msg *req, struct fqmi_msg *rsp, int timeout_ms)
{
    struct fqmi_pending w = { .svc = svc, .cid = cid, .id = id, .rsp = rsp };
    if (rsp) fqmi_init_msg(rsp);            /* a failed request leaves an empty response */
    pthread_mutex_lock(&q->lock);
    if (q->dead) { pthread_mutex_unlock(&q->lock); return -ENOTCONN; }
    if (svc == QMI_CTL) { if (!++q->ctl_txn) q->ctl_txn = 1; w.txn = q->ctl_txn; }
    else { if (!++q->next_txn) q->next_txn = 1; w.txn = q->next_txn; }
    w.next = q->pending; q->pending = &w;
    pthread_mutex_unlock(&q->lock);
    int rc = send_frame(q, svc, cid, w.txn, id, req);
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    ts.tv_sec += timeout_ms / 1000; ts.tv_nsec += (long)(timeout_ms % 1000) * 1000000L;
    if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }
    pthread_mutex_lock(&q->lock);
    while (!rc && !w.done && !q->dead)
        if (pthread_cond_timedwait(&q->cond, &q->lock, &ts) == ETIMEDOUT) rc = -ETIMEDOUT;
    for (struct fqmi_pending **pp = &q->pending; *pp; pp = &(*pp)->next) if (*pp == &w) { *pp = w.next; break; }
    pthread_mutex_unlock(&q->lock);
    if (rc) return rc;
    if (!w.done) return -EIO;
    uint16_t l; const uint8_t *r = fqmi_get(rsp, 0x02, &l);
    if (!r || l < 4) return -EPROTO;
    return fqmi_le16(r) ? fqmi_le16(r + 2) ? fqmi_le16(r + 2) : 0xffff : 0;
}

int fqmi_alloc_cid(struct fqmi *q, uint8_t svc)
{
    struct fqmi_msg req, rsp; fqmi_init_msg(&req); fqmi_put_u8(&req, 0x01, svc);
    int rc = fqmi_request(q, QMI_CTL, 0, 0x0022, &req, &rsp, 5000);
    if (rc) return rc > 0 ? -EPROTO : rc;
    uint16_t l; const uint8_t *p = fqmi_get(&rsp, 0x01, &l);
    if (!p || l < 2 || p[0] != svc) return -EPROTO;
    return p[1];
}

int fqmi_release_cid(struct fqmi *q, uint8_t svc, uint8_t cid)
{
    struct fqmi_msg req, rsp; fqmi_init_msg(&req);
    uint8_t v[2] = { svc, cid }; fqmi_put(&req, 0x01, v, 2);
    return fqmi_request(q, QMI_CTL, 0, 0x0023, &req, &rsp, 5000);
}
