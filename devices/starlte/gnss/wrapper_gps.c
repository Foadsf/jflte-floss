// SPDX-License-Identifier: Apache-2.0
/*
 * libwrappergps: translates between the messages of the GPS daemon (gpsd) and those of the modem, which it reaches through
 * libsecril-client. Used for network positioning: cell information, assistance data, SUPL and LPP, also in emergency calls.
 *
 * Three forms of message, all little endian unless noted:
 *   from gpsd    0x0e, gpsd's id, 16-bit big-endian length, payload; gpsd states 4 bytes more than it has filled in
 *   to modem     0x0e, gpsd's id, 16-bit big-endian total length, class (0, 1 or 2), body
 *   body         32-bit length of the body, 0x11 (GPS), the modem's id, operation (2 get, 3 set, 4 confirm), payload
 * A notification from the modem is a body, and gpsd gets one byte with its own id, then the payload. Most payloads are the
 * same on both sides; the functions below handle the others. NOTES.md has the table of all messages.
 *
 * Written from the observed behaviour of the stock library; test_wrapper_gps compares the two byte by byte. All sizes
 * and counts are checked here, which the stock library does not do. Answers of the modem carry nothing gpsd needs.
 */
#include <android/log.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define API __attribute__((visibility("default")))
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "wrapperGPS", __VA_ARGS__)
#define COUNT(a) (sizeof(a) / sizeof *(a))

typedef struct RilClient RilClient;
typedef int (*message_t)(RilClient *, const void *data, size_t len);
typedef int (*error_t)(void *, int);

// libsecril-client and libsecnativefeature
extern RilClient *OpenClient_RILD(void);
extern int CloseClient_RILD(RilClient *), Connect_RILD(RilClient *), Connect_RILD_Second(RilClient *), Disconnect_RILD(RilClient *), isConnected_RILD(RilClient *);
extern int RegisterRequestCompleteHandler(RilClient *, uint32_t id, message_t), RegisterUnsolicitedHandler(RilClient *, uint32_t id, message_t);
extern int RegisterErrorCallback(RilClient *, error_t, void *data), InvokeOemRequestHookRaw(RilClient *, char *data, size_t len);
extern const char *SecNativeFeature_getString(const char *name);

enum {
    OEM_HOOK_RAW = 59, UNSOL_GPS = 11009,
    GPSD_HEAD = 4, GPSD_MAX = 4096,             // stock accepts at most 4096 bytes from gpsd
    FRAME_HEAD = 5, BODY_HEAD = 7, FRAME_MAX = 4096,
    PAYLOAD_MAX = 0x11c6,                       // the longest notification
    GPS = 0x11, GET = 2, SET = 3, CONFIRM = 4,
    EPDU = 0x400,                               // LPP: a byte with the id, 16 bits with the size, and room for this much data
};

static message_t gpsd_message; static error_t gpsd_error;   // set by gpsd, used in the reading thread of libsecril-client
static const char *sales_code;

static uint32_t get16(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8; }
static uint32_t get32(const uint8_t *p) { return get16(p) | get16(p + 2) << 16; }
static void put16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t *p, uint32_t v) { put16(p, v); put16(p + 2, v >> 16); }
static uint32_t min(uint32_t a, uint32_t b) { return a < b ? a : b; }
// Bytes from..to have the same place in both messages
static void same(uint8_t *out, const uint8_t *in, size_t from, size_t to) { memcpy(out + from, in + from, to - from); }

/* ---- gpsd -> modem. `out` is all zero before the call; `in` has GPSD_MAX bytes, zero after the end of the message ---- */

static void cell_info(uint8_t *out, const uint8_t *in) { out[0] = in[0]; if (in[0] == 2) out[1] = in[1]; }     // 2: a second byte is valid

