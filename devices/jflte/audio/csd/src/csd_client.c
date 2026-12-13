/*
 * csd_client.c - FLOSS libcsd-client for the GT-I9505 (fusion3: APQ8064 + MDM9215).
 *
 * The LineageOS audio HAL (hardware/qcom/audio-caf/msm8960, platform.c) dlopens
 * libcsd-client.so when ro.baseband=mdm and calls csd_client_* around voice calls.
 * The voice vocoder runs on the modem; this library drives the modem's Core
 * Sound Driver (QMI service 0x14) over QMUX through fqmuxd
 * (/dev/socket/qmux_audio), using the FLOSS fqmi client (radio/src).
 *
 * Message ids, TLV layouts and the call sequence come from static analysis of
 * the stock library (its IDL tables decoded with tools/idl_dump.py using the
 * BSD-3 qualcomm/qmi-framework format; the call order from a Ghidra decompile).
 * See ../CSD_PROTOCOL.md. No proprietary code or tables are linked or copied.
 * SPDX-License-Identifier: GPL-2.0-only
 */
#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <android/log.h>
#include <sys/system_properties.h>
#include "fqmi.h"

#define TAG "csd-client-floss"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, TAG, __VA_ARGS__)
#define EXPORT __attribute__((visibility("default")))

#define QMI_CSD 0x14
#define CSD_SOCK "/dev/socket/qmux_audio/qmux_connect_socket"
/* Per-request timeout. The HAL calls this library from audio policy commands
 * that audioserver aborts after 5 s (TimeCheck), so one request may never
 * take that long; after a timeout the session counts as stalled (see csd_req). */
#define TMO 3000

/* request ids (CSD_PROTOCOL.md) */
enum {
    CSD_INIT = 0x21, CSD_DEINIT = 0x22, CSD_OPEN_STREAM_PASSIVE = 0x23,
    CSD_OPEN_CONTEXT_FULL = 0x25, CSD_OPEN_MANAGER_PASSIVE = 0x26, CSD_OPEN_DEVICE_CONTROL = 0x27,
    CSD_CLOSE = 0x28, CSD_DEV_ENABLE = 0x29, CSD_DEV_DISABLE = 0x2a, CSD_DEV_AFE_LOOPBACK = 0x2b,
    CSD_VC_SET_DEVICE_CONFIG = 0x33, CSD_VC_ENABLE = 0x34, CSD_VC_DISABLE = 0x35,
    CSD_VC_SET_RX_VOLUME_INDEX = 0x36, CSD_VS_SET_MUTE = 0x3e, CSD_VS_SET_UI_PROPERTY = 0x4c,
    CSD_VM_ATTACH_CONTEXT = 0x55, CSD_VM_DETACH_CONTEXT = 0x56, CSD_VM_START_VOICE = 0x57,
    CSD_VM_STOP_VOICE = 0x58, CSD_VM_SET_TTY_MODE = 0x5b, CSD_VM_SET_WIDEVOICE = 0x5c,
    CSD_VS_START_RECORD = 0x4e, CSD_VS_STOP_RECORD = 0x4f,
    CSD_VS_START_PLAYBACK = 0xa1, CSD_VS_STOP_PLAYBACK = 0xa2,
};
/* in-call record/music devices and record tap points (from the stock client) */
#define DEV_INCALL_REC_STEREO 0x2d
#define DEV_INCALL_MUSIC      0x2e
#define DEV_INCALL_REC_MONO   0x2f
#define TAP_NONE       0x10f78
#define TAP_STREAM_END 0x10f79
#define REC_MIX_MODE   0x10f7b
#define VOICE_MODULE_ST   0x10ee3   /* slow talk */
#define VOICE_MODULE_FENS 0x10eeb
#define VOICE_PARAM_MOD_ENABLE 0x10e00
#define CSD_NETWORK_ID    0x10037
#define VOICE_NAME "default modem voice"

