// SPDX-License-Identifier: Apache-2.0
/*
 * libsecril-client: lets the audio HAL (libaudio-ril) and the GPS daemon (libwrappergps) talk to the radio daemon.
 *
 * The daemon listens on the abstract sockets VND_Multiclient and VND_Multiclient2, one per SIM. Messages in both
 * directions are records: a big-endian 32-bit length, then little-endian 32-bit words and data padded to a multiple of 4.
 *   request       59 (RIL_REQUEST_OEM_HOOK_RAW), token, length, data
 *   answer        0, token, error, length, data
 *   notification  1, id, length, data
 * A token is one bit, so at most 32 requests wait for their answer. The stock library keeps the tokens of unanswered
 * requests when the connection breaks, so after 32 of them it sends nothing until it is reopened; here a new connection
 * starts with all tokens. Written from the behaviour of the stock library;
 * test_helpers compares the two. Only the functions that something on the phone calls are here.
 */
#include <android/log.h>
#include <endian.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/uio.h>
#include <unistd.h>

#define API __attribute__((visibility("default")))
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "RILClient", __VA_ARGS__)
enum { OK, AGAIN, INIT, INVAL, CONNECT, IO, RESOURCE, UNKNOWN };
enum { SLOTS = 32, MAX_RECORD = 8192, OEM_HOOK_RAW = 59, UNSOL_RESET = 11020 };

// libcutils and libhardware_legacy
extern int socket_local_client(const char *name, int space, int type);
extern int acquire_wake_lock(int lock, const char *id);
extern int release_wake_lock(const char *id);

typedef struct RilClient { struct client *c; } RilClient;
typedef int (*handler_t)(RilClient *, const void *data, size_t len);
struct slot { uint32_t id; handler_t fn; };
struct client {
    pthread_mutex_t lock, send_lock;    // lock: everything below; send_lock: one request at a time on the socket
    pthread_t reader; bool running;     // running: the thread exists and has not been joined
    bool connected; int sock, stop[2];
    uint32_t tokens; uint32_t request[SLOTS];   // tokens in use, and the request each was given to
    struct slot done[SLOTS], unsol[SLOTS];
    int (*error)(void *, int); void *error_data;
};

static struct slot *find(struct slot *t, uint32_t id) { for (int i = 0; i < SLOTS; i++) if (t[i].id == id) return &t[i]; return NULL; }

static int set_handler(struct client *c, struct slot *t, uint32_t id, handler_t fn) {
    int r = OK;
    pthread_mutex_lock(&c->lock);
    struct slot *s = find(t, id);
    if (!fn) { if (s) *s = (struct slot){0}; }
    else if (s || (s = find(t, 0))) *s = (struct slot){id, fn};
    else r = RESOURCE;
    pthread_mutex_unlock(&c->lock);
    return r;
}
static handler_t get_handler(struct client *c, struct slot *t, uint32_t id) {
    pthread_mutex_lock(&c->lock);
    struct slot *s = find(t, id); handler_t fn = s ? s->fn : NULL;
    pthread_mutex_unlock(&c->lock);
    return fn;
}
static void report(struct client *c, int e) { if (c->error) c->error(c->error_data, e); }

static uint32_t word(const uint8_t *p, size_t n, size_t i) { uint32_t v = 0; if (4 * i + 4 <= n) memcpy(&v, p + 4 * i, 4); return v; }

static void handle(RilClient *h, struct client *c, const uint8_t *p, size_t n) {
    if (n < 8) { if (n < 4 || word(p, n, 0) == 0) report(c, IO); return; }
    uint32_t type = word(p, n, 0), id = word(p, n, 1);
    if (type > 1) return;
    size_t head = type == 0 ? 16 : 12; uint32_t len = word(p, n, head / 4 - 1);
    const uint8_t *data = len && n >= head && len <= n - head ? p + head : NULL;
    handler_t fn;
    if (type == 0) {
        pthread_mutex_lock(&c->lock);
        bool known = id && !(id & (id - 1)) && (c->tokens & id);
        uint32_t req = 0;
        if (known) { c->tokens &= ~id; req = c->request[__builtin_ctz(id)]; }
        pthread_mutex_unlock(&c->lock);
        if (!known) { LOGE("answer with unknown token %x", id); report(c, INVAL); return; }
        if (n < 12) { report(c, IO); return; }
        uint32_t err = word(p, n, 2);
        if (err) { LOGE("request %u failed: %u", req, err); report(c, (int)err); return; }
        fn = get_handler(c, c->done, req);
    } else fn = get_handler(c, c->unsol, id);
    if (fn) fn(h, data, len);
}