// The 32-bit kind says which of three blocks is filled in: location, measurements or requested assistance data
static void measure_position(uint8_t *out, const uint8_t *in) {
    uint32_t kind = get32(in + 1);
    same(out, in, 0, 5);
    if (kind == 0) {
        same(out, in, 0xac, 0xf9);
        if (in[0xf8] < 0x80) same(out, in, 0xf9, 0xf9 + 8 * (out[0xf8] = (uint8_t)min(in[0xf8], 15)));
    } else if (kind == 1) {
        same(out, in, 5, 0xb);
        same(out, in, 0xc, 0xc + 10 * (out[0xb] = (uint8_t)min(in[0xb], 16)));
    } else if (kind == 2) {
        // The modem has room for 15 entries: what follows gpsd's 16 entries starts one entry earlier there
        same(out, in, 0x171, 0x17a);
        out[0x178] = (uint8_t)min(in[0x178], 16);
        same(out, in, 0x17a, 0x17a + 2 * min(in[0x178], 15));
        memcpy(out + 0x198, in + 0x19a, 0x17);
    }
}
static void ganss_position(uint8_t *out, const uint8_t *in) { same(out, in, 0, 0x1b0); memcpy(out + 0x1b0, in + 0x1b2, 0x13d); }
static void is801_pseudoranges(uint8_t *out, const uint8_t *in) { same(out, in, 0, 5); same(out, in, 6, 6 + 10 * (out[5] = (uint8_t)min(in[5], 32))); }

// Start of a session. The modem's message is mostly fixed values; modes 1 and 2 have two more fields if the byte at 0x11 is set
static void fix_request(uint8_t *out, const uint8_t *in) {
    uint8_t mode = in[5];
    same(out, in, 0, 4);
    out[8] = in[4]; out[9] = 1; out[0xa] = mode == 1 ? 2 : mode == 2 ? 3 : 1;
    memcpy(out + 0xb, in + 6, 4);
    out[0x13] = 1; out[0x1b] = in[0x11];
    if ((mode == 1 || mode == 2) && in[0x11]) { memcpy(out + 0x1c, in + 0xa, 4); memcpy(out + 0x24, in + 0xe, 2); }
}

// LPP. Bits of the byte at 4 say which parts are valid; the last part is always the EPDU
static void lpp_capabilities(uint8_t *out, const uint8_t *in) { same(out, in, 0, in[4] & 2 ? 0x1a9 + EPDU : 0x1a6); }
static void lpp_assistance_request(uint8_t *out, const uint8_t *in) { same(out, in, 0, in[4] & 8 ? 0x252 + EPDU : 0x24f); }
static void lpp_location(uint8_t *out, const uint8_t *in) {
    uint8_t parts = in[4] & 3;
    bool epdu = in[4] & 0x10, both = !epdu && (in[4] & 0x20);   // 0x20: all from 0x22 on, and what is before it if the byte at 5 says so
    if (epdu) parts |= 0x10;
    if (both) parts |= in[5] & 3 ? 0x21 : 0x20;
    same(out, in, 0, 4); out[4] = parts;
    if (parts & 1) same(out, in, 5, 0x22);
    if ((parts & 2) || both) same(out, in, 0x22, 0x2d6);
    if (epdu || both) same(out, in, 0x2d6, 0x2d9 + EPDU);
}
static void lpp_error(uint8_t *out, const uint8_t *in) {
    same(out, in, 0, in[4] & 0x30 ? 9 + EPDU : 6);
    if ((in[4] & 0x30) == 0x20) out[4] = 0x20;
}
static void supl_lpp(uint8_t *out, const uint8_t *in) { same(out, in, 0, in[4] & 0x14 ? 0x26a : 0x269); }