/* client states, as the stock client: */
enum { ST_DEINIT = -2, ST_RESET = -1, ST_NONE = 0, ST_READY = 1, ST_CALL = 2, ST_DEV_OFF = 3,
       ST_LOOPBACK = 12, ST_REBUILD = 4 /* modem alive but the session is wedged: close handles, reopen */ };

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t wake = PTHREAD_COND_INITIALIZER;
static pthread_t thr;
static int thr_started;
static struct fqmi q;
static int q_open, cid = -1;
static int closing;               /* set while this library closes the link itself */
static int bringup;               /* service thread opens/closes the link without the lock */
static int stalled;               /* a request timed out: fail fast until the session is rebuilt */
static int start_pending;         /* start_voice arrived before the session was up */
static int resume_call;           /* session lost while the HAL is in a call: start it again */
static int state = ST_NONE;
static uint32_t h_dc, h_stream, h_ctx, h_mgr;
/* call settings kept across calls (defaults as the stock client: handset) */
static int rx_dev = 7, tx_dev = 4, ec_dev = 0x2b;
static uint32_t tty_mode = 0x10, wb_flag;     /* acdb_settings & 0xf0, & 0x800 */
static uint32_t vol_index = 3, mute;
static uint8_t widevoice, slowtalk, fens;
static int rec_req, rec_mode, rec_on, pb_req, pb_on;    /* in-call record / music */
/* The HAL asks for in-call record/music before it opens the APQ PCM whose
 * SLIMbus channels the modem joins, and the modem's device enable fails until
 * they exist; the service thread starts them a little later (deferred work). */
static long long rec_due, pb_due;      /* CLOCK_MONOTONIC ms, 0 = nothing pending */
static int rec_tries, pb_tries;
static long long now_ms(void)
{
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000LL + t.tv_nsec / 1000000;
}

static void qlog(const char *fmt, ...)
{
    va_list ap; va_start(ap, fmt); __android_log_vprint(ANDROID_LOG_DEBUG, TAG, fmt, ap); va_end(ap);
}

static void lose_session(int st);

static void link_cb(void *ctx, const struct fqmi_msg *ind)
{
    (void)ctx;
    if (ind) return;              /* CSD indications are not needed */
    if (__atomic_load_n(&closing, __ATOMIC_SEQ_CST)) return;   /* our own fqmi_close */
    pthread_mutex_lock(&lock);
    if (state != ST_DEINIT) {
        LOGE("QMUX link lost (modem restart?): handles are gone");
        lose_session(ST_RESET);
    }
    pthread_cond_broadcast(&wake);
    pthread_mutex_unlock(&lock);
}

/* the session is gone or wedged (lock held): the service thread rebuilds it
 * and, if the HAL is still in a call, starts the voice session again */
static void lose_session(int st)
{
    if (state == ST_CALL || state == ST_DEV_OFF) resume_call = 1;
    state = st;
    pthread_cond_broadcast(&wake);
}

/* ---- request helpers ---------------------------------------------------- */
static void put_le32(uint8_t *p, uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }

/* Send a CSD request; checks the QMI result and the CSD status TLV
 * (0x10 for control/open responses, 0x12 for command responses). */
static int csd_req(uint16_t id, const struct fqmi_msg *req, struct fqmi_msg *rsp, const char *what)
{
    struct fqmi_msg tmp;
    if (!rsp) rsp = &tmp;
    if (!q_open || cid < 0) return -ENOTCONN;
    if (stalled) return -ETIMEDOUT;
    struct timespec t0, t1; clock_gettime(CLOCK_MONOTONIC, &t0);
    int r = fqmi_request(&q, QMI_CSD, (uint8_t)cid, id, req, rsp, TMO);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    long ms = (t1.tv_sec - t0.tv_sec) * 1000 + (t1.tv_nsec - t0.tv_nsec) / 1000000;
    if (ms > 500) LOGI("%s (0x%02x) took %ld ms", what, id, ms);
    if (r == -ETIMEDOUT) {
        stalled = 1;
        LOGE("%s (0x%02x): no response in %d ms", what, id, TMO);
        /* Called with the lock held outside bring-up: hand the session to the
         * service thread for a rebuild; later requests fail at once. */
        if (!__atomic_load_n(&bringup, __ATOMIC_SEQ_CST)) lose_session(ST_REBUILD);
        return r;
    }
    if (r) { LOGE("%s (0x%02x): QMI error %d", what, id, r); return r < 0 ? r : -EIO; }
    /* status TLV: 0x11 for close (0x10 echoes the handle), 0x12 for the
     * voice commands (0x33 and up), 0x10 for the control/open requests */
    uint32_t st;
    uint8_t stl = id == CSD_CLOSE ? 0x11 : id >= CSD_VC_SET_DEVICE_CONFIG ? 0x12 : 0x10;
    if (!fqmi_get_u32(rsp, stl, &st) && st) { LOGE("%s (0x%02x): CSD status 0x%x", what, id, st); return -EIO; }
    return 0;
}

static int req_h(uint16_t id, uint32_t h, const char *what)          /* {handle} */
{
    struct fqmi_msg m; fqmi_init_msg(&m); fqmi_put_u32(&m, 1, h);
    return csd_req(id, &m, NULL, what);
}

