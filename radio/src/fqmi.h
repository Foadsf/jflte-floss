/*
 * fqmi.h - minimal FLOSS QMI (QMUX) client for the GT-I9505 MDM9215 modem.
 *
 * Transport: the GPL kernel driver drivers/net/usb/rmnet_usb_ctrl.c exposes
 * each HSIC QMUX control port as /dev/hsicctlN. One write() is one QMUX frame
 * (sent as CDC SEND_ENCAPSULATED_COMMAND), one read() returns one frame. The
 * driver keeps a single receive queue per port, so a port has exactly one
 * owner process. Message ids and TLVs follow libqmi's data JSON files (LGPL).
 * SPDX-License-Identifier: GPL-2.0-only
 */
#ifndef FQMI_H
#define FQMI_H
#include <stdint.h>
#include <stddef.h>
#include <pthread.h>

enum { QMI_CTL = 0x00, QMI_WDS = 0x01, QMI_DMS = 0x02, QMI_NAS = 0x03, QMI_WMS = 0x05,
       QMI_PDS = 0x06, QMI_VOICE = 0x09, QMI_UIM = 0x0B, QMI_PBM = 0x0C, QMI_LOC = 0x10,
       QMI_WDA = 0x1A };

#define FQMI_MAX_MSG 8192

/* a parsed or built QMI message body (TLV area) */
struct fqmi_msg {
    uint8_t svc, cid;
    uint16_t id, txn;
    uint8_t type;            /* 0 request, 2 response, 4 indication */
    uint16_t len;            /* TLV bytes used */
    uint8_t tlv[FQMI_MAX_MSG];
};

typedef void (*fqmi_ind_cb)(void *ctx, const struct fqmi_msg *ind);

struct fqmi_pending;
struct fqmi {
    int fd;
    char path[64];
    pthread_t rx;
    pthread_mutex_t lock;
    pthread_cond_t cond;
    uint16_t next_txn;
    uint8_t ctl_txn;
    struct fqmi_pending *pending;
    fqmi_ind_cb ind_cb;
    void *ind_ctx;
    int dead;
    int is_sock;
    int trace;               /* log every frame (own code only) */
};

/* open a transport and start the receive thread:
 *  - /dev/hsicctlN: the modem port itself (asserts DTR; root/qmuxd only)
 *  - /dev/socket/qmux_X/qmux_connect_socket: the FLOSS fqmuxd, which
 *    serves modem port `port` to this client.
 * The indication callback is called with ind == NULL once if the link is
 * lost (daemon exit or modem restart); the client must then reopen. */
int fqmi_open(struct fqmi *q, const char *path, fqmi_ind_cb cb, void *ctx);
int fqmi_open_port(struct fqmi *q, const char *path, int port, fqmi_ind_cb cb, void *ctx);
void fqmi_close(struct fqmi *q);
/* CTL: allocate / release a client id for a service; returns cid or -errno */
int fqmi_alloc_cid(struct fqmi *q, uint8_t svc);
int fqmi_release_cid(struct fqmi *q, uint8_t svc, uint8_t cid);
/* send a request and wait for the response (timeout_ms). rsp->tlv holds the
 * response TLVs. Returns the QMI error code (0 = success) or -errno. */
int fqmi_request(struct fqmi *q, uint8_t svc, uint8_t cid, uint16_t id,
                 const struct fqmi_msg *req, struct fqmi_msg *rsp, int timeout_ms);

/* TLV building */
void fqmi_init_msg(struct fqmi_msg *m);
int fqmi_put(struct fqmi_msg *m, uint8_t type, const void *v, uint16_t len);
int fqmi_put_u8(struct fqmi_msg *m, uint8_t type, uint8_t v);
int fqmi_put_u16(struct fqmi_msg *m, uint8_t type, uint16_t v);
int fqmi_put_u32(struct fqmi_msg *m, uint8_t type, uint32_t v);
/* TLV lookup: pointer to value, *len set; NULL if absent */
const uint8_t *fqmi_get(const struct fqmi_msg *m, uint8_t type, uint16_t *len);
int fqmi_get_u8(const struct fqmi_msg *m, uint8_t type, uint8_t *v);
int fqmi_get_u16(const struct fqmi_msg *m, uint8_t type, uint16_t *v);
int fqmi_get_u32(const struct fqmi_msg *m, uint8_t type, uint32_t *v);
static inline uint16_t fqmi_le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static inline uint32_t fqmi_le32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

extern void (*fqmi_log)(const char *fmt, ...);
#endif