// `size` bytes of payload go to the modem. Without a function they are gpsd's, unless `blank` says to send zeros
static const struct request { uint8_t id, modem_id, op, class; uint16_t size; bool blank; void (*convert)(uint8_t *, const uint8_t *); } requests[] = {
    {0x06, 0x11, SET,     1, 0,     0, NULL},                    // end of session
    {0x0c, 0x04, GET,     1, 0,     0, NULL},                    // device state
    {0x2b, 0x2b, CONFIRM, 0, 0x47,  0, NULL},                    // GANSS capability for WCDMA
    {0x2c, 0x2c, SET,     0, 2,     0, NULL},                    // GPS capability for WCDMA
    {0x30, 0x30, CONFIRM, 0, 0x2ed, 0, ganss_position},
    {0x31, 0x21, GET,     0, 0,     0, NULL},                    // extended GSM radio signal information
    {0x32, 0x22, SET,     0, 0xdd,  1, NULL},                    // location request by the phone (MO-LR)
    {0x34, 0x24, SET,     0, 0xdd,  1, NULL},                    // release GPS
    {0x35, 0x25, CONFIRM, 0, 0x1af, 0, measure_position},
    {0x36, 0x26, CONFIRM, 0, 2,     0, NULL},                    // answer to a location request from the network (MT-LR)
    {0x37, 0x28, SET,     0, 1,     0, NULL},                    // frequency aiding
    {0x38, 0x2a, SET,     0, 1,     0, NULL},                    // control plane on or off
    {0x40, 0x31, SET,     1, 1,     0, NULL},                    // lock mode
    {0x41, 0x01, SET,     1, 0,     0, NULL},                    // open
    {0x42, 0x34, SET,     1, 0,     0, NULL},                    // IS-801 frequency aiding
    {0x43, 0x33, SET,     1, 0,     0, NULL},                    // IS-801 precise time aiding
    {0x44, 0x36, SET,     1, 0x146, 0, is801_pseudoranges},
    {0x45, 0x0b, SET,     1, 0x46,  0, fix_request},
    {0x47, 0x32, SET,     1, 0,     0, NULL},                    // reference location
    {0x50, 0x28, SET,     1, 0x170, 0, NULL},                    // position for the UTS test interface
    {0x52, 0x52, SET,     2, 0x5a9, 0, lpp_capabilities},
    {0x53, 0x53, SET,     2, 0x652, 0, lpp_assistance_request},
    {0x56, 0x56, SET,     2, 0x6d9, 0, lpp_location},
    {0x57, 0x57, SET,     2, 0x409, 0, lpp_error},
    {0x58, 0x58, SET,     2, 1,     0, NULL},                    // LPP support
    {0x60, 0x60, SET,     2, 2,     0, NULL},                    // ready for SUPL messages from the network
    {0x61, 0x61, CONFIRM, 2, 2,     0, NULL},                    // SUPL message received
    {0x62, 0x62, SET,     2, 0x26a, 0, supl_lpp},
    {0x63, 0x63, SET,     2, 2,     0, cell_info},               // enhanced cell information, LTE
    {0x64, 0x64, SET,     0, 2,     0, cell_info},               // enhanced cell information, WCDMA
    {0x65, 0x65, CONFIRM, 2, 0x1a,  0, NULL},                    // answer to "retrieve location information"
};

API int wrpperCheckConnectRILD(RilClient *c) {  // [sic]
    if (isConnected_RILD(c)) return 0;
    int r = Connect_RILD(c);
    if (r) LOGE("no connection to the radio daemon (%d)", r);
    return r ? -1 : 0;
}

API int wrapperSendInvokeOemRequestHookRaw(const void *body, RilClient *c, int len, const char *name, uint8_t id, uint8_t class) {
    (void)name;
    uint8_t f[FRAME_MAX];
    if (len < 0 || len > FRAME_MAX - FRAME_HEAD) { LOGE("message %#x: bad length %d", id, len); return -1; }
    size_t n = FRAME_HEAD + (size_t)len;
    f[0] = 0x0e; f[1] = id; f[2] = (uint8_t)(n >> 8); f[3] = (uint8_t)n; f[4] = class;
    memcpy(f + FRAME_HEAD, body, (size_t)len);
    int r = InvokeOemRequestHookRaw(c, (char *)f, n);
    if (r < 0) LOGE("message %#x: not sent (%d)", id, r);
    return r;
}