static int req_h_tok(uint16_t id, uint32_t h, const char *what)      /* {handle, token} */
{
    struct fqmi_msg m; fqmi_init_msg(&m); fqmi_put_u32(&m, 1, h); fqmi_put_u32(&m, 2, 0);
    return csd_req(id, &m, NULL, what);
}

static int req_h_tok_v(uint16_t id, uint32_t h, uint32_t v, const char *what) /* {handle, {token, v}} */
{
    uint8_t b[8]; put_le32(b, 0); put_le32(b + 4, v);
    struct fqmi_msg m; fqmi_init_msg(&m); fqmi_put_u32(&m, 1, h); fqmi_put(&m, 2, b, 8);
    return csd_req(id, &m, NULL, what);
}

static int open_handle(uint16_t id, const void *v, uint16_t len, uint32_t *h, const char *what)
{
    struct fqmi_msg m, r; fqmi_init_msg(&m);
    if (len) fqmi_put(&m, 1, v, len);
    int e = csd_req(id, &m, &r, what);
    if (e) return e;
    if (fqmi_get_u32(&r, 0x11, h)) { LOGE("%s: no handle", what); return -EIO; }
    return 0;
}

/* sample rate the stock client derives from an ACDB device id */
static uint32_t dev_rate(int id)
{
    if (id - 0x80u >= 2) { if (id > 200) id -= 200; else if (id > 100) id -= 100; }
    if ((id >= 0x30 && id <= 0x33) || id == 0x80 || id == 0x81) return wb_flag ? 16000 : 8000;
    if (id == 0x26 || id == 0x27) return 16000;
    return 48000;
}

static int dev_list(uint16_t id, int a, int b, int with_cfg, const char *what)
{
    uint8_t v[1 + 2 * 12]; int n = 0, ids[2];
    if (a != -1) ids[n++] = a;
    if (b != -1) ids[n++] = b;
    if (!n) return 0;
    uint8_t *p = v; *p++ = (uint8_t)n;
    for (int i = 0; i < n; i++) {
        put_le32(p, (uint32_t)ids[i]); p += 4;
        if (with_cfg) { put_le32(p, dev_rate(ids[i])); put_le32(p + 4, 16); p += 8; }
    }
    struct fqmi_msg m; fqmi_init_msg(&m);
    fqmi_put_u32(&m, 1, h_dc); fqmi_put(&m, 2, v, (uint16_t)(p - v));
    return csd_req(id, &m, NULL, what);
}
#define dev_enable(rx, tx)  dev_list(CSD_DEV_ENABLE, rx, tx, 1, "enable_device")
#define dev_disable(rx, tx) dev_list(CSD_DEV_DISABLE, rx, tx, 0, "disable_device")

static int set_device_config(void)
{
    uint8_t b[20];
    put_le32(b, 0); put_le32(b + 4, (uint32_t)tx_dev); put_le32(b + 8, (uint32_t)rx_dev);
    put_le32(b + 12, dev_rate(tx_dev)); put_le32(b + 16, dev_rate(rx_dev));
    struct fqmi_msg m; fqmi_init_msg(&m); fqmi_put_u32(&m, 1, h_ctx); fqmi_put(&m, 2, b, 20);
    return csd_req(CSD_VC_SET_DEVICE_CONFIG, &m, NULL, "set_device_config");
}

static int set_stream_mute(void)
{
    uint8_t b[12]; put_le32(b, 0); put_le32(b + 4, 0); put_le32(b + 8, mute);
    struct fqmi_msg m; fqmi_init_msg(&m); fqmi_put_u32(&m, 1, h_stream); fqmi_put(&m, 2, b, 12);
    return csd_req(CSD_VS_SET_MUTE, &m, NULL, "set_stream_mute");
}

static int set_ui_property(uint32_t module, uint8_t enable)
{
    uint8_t b[19]; put_le32(b, 0); put_le32(b + 4, module); put_le32(b + 8, VOICE_PARAM_MOD_ENABLE);
    b[12] = 1; b[13] = 0; b[14] = enable;   /* u16 data length, then the data */
    struct fqmi_msg m; fqmi_init_msg(&m); fqmi_put_u32(&m, 1, h_stream); fqmi_put(&m, 2, b, 15);
    return csd_req(CSD_VS_SET_UI_PROPERTY, &m, NULL, "set_ui_property");
}

static int set_tty(void)
{
    if (rx_dev != 0x66 && tx_dev != 0x65) return 0;      /* only on the TTY devices */
    uint32_t mode = tty_mode == 0x40 ? 2 : tty_mode == 0x80 ? 1 : tty_mode == 0x20 ? 3 : 0;
    return req_h_tok_v(CSD_VM_SET_TTY_MODE, h_mgr, mode, "set_tty_mode");
}