struct arg { RilClient *h; struct client *c; };
static void *reader(void *p) {
    struct arg a = *(struct arg *)p; free(p);
    struct client *c = a.c;
    uint8_t buf[4 + MAX_RECORD]; size_t have = 0; bool lost = false;
    while (!lost) {
        struct pollfd f[2] = {{c->sock, POLLIN, 0}, {c->stop[0], POLLIN, 0}};
        if (poll(f, 2, -1) < 0) { if (errno == EINTR) continue; break; }
        if (f[0].revents) {
            ssize_t r = read(c->sock, buf + have, sizeof buf - have);
            if (r == 0 || (r < 0 && errno != EINTR && errno != EAGAIN)) { lost = true; break; }
            if (r > 0) have += (size_t)r;
            size_t at = 0;
            while (have - at >= 4) {
                uint32_t len; memcpy(&len, buf + at, 4); len = be32toh(len);
                if (len > MAX_RECORD) { LOGE("record of %u bytes", len); lost = true; break; }
                if (have - at - 4 < len) break;
                acquire_wake_lock(1, "client-interface");
                handle(a.h, c, buf + at + 4, len);
                release_wake_lock("client-interface");
                at += 4 + len;
            }
            memmove(buf, buf + at, have -= at);
        }
        if (f[1].revents) break;
    }
    pthread_mutex_lock(&c->lock);
    c->connected = false; close(c->sock); close(c->stop[0]); close(c->stop[1]); c->sock = -1;
    pthread_mutex_unlock(&c->lock);
    if (lost) {
        report(c, CONNECT);
        handler_t fn = get_handler(c, c->unsol, UNSOL_RESET);
        if (fn) fn(a.h, "RIL_RESET", 9);
    }
    return NULL;
}

API RilClient *OpenClient_RILD(void) {
    RilClient *h = calloc(1, sizeof *h);
    if (!h || !(h->c = calloc(1, sizeof *h->c))) { free(h); return NULL; }
    pthread_mutex_init(&h->c->lock, NULL); pthread_mutex_init(&h->c->send_lock, NULL);
    h->c->sock = -1;
    return h;
}

API int Disconnect_RILD(RilClient *h) {
    if (!h || !h->c) return INVAL;
    struct client *c = h->c;
    if (!c->running) return OK;
    pthread_mutex_lock(&c->lock);
    if (c->connected) (void)!write(c->stop[1], "x", 1);
    c->connected = false;
    pthread_mutex_unlock(&c->lock);
    if (pthread_equal(pthread_self(), c->reader)) return OK;    // called from a handler: the thread ends after it
    pthread_join(c->reader, NULL); c->running = false;
    return OK;
}

static int start(RilClient *h, const char *name) {
    if (!h || !h->c) return INVAL;
    struct client *c = h->c;
    if (c->connected) return OK;
    if (c->running) Disconnect_RILD(h);     // collect the thread of a lost connection
    int s = socket_local_client(name, 0, 1);
    if (s < 0) { LOGE("%s: %s", name, strerror(errno)); return CONNECT; }
    if (pipe2(c->stop, O_CLOEXEC) < 0) { close(s); return IO; }
    struct arg *a = malloc(sizeof *a);
    if (a) {
        *a = (struct arg){h, c}; c->sock = s; c->tokens = 0; c->connected = true;
        if (!pthread_create(&c->reader, NULL, reader, a)) { c->running = true; return OK; }
    }
    free(a); close(s); close(c->stop[0]); close(c->stop[1]); c->sock = -1; c->connected = false;
    return CONNECT;
}
API int Connect_RILD(RilClient *h) { return start(h, "VND_Multiclient"); }
API int Connect_RILD_Second(RilClient *h) { return start(h, "VND_Multiclient2"); }
API int isConnected_RILD(RilClient *h) { return h && h->c ? h->c->connected : INVAL; }