API int wrapperInvokeOemRequestHookRaw(RilClient *c, const void *message, size_t len) {
    const uint8_t *m = message; const struct request *q = requests, *end = requests + COUNT(requests);
    if (!m || len > GPSD_MAX) { LOGE("bad message from gpsd, %zu bytes", len); return -1; }
    while (q < end && q->id != m[1]) q++;
    if (q == end) return 0;
    uint8_t in[GPSD_MAX] = {0}, body[FRAME_MAX - FRAME_HEAD] = {0}, *out = body + BODY_HEAD;
    if (len > GPSD_HEAD) memcpy(in, m + GPSD_HEAD, len - GPSD_HEAD);
    put32(body, BODY_HEAD + (uint32_t)q->size); body[4] = GPS; body[5] = q->modem_id; body[6] = q->op;
    if (q->convert) q->convert(out, in); else if (!q->blank) memcpy(out, in, q->size);
    if (wrpperCheckConnectRILD(c)) return -1;
    return wrapperSendInvokeOemRequestHookRaw(body, c, BODY_HEAD + q->size, "", q->id, q->class) < 0 ? -1 : 0;
}

/* ---- modem -> gpsd. `out` is all zero before the call; `in` has PAYLOAD_MAX bytes, zero after the end of the message ---- */

// The size of an EPDU at `at` + 1 must fit the room for it: gpsd gets it from here
static void epdu(uint8_t *out, const uint8_t *in, size_t at) { same(out, in, at, at + 3 + EPDU); put16(out + at + 1, min(get16(in + at + 1), EPDU)); }

// A 32-bit signed count at `at`, then entries at `table`
static void entries(uint8_t *out, const uint8_t *in, size_t at, size_t table, uint32_t size, uint32_t max) {
    uint32_t n = get32(in + at);
    if (n <= INT32_MAX) { n = min(n, max); same(out, in, table, table + n * size); }
    put32(out + at, n);
}
static void assistance_data(uint8_t *out, const uint8_t *in) {
    uint32_t parts = get32(in);     // the names of parts 0x40, 0x20, 4, 2 and 0x100 are guesses from their size and order
    same(out, in, 0, 4);
    if (parts & 0x040) { same(out, in, 0x004, 0x00d); same(out, in, 0x02a, 0x07e); }                        // time
    if (parts & 0x020) same(out, in, 0x07e, 0x090);                                                         // position
    if (parts & 0x010) { same(out, in, 0x090, 0x095); entries(out, in, 0x095, 0x099, 8, 16); }              // DGPS
    if (parts & 0x008) entries(out, in, 0x119, 0x11d, 0x52, 16);                                            // ephemerides
    if (parts & 0x004) same(out, in, 0x63d, 0x645);                                                         // ionosphere
    if (parts & 0x002) same(out, in, 0x645, 0x653);                                                         // UTC
    if (parts & 0x001) { out[0x653] = in[0x653]; entries(out, in, 0x654, 0x658, 0x1e, 64); }                // almanac
    if (parts & 0x080) { same(out, in, 0xdd8, 0xddc); entries(out, in, 0xdf3, 0xdf7, 12, 16); }             // acquisition
    if (parts & 0x100) same(out, in, 0xeb7, 0xec8);                                                         // integrity
}
static void mo_location(uint8_t *out, const uint8_t *in) {
    same(out, in, 0, 0x4e); same(out, in, 0xbe, 0xce);
    memcpy(out + 5, in + 1, 4);     // the stock library repeats these four bytes and drops the ones at 5; gpsd has only ever seen this
}
static void mt_location(uint8_t *out, const uint8_t *in) { same(out, in, 0, 0x9b); same(out, in, 0x9d, 0xe0); same(out, in, 0xe1, 0x126); }
// The last field is "QoS performance"; the stock library adds one below 16
static void power_on(uint8_t *out, const uint8_t *in) { uint32_t n = get32(in + 0x18); same(out, in, 0, 0x18); put32(out + 0x18, n < 16 ? n + 1 : n); }
static void cp_pseudoranges(uint8_t *out, const uint8_t *in) { same(out, in, 0, 9); same(out, in, 9, 9 + 12 * (out[4] = (uint8_t)min(in[4], 32))); }
static void lpp_capabilities_request(uint8_t *out, const uint8_t *in) { same(out, in, 0, 6); epdu(out, in, 6); }
static void lpp_assistance(uint8_t *out, const uint8_t *in) {
    uint8_t kind = in[5];
    same(out, in, 0, 5);
    if (in[4] == 2 && (kind == 1 || kind == 2 || kind == 4 || kind == 8)) same(out, in, 5, kind == 1 ? 0x3c3 : 0xdc3);
    if (in[4] & 8) epdu(out, in, 0xdc3);
}
static void lpp_location_request(uint8_t *out, const uint8_t *in) {
    same(out, in, 0, 4); out[4] = in[4] & 0x13;
    if (in[4] & 1) same(out, in, 5, 0x1d);
    if (in[4] & 2) same(out, in, 0x1d, 0x23);
    if (in[4] & 0x10) epdu(out, in, 0x23);
}
static void lpp_error_info(uint8_t *out, const uint8_t *in) { same(out, in, 0, 6); if (in[6] || in[4] == 4) epdu(out, in, 6); }
static void supl_message(uint8_t *out, const uint8_t *in) { uint32_t n = min(get16(in + 1), 0x100); out[0] = in[0]; put16(out + 1, n); same(out, in, 3, 3 + n); }
static void wcdma_cells(uint8_t *out, const uint8_t *in) {
    same(out, in, 0, 2);
    if (in[0] == 2 && (in[2] == 1 || in[2] == 2)) same(out, in, 2, in[2] == 1 ? 0x4a : 0xc63);
}