/* ---- service bring-up and teardown (caller holds lock) ---------------- */
static void close_link(void)
{
    if (q_open) {
        if (cid >= 0) fqmi_release_cid(&q, QMI_CSD, (uint8_t)cid);
        __atomic_store_n(&closing, 1, __ATOMIC_SEQ_CST);
        fqmi_close(&q);
        __atomic_store_n(&closing, 0, __ATOMIC_SEQ_CST);
    }
    q_open = 0; cid = -1;
    h_dc = h_stream = h_ctx = h_mgr = 0;
}

static int service_init(void)
{
    stalled = 0;
    if (fqmi_open(&q, CSD_SOCK, link_cb, NULL)) return -errno;
    q_open = 1;
    cid = fqmi_alloc_cid(&q, QMI_CSD);
    if (cid < 0) { LOGE("CSD service: no client id (%d)", cid); close_link(); return -ENODEV; }
    if (csd_req(CSD_INIT, NULL, NULL, "csd_init")) { close_link(); return -EIO; }
    /* 0x23 takes the bare name; 0x25 and 0x26 take a struct whose string
     * member carries a one-byte length (0x26 is that struct alone) */
    uint8_t ctx[1 + sizeof VOICE_NAME - 1 + 8];
    ctx[0] = sizeof VOICE_NAME - 1; memcpy(ctx + 1, VOICE_NAME, sizeof VOICE_NAME - 1);
    put_le32(ctx + sizeof VOICE_NAME, 2); put_le32(ctx + sizeof VOICE_NAME + 4, CSD_NETWORK_ID);
    if (open_handle(CSD_OPEN_DEVICE_CONTROL, NULL, 0, &h_dc, "open_device_control") ||
        open_handle(CSD_OPEN_STREAM_PASSIVE, VOICE_NAME, sizeof VOICE_NAME - 1, &h_stream, "open_stream_passive_control") ||
        open_handle(CSD_OPEN_CONTEXT_FULL, ctx, sizeof ctx, &h_ctx, "open_context_full_control") ||
        open_handle(CSD_OPEN_MANAGER_PASSIVE, ctx, sizeof VOICE_NAME, &h_mgr, "open_manager_passive_control")) {
        if (h_mgr) req_h(CSD_CLOSE, h_mgr, "close");
        if (h_ctx) req_h(CSD_CLOSE, h_ctx, "close");
        if (h_stream) req_h(CSD_CLOSE, h_stream, "close");
        if (h_dc) req_h(CSD_CLOSE, h_dc, "close");
        csd_req(CSD_DEINIT, NULL, NULL, "csd_deinit");
        close_link();
        return -EIO;
    }
    LOGI("CSD ready: client %d, handles dc %u stream %u context %u manager %u", cid, h_dc, h_stream, h_ctx, h_mgr);
    return 0;
}

static void service_deinit(int close_handles)
{
    if (q_open && close_handles) {         /* modem alive: close our handles there */
        req_h(CSD_CLOSE, h_mgr, "close manager");
        req_h(CSD_CLOSE, h_ctx, "close context");
        req_h(CSD_CLOSE, h_stream, "close stream");
        req_h(CSD_CLOSE, h_dc, "close device control");
        csd_req(CSD_DEINIT, NULL, NULL, "csd_deinit");
    }
    close_link();
}

static int record_start(void);
static int playback_start(void);

static int voice_start_locked(void);

/* Open or close the link without holding the lock, so that HAL calls never
 * wait behind QMUX/QMI timeouts (audioserver aborts a HAL call after 5 s).
 * Only this thread touches the link while state is ST_NONE: HAL calls use it
 * only in the ready and call states. Called and returning with the lock held. */
static int link_io(int op)          /* 0 open, 1 close link, 2 close handles + link */
{
    __atomic_store_n(&bringup, 1, __ATOMIC_SEQ_CST);
    pthread_mutex_unlock(&lock);
    int r = 0;
    if (op == 0) r = service_init();
    else service_deinit(op == 2);
    pthread_mutex_lock(&lock);
    __atomic_store_n(&bringup, 0, __ATOMIC_SEQ_CST);
    return r;
}

/* service thread: brings the service up (again after a modem restart or a
 * stalled session), starts a call that the HAL asked for meanwhile, and runs
 * the deferred in-call record/music starts */