API int CloseClient_RILD(RilClient *h) {
    if (!h || !h->c) return INVAL;
    Disconnect_RILD(h);
    free(h->c); free(h);
    return OK;
}

API int RegisterUnsolicitedHandler(RilClient *h, uint32_t id, handler_t fn) { return h && h->c ? set_handler(h->c, h->c->unsol, id, fn) : INVAL; }
API int RegisterRequestCompleteHandler(RilClient *h, uint32_t id, handler_t fn) { return h && h->c ? set_handler(h->c, h->c->done, id, fn) : INVAL; }
API int RegisterErrorCallback(RilClient *h, int (*fn)(void *, int), void *data) {
    if (!h || !h->c) return INVAL;
    h->c->error = fn; h->c->error_data = data;
    return OK;
}

static int send_all(int fd, struct iovec *v, int n) {
    while (n) {
        ssize_t r = writev(fd, v, n);
        if (r < 0) { if (errno == EINTR) continue; return -1; }
        while (n && (size_t)r >= v->iov_len) { r -= (ssize_t)v->iov_len; v++; n--; }
        if (n) { v->iov_base = (char *)v->iov_base + r; v->iov_len -= (size_t)r; }
    }
    return 0;
}

static int request(RilClient *h, uint32_t id, const void *data, size_t len) {
    if (!h || !h->c) return INVAL;
    struct client *c = h->c; int r = OK, bit = 0;
    if (len > MAX_RECORD - 12) return UNKNOWN;
    pthread_mutex_lock(&c->send_lock); pthread_mutex_lock(&c->lock);
    if (!c->connected) r = CONNECT;
    else if (c->tokens == UINT32_MAX) r = AGAIN;
    else { bit = __builtin_ctz(~c->tokens); c->tokens |= 1u << bit; c->request[bit] = id; }
    int fd = c->sock;
    pthread_mutex_unlock(&c->lock);
    if (r == OK) {
        size_t pad = -len & 3; static const char zero[3];
        uint32_t head[4] = {htobe32((uint32_t)(12 + len + pad)), OEM_HOOK_RAW, 1u << bit, (uint32_t)len};
        struct iovec v[3] = {{head, sizeof head}, {(void *)data, len}, {(void *)zero, pad}};
        if (send_all(fd, v, 3) < 0) {
            LOGE("request %u: %s", id, strerror(errno)); r = UNKNOWN;
            pthread_mutex_lock(&c->lock); c->tokens &= ~(1u << bit); pthread_mutex_unlock(&c->lock);
        }
    }
    pthread_mutex_unlock(&c->send_lock);
    if (r == UNKNOWN) Disconnect_RILD(h);
    return r;
}
API int InvokeOemRequestHookRaw(RilClient *h, char *data, size_t len) { return request(h, OEM_HOOK_RAW, data, len); }

// Call audio: 8 (sound), command, big-endian length of the whole message, one or two values. The answer is not reported.
static int sound(RilClient *h, uint32_t id, uint8_t cmd, int values, int a, int b) {
    if (!h || !h->c) return INVAL;
    uint8_t m[6] = {8, cmd, 0, (uint8_t)(4 + values), (uint8_t)a, (uint8_t)b};
    set_handler(h->c, h->c->done, id, NULL);
    return request(h, id, m, 4u + (size_t)values);
}
API int SetCallVolume(RilClient *h, int type, int level) { return sound(h, 101, 3, 2, type, level); }
API int SetCallAudioPath(RilClient *h, int path, int extra) { return sound(h, 102, 5, 2, path, extra); }
API int SetCallClockSync(RilClient *h, int condition) { return sound(h, 103, 10, 1, condition, 0); }
API int SetMute(RilClient *h, int condition) { return sound(h, 105, 11, 1, condition, 0); }
API int SetTwoMicControl(RilClient *h, int device, int on) { return sound(h, 108, 13, 2, device, on); }