// `size` bytes of payload go to gpsd, the modem's own unless there is a function. `us`: only for some American operators
static const struct notification { uint8_t modem_id, id; bool us; uint16_t size; void (*convert)(uint8_t *, const uint8_t *); } notifications[] = {
    {0x04, 0x01, 0, 1,      NULL},                               // device state
    {0x22, 0x31, 0, 0xce,   mo_location},
    {0x23, 0x32, 0, 0xec8,  assistance_data},
    {0x24, 0x35, 0, 0,      NULL},                               // release GPS
    {0x25, 0x33, 0, 0x0c,   NULL},                               // measure position
    {0x26, 0x34, 0, 0x126,  mt_location},
    {0x27, 0x36, 0, 0,      NULL},                               // reset assistance data
    {0x28, 0x37, 0, 2,      NULL},                               // frequency aiding
    {0x29, 0x29, 0, 0xecc,  NULL},                               // GANSS assistance data
    {0x2b, 0x2b, 0, 1,      NULL},                               // GANSS capability for WCDMA
    {0x2c, 0x2c, 0, 1,      NULL},                               // GPS capability for WCDMA
    {0x30, 0x30, 0, 0x12,   NULL},                               // measure position with GANSS
    {0x31, 0x4a, 0, 1,      NULL},                               // lock mode
    {0x32, 0x49, 0, 0x17,   NULL},                               // reference location
    {0x33, 0x42, 0, 0x17,   NULL},                               // precise time aiding
    {0x34, 0x41, 0, 0x28,   NULL},                               // frequency aiding in CDMA
    {0x35, 0x40, 0, 0x1c,   power_on},
    {0x36, 0x43, 0, 0x189,  cp_pseudoranges},
    {0x37, 0x44, 0, 0,      NULL},                               // session cancelled
    {0x51, 0x51, 0, 0x409,  lpp_capabilities_request},
    {0x54, 0x54, 0, 0x11c6, lpp_assistance},
    {0x55, 0x55, 0, 0x426,  lpp_location_request},
    {0x57, 0x57, 0, 0x409,  lpp_error_info},
    {0x60, 0x60, 1, 1,      NULL},                               // ready for SUPL messages from the network
    {0x61, 0x61, 1, 0x103,  supl_message},
    {0x62, 0x62, 0, 0x269,  NULL},                               // LPP data over SUPL
    {0x63, 0x63, 0, 0x9e,   NULL},                               // enhanced cell information, LTE
    {0x64, 0x64, 0, 0xc63,  wcdma_cells},
    {0x65, 0x65, 0, 1,      NULL},                               // retrieve location
    {0x66, 0x66, 0, 1,      NULL},                               // location for minimisation of drive tests
};   // 0x21, extended radio signal: the stock library only logs it