static void *init_thread(void *arg)
{
    (void)arg;
    int fails = 0;
    long long t0 = now_ms();
    pthread_mutex_lock(&lock);
    while (state != ST_DEINIT) {
        if (state == ST_RESET || state == ST_REBUILD) {
            int op = state == ST_REBUILD ? 2 : 1;
            int resume = start_pending || resume_call;
            state = ST_NONE;
            rec_on = pb_on = 0; rec_due = pb_due = 0;
            resume_call = 0;
            link_io(op);
            start_pending = resume;
            t0 = now_ms();
            continue;
        }
        if (state == ST_NONE) {
            int r = link_io(0);
            if (state == ST_DEINIT) break;
            if (!r && state == ST_NONE) {
                state = ST_READY;
                LOGI("CSD session up after %lld ms (%d failed attempt(s))", now_ms() - t0, fails);
                fails = 0;
                if (start_pending) {
                    start_pending = 0;
                    LOGI("starting the voice session the HAL asked for earlier");
                    if (voice_start_locked()) LOGE("deferred start_voice failed");
                }
                pthread_cond_broadcast(&wake);
                continue;
            }
            if (!r) continue;                               /* link lost during bring-up: state is ST_RESET */
            if (!fails) LOGE("CSD session not up yet (%d), retrying", r);
            struct timespec t; clock_gettime(CLOCK_REALTIME, &t);
            t.tv_sec += ++fails < 15 ? 2 : 30;              /* fqmuxd or modem not up yet */
            pthread_cond_timedwait(&wake, &lock, &t);
            continue;
        }
        int incall = state == ST_CALL || state == ST_DEV_OFF;
        long long now = now_ms(), next = 0;
        if (rec_due && (!incall || !rec_req || rec_on)) rec_due = 0;
        if (pb_due && (!incall || !pb_req || pb_on)) pb_due = 0;
        if (rec_due && now >= rec_due) {
            if (record_start() && ++rec_tries < 2) rec_due = now_ms() + 1000;
            else { if (!rec_on) LOGE("in-call record could not start"); rec_due = 0; }
            continue;
        }
        if (pb_due && now >= pb_due) {
            if (playback_start() && ++pb_tries < 2) pb_due = now_ms() + 1000;
            else { if (!pb_on) LOGE("in-call music could not start"); pb_due = 0; }
            continue;
        }
        if (rec_due) next = rec_due;
        if (pb_due && (!next || pb_due < next)) next = pb_due;
        if (!next) { pthread_cond_wait(&wake, &lock); continue; }
        struct timespec t; clock_gettime(CLOCK_REALTIME, &t);
        long long add = next - now;
        t.tv_sec += add / 1000; t.tv_nsec += (add % 1000) * 1000000;
        if (t.tv_nsec >= 1000000000) { t.tv_sec++; t.tv_nsec -= 1000000000; }
        pthread_cond_timedwait(&wake, &lock, &t);
    }
    service_deinit(1);
    pthread_mutex_unlock(&lock);
    return NULL;
}

/* ---- in-call record and music (stream session) ------------------------ */
static int rec_dev(void) { return rec_mode == 1 ? DEV_INCALL_REC_STEREO : DEV_INCALL_REC_MONO; }

static int record_start(void)
{
    if (rec_on) return 0;
    if (dev_enable(rec_dev(), -1)) return -1;
    uint32_t rx_tap = 0, tx_tap = 0;
    if (rec_mode == 0) { rx_tap = TAP_STREAM_END; tx_tap = TAP_NONE; }
    else if (rec_mode == 1) { rx_tap = TAP_STREAM_END; tx_tap = TAP_STREAM_END; }
    struct fqmi_msg m; fqmi_init_msg(&m);
    fqmi_put_u32(&m, 1, h_stream); fqmi_put_u32(&m, 2, 0); fqmi_put_u32(&m, 3, rx_tap); fqmi_put_u32(&m, 4, tx_tap);
    fqmi_put_u32(&m, 0x10, (uint32_t)rec_dev()); fqmi_put_u32(&m, 0x11, REC_MIX_MODE);
    if (csd_req(CSD_VS_START_RECORD, &m, NULL, "start_record")) { dev_disable(rec_dev(), -1); return -1; }
    rec_on = 1;
    return 0;
}

static int record_stop(void)
{
    if (!rec_on) return 0;
    int r = req_h_tok(CSD_VS_STOP_RECORD, h_stream, "stop_record") ? -1 : 0;
    rec_on = 0;
    if (dev_disable(rec_dev(), -1)) r = -1;
    return r;
}

static int playback_start(void)
{
    if (pb_on) return 0;
    if (dev_enable(DEV_INCALL_MUSIC, -1)) return -1;
    struct fqmi_msg m; fqmi_init_msg(&m);
    fqmi_put_u32(&m, 1, h_stream); fqmi_put_u32(&m, 2, 0); fqmi_put_u32(&m, 3, DEV_INCALL_MUSIC);
    if (csd_req(CSD_VS_START_PLAYBACK, &m, NULL, "start_playback")) { dev_disable(DEV_INCALL_MUSIC, -1); return -1; }
    pb_on = 1;
    return 0;
}

static int playback_stop(void)
{
    if (!pb_on) return 0;
    int r = req_h_tok(CSD_VS_STOP_PLAYBACK, h_stream, "stop_playback") ? -1 : 0;
    pb_on = 0;
    if (dev_disable(DEV_INCALL_MUSIC, -1)) r = -1;
    return r;
}

/* ---- call sequence ---------------------------------------------------- */
static int attach_voice(void)
{
    if (dev_enable(rx_dev, tx_dev)) return -1;
    if (set_device_config() || req_h_tok(CSD_VC_ENABLE, h_ctx, "enable_context")) goto dev_off;
    if (req_h_tok_v(CSD_VM_ATTACH_CONTEXT, h_mgr, h_ctx, "attach_context")) goto ctx_off;
    return 0;
ctx_off:
    req_h_tok(CSD_VC_DISABLE, h_ctx, "disable_context");
dev_off:
    dev_disable(rx_dev, tx_dev);
    return -1;
}

static int detach_voice(void)
{
    int r = 0;
    if (req_h_tok_v(CSD_VM_DETACH_CONTEXT, h_mgr, h_ctx, "detach_context")) r = -1;
    if (req_h_tok(CSD_VC_DISABLE, h_ctx, "disable_context")) r = -1;
    if (dev_disable(rx_dev, tx_dev)) r = -1;
    return r;
}

/* the call start sequence (lock held, state ST_READY) */
static int voice_start_locked(void)
{
    if (attach_voice()) return -1;
    if (req_h_tok_v(CSD_VM_SET_WIDEVOICE, h_mgr, widevoice, "set_widevoice") ||
        set_ui_property(VOICE_MODULE_ST, slowtalk) || set_ui_property(VOICE_MODULE_FENS, fens) || set_tty())
        LOGE("start_voice: a voice setting failed (call continues)");
    if (stalled) return -1;
    if (req_h_tok(CSD_VM_START_VOICE, h_mgr, "start_voice_manager")) { if (!stalled) detach_voice(); return -1; }
    state = ST_CALL;
    if (req_h_tok_v(CSD_VC_SET_RX_VOLUME_INDEX, h_ctx, vol_index, "set_rx_volume_index")) LOGE("start_voice: volume %u failed", vol_index);
    if (set_stream_mute()) LOGE("start_voice: mute %u failed", mute);
    if (rec_req) { rec_due = now_ms() + 300; rec_tries = 0; }
    if (pb_req) { pb_due = now_ms() + 300; pb_tries = 0; }
    if (rec_req || pb_req) pthread_cond_broadcast(&wake);
    return 0;
}

static int start_voice(void)
{
    pthread_mutex_lock(&lock);
    LOGI("start_voice: state %d rx %d tx %d", state, rx_dev, tx_dev);
    int r = -1;
    if (state == ST_NONE || state == ST_RESET || state == ST_REBUILD) {
        /* never block the HAL on the bring-up: the service thread starts the
         * call as soon as the session is up */
        LOGI("start_voice: CSD session not up yet, starting the call when it is");
        start_pending = 1;
        r = 0;
    } else if (state != ST_READY) LOGE("start_voice: invalid state %d", state);
    else r = voice_start_locked();
    pthread_mutex_unlock(&lock);
    return r;
}

static int stop_voice(void)
{
    pthread_mutex_lock(&lock);
    LOGI("stop_voice: state %d", state);
    int r = -1;
    if (state == ST_CALL || state == ST_DEV_OFF) {
        r = req_h_tok(CSD_VM_STOP_VOICE, h_mgr, "stop_voice_manager") ? -1 : 0;
        if (record_stop()) LOGE("stop_voice: stopping in-call record failed");
        if (playback_stop()) LOGE("stop_voice: stopping in-call music failed");
        if (state == ST_CALL && detach_voice()) r = -1;
        if (r || stalled) {
            /* the stock client stays in the call state here and refuses every
             * later call; rebuild the session instead */
            LOGE("stop_voice failed: rebuilding the CSD session");
            state = ST_REBUILD;
            pthread_cond_broadcast(&wake);
        } else state = ST_READY;
    } else if (state == ST_NONE || state == ST_RESET || state == ST_REBUILD) {
        if (start_pending || resume_call) LOGI("stop_voice: call ended before the session was up");
        r = 0;
    } else LOGE("stop_voice: invalid state %d", state);
    start_pending = resume_call = 0;
    pthread_mutex_unlock(&lock);
    return r;
}