static bool us_operator(void) {
    const char *s = __atomic_load_n(&sales_code, __ATOMIC_ACQUIRE);
    return s && (!strcmp(s, "VZW") || !strcmp(s, "SPR") || !strcmp(s, "XAS"));
}

static int on_notification(RilClient *c, const void *data, size_t len) {
    const uint8_t *d = data; const struct notification *q = notifications, *end = notifications + COUNT(notifications);
    message_t deliver = __atomic_load_n(&gpsd_message, __ATOMIC_ACQUIRE);
    if (!d || len < BODY_HEAD) { LOGE("notification of %zu bytes", len); return 0; }
    while (q < end && q->modem_id != d[5]) q++;
    if (q == end || !deliver || (q->us && !us_operator())) return 0;
    uint8_t in[PAYLOAD_MAX] = {0}, out[1 + PAYLOAD_MAX] = {0};
    len -= BODY_HEAD;
    memcpy(in, d + BODY_HEAD, len < sizeof in ? len : sizeof in);
    out[0] = q->id;
    if (q->convert) q->convert(out + 1, in); else memcpy(out + 1, in, q->size);
    deliver(c, out, 1 + (size_t)q->size);
    return 0;
}

static int on_answer(RilClient *c, const void *data, size_t len) { (void)c; (void)data; (void)len; return -1; }
static int on_error(void *data, int e) { error_t f = __atomic_load_n(&gpsd_error, __ATOMIC_ACQUIRE); return f ? f(data, e) : -1; }

/* ---- the connection ---- */

static RilClient *open_client(void) {
    RilClient *c = OpenClient_RILD();
    int r = RegisterRequestCompleteHandler(c, OEM_HOOK_RAW, on_answer);
    if (!r) r = RegisterUnsolicitedHandler(c, UNSOL_GPS, on_notification);
    if (!r) r = RegisterErrorCallback(c, on_error, NULL);
    if (!r) return c;
    LOGE("cannot register with libsecril-client (%d)", r);
    CloseClient_RILD(c);
    return NULL;
}
API RilClient *wrapperOpenClient_RILD(void) {
    __atomic_store_n(&sales_code, SecNativeFeature_getString("CscFeature_GPS_ConfigAgpsSetting"), __ATOMIC_RELEASE);
    return open_client();
}
API RilClient *wrapperOpenClient_RILD_second(void) { return open_client(); }
API int wrapperCloseClient_RILD(RilClient *c) { return CloseClient_RILD(c); }
API int wrapperConnect_RILD(RilClient *c) { return Connect_RILD(c); }
API int wrapperConnect_RILD_second(RilClient *c) { return Connect_RILD_Second(c); }
API int wrapperisConnected_RILD(RilClient *c) { return isConnected_RILD(c); }
API int wrapperDisconnect_RILD(RilClient *c) { return Disconnect_RILD(c); }

// gpsd has one handler for everything, whatever client and id it names
API int wrapperRegisterUnsolicitedHandler(RilClient *c, int id, message_t f) { (void)c; (void)id; __atomic_store_n(&gpsd_message, f, __ATOMIC_RELEASE); return 0; }
API int wrapperRegisterRequestCompleteHandler(RilClient *c, int id, message_t f) { (void)c; (void)id; (void)f; return 0; }    // never called, as in the stock library
API int wrapperRegisterErrorCallback(RilClient *c, error_t f) { (void)c; __atomic_store_n(&gpsd_error, f, __ATOMIC_RELEASE); return 0; }