/* ---- exported API (signatures as the HAL's platform.h, non-NEW_CSDCLIENT) */
EXPORT int csd_client_init(void)
{
    pthread_mutex_lock(&lock);
    if (thr_started) { pthread_mutex_unlock(&lock); return 0; }
    fqmi_log = qlog;
    state = ST_NONE;
    int r = pthread_create(&thr, NULL, init_thread, NULL);
    if (!r) thr_started = 1;
    pthread_mutex_unlock(&lock);
    LOGI("csd_client_init: %s", r ? strerror(r) : "service thread started");
    return r ? -r : 0;
}

EXPORT int csd_client_deinit(void)
{
    pthread_mutex_lock(&lock);
    if (!thr_started) { pthread_mutex_unlock(&lock); return 0; }
    state = ST_DEINIT;
    pthread_cond_broadcast(&wake);
    pthread_mutex_unlock(&lock);
    pthread_join(thr, NULL);
    thr_started = 0;
    return 0;
}

EXPORT int csd_client_enable_device(int rx, int tx, uint32_t flags)
{
    pthread_mutex_lock(&lock);
    int n = rx > 200 ? rx - 200 : rx > 100 ? rx - 100 : rx;
    rx_dev = rx; tx_dev = tx;
    ec_dev = (n == 10 || n == 0xf || n == 0x1a) ? 0x2c : (n == 0x27 || n == 0x30 || n == 0x32) ? 0x3c : 0x2b;
    tty_mode = flags & 0xf0; wb_flag = flags & 0x800;
    LOGI("enable_device: rx %d tx %d ec %d flags 0x%x state %d", rx, tx, ec_dev, flags, state);
    int r = 0;
    if (state == ST_DEV_OFF) {
        if (attach_voice()) { r = -1; lose_session(stalled ? ST_REBUILD : ST_RESET); }
        else state = ST_CALL;
    }
    pthread_mutex_unlock(&lock);
    return r;
}

EXPORT int csd_client_disable_device(void)
{
    pthread_mutex_lock(&lock);
    LOGI("disable_device: rx %d tx %d state %d", rx_dev, tx_dev, state);
    int r = 0;
    if (state == ST_CALL) {
        r = detach_voice();
        if (state == ST_CALL) state = ST_DEV_OFF;     /* a stalled request already handed it over */
    }
    pthread_mutex_unlock(&lock);
    return r;
}

EXPORT int csd_client_start_voice_og(void) { return start_voice(); }
EXPORT int csd_client_stop_voice_og(void) { return stop_voice(); }
EXPORT int csd_client_start_voice(void) { return start_voice(); }
EXPORT int csd_client_stop_voice(void) { return stop_voice(); }

EXPORT int csd_client_volume(int volume)
{
    char v[PROP_VALUE_MAX] = "";
    int steps = __system_property_get("ro.config.vc_call_vol_steps", v) > 0 ? atoi(v) : 5;
    pthread_mutex_lock(&lock);
    vol_index = (uint32_t)(int)(steps * (100 - volume) * 0.01 + 0.5);
    int r = 0;
    if (state == ST_CALL || state == ST_DEV_OFF)
        r = req_h_tok_v(CSD_VC_SET_RX_VOLUME_INDEX, h_ctx, vol_index, "set_rx_volume_index") ? -1 : 0;
    LOGI("volume %d -> index %u, state %d, rc %d", volume, vol_index, state, r);
    pthread_mutex_unlock(&lock);
    return r;
}

EXPORT int csd_client_volume_index(int index)
{
    pthread_mutex_lock(&lock);
    vol_index = (uint32_t)index;
    int r = 0;
    if (state == ST_CALL || state == ST_DEV_OFF)
        r = req_h_tok_v(CSD_VC_SET_RX_VOLUME_INDEX, h_ctx, vol_index, "set_rx_volume_index") ? -1 : 0;
    pthread_mutex_unlock(&lock);
    return r;
}

EXPORT int csd_client_mic_mute(int m)
{
    pthread_mutex_lock(&lock);
    mute = (uint32_t)m;
    int r = 0;
    if (state == ST_CALL || state == ST_DEV_OFF) r = set_stream_mute() ? -1 : 0;
    LOGI("mic_mute %d, state %d, rc %d", m, state, r);
    pthread_mutex_unlock(&lock);
    return r;
}

static int ui_flag(uint8_t *store, uint32_t module, uint8_t flag)
{
    pthread_mutex_lock(&lock);
    *store = flag;
    int r = (state == ST_CALL || state == ST_DEV_OFF) ? (set_ui_property(module, flag) ? -1 : 0) : 0;
    pthread_mutex_unlock(&lock);
    return r;
}
EXPORT int csd_client_slow_talk(uint8_t flag) { return ui_flag(&slowtalk, VOICE_MODULE_ST, flag); }
EXPORT int csd_client_fens(uint8_t flag) { return ui_flag(&fens, VOICE_MODULE_FENS, flag); }

EXPORT int csd_client_wide_voice(uint8_t flag)
{
    pthread_mutex_lock(&lock);
    widevoice = flag;
    int r = (state == ST_CALL || state == ST_DEV_OFF) ? (req_h_tok_v(CSD_VM_SET_WIDEVOICE, h_mgr, flag, "set_widevoice") ? -1 : 0) : 0;
    pthread_mutex_unlock(&lock);
    return r;
}

/* In-call record (rec_mode 0 mono, 1 stereo) and in-call music: requested at
 * any time, active while a call runs (as the stock client). */
EXPORT int csd_client_start_record(int mode)
{
    pthread_mutex_lock(&lock);
    if (rec_on && mode != rec_mode) record_stop();
    rec_req = 1; rec_mode = mode;
    int r = 0;
    if ((state == ST_CALL || state == ST_DEV_OFF) && !rec_on) {
        rec_due = now_ms() + 300; rec_tries = 0; pthread_cond_broadcast(&wake);
    }
    LOGI("start_record mode %d, state %d, rc %d", mode, state, r);
    pthread_mutex_unlock(&lock);
    return r;
}

EXPORT int csd_client_stop_record(void)
{
    pthread_mutex_lock(&lock);
    rec_req = 0;
    int r = record_stop();
    pthread_mutex_unlock(&lock);
    return r;
}

EXPORT int csd_client_start_playback(void)
{
    pthread_mutex_lock(&lock);
    pb_req = 1;
    int r = 0;
    if ((state == ST_CALL || state == ST_DEV_OFF) && !pb_on) {
        pb_due = now_ms() + 300; pb_tries = 0; pthread_cond_broadcast(&wake);
    }
    LOGI("start_playback, state %d, rc %d", state, r);
    pthread_mutex_unlock(&lock);
    return r;
}

EXPORT int csd_client_stop_playback(void)
{
    pthread_mutex_lock(&lock);
    pb_req = 0;
    int r = playback_stop();
    pthread_mutex_unlock(&lock);
    return r;
}

/* AFE loopback on the modem (factory test path): mic -> MDM AFE -> earpiece */
EXPORT int csd_client_pcm_loopback_start(int rx, int tx)
{
    pthread_mutex_lock(&lock);
    int r = -1;
    if (state != ST_READY) { LOGE("loopback: invalid state %d", state); goto out; }
    rx_dev = rx; tx_dev = tx;
    if (dev_enable(rx, tx)) goto out;
    uint8_t b[12]; put_le32(b, (uint32_t)tx); put_le32(b + 4, (uint32_t)rx); b[8] = 1; b[9] = 1; b[10] = 0;
    struct fqmi_msg m; fqmi_init_msg(&m); fqmi_put_u32(&m, 1, h_dc); fqmi_put(&m, 2, b, 11);
    if (csd_req(CSD_DEV_AFE_LOOPBACK, &m, NULL, "start_afe_loopback")) { dev_disable(rx, tx); goto out; }
    state = ST_LOOPBACK;
    r = 0;
out:
    pthread_mutex_unlock(&lock);
    return r;
}

EXPORT int csd_client_pcm_loopback_stop(void)
{
    pthread_mutex_lock(&lock);
    int r = -1;
    if (state == ST_LOOPBACK) {
        uint8_t b[12]; put_le32(b, (uint32_t)tx_dev); put_le32(b + 4, (uint32_t)rx_dev); b[8] = 0; b[9] = 1; b[10] = 0;
        struct fqmi_msg m; fqmi_init_msg(&m); fqmi_put_u32(&m, 1, h_dc); fqmi_put(&m, 2, b, 11);
        r = csd_req(CSD_DEV_AFE_LOOPBACK, &m, NULL, "stop_afe_loopback") ? -1 : 0;
        if (dev_disable(rx_dev, tx_dev)) r = -1;
        if (state == ST_LOOPBACK) state = ST_READY;
    }
    pthread_mutex_unlock(&lock);
    return r;
}

/* state for test tools: 1 ready, 2 in call, <=0 not ready */
EXPORT int csd_client_floss_state(void)
{
    pthread_mutex_lock(&lock); int s = state; pthread_mutex_unlock(&lock); return s;
}
