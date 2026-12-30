// SPDX-License-Identifier: Apache-2.0
/*
 * Keymaster 2 module (keystore.mdfpp.so) for the Galaxy S9 (Exynos 9810).
 *
 * Keys are made, kept and used by the keymaster trusted application (TA) in the phone's secure world. Android only ever
 * holds them encrypted. This module carries the requests to the TA. A request is one DER record in a shared buffer:
 *
 *   Request ::= SEQUENCE { version INTEGER (2), keymaster INTEGER (20), command INTEGER, pid INTEGER, number [0] INTEGER,
 *       handle [1] INTEGER, data [2] OCTET STRING, data2 [3] OCTET STRING, key [4] OCTET STRING, params [8] SET OF Param }
 *   Reply ::= SEQUENCE { version INTEGER, command INTEGER, pid INTEGER, error INTEGER, number [0] INTEGER, handle [1] INTEGER,
 *       data [2] OCTET STRING, data2 [3] OCTET STRING, params [4] SET OF Param, log [5] IMPLICIT SEQUENCE OF OCTET STRING }
 *   Param ::= SEQUENCE { tag INTEGER, i [0] INTEGER, b [1] OCTET STRING }
 *
 * All fields with a [number] are optional and, except for the log, explicitly tagged.
 */
#define LOG_TAG "keymaster-floss"
#include <android/log.h>
#include <errno.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/system_properties.h>
#include <time.h>
#include <unistd.h>

#include <hardware/hardware.h>
#include <hardware/keymaster2.h>

#include "MobiCoreDriverApi.h"

#define ALOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)
#define COUNT(a) (sizeof(a) / sizeof *(a))

#define TA_PATH "/vendor/app/mcRegistry/ffffffff00000000000000000000003e.tlbin"
#define TA_SPID 0xfffffffeu
#define TIMEOUT_MS 40000

typedef keymaster2_device_t device_t; typedef keymaster_key_blob_t key_t_; typedef keymaster_blob_t blob_t;
typedef keymaster_key_param_t param_t; typedef keymaster_key_param_set_t params_t; typedef keymaster_error_t error_t;

enum { RECORD_MAX = 0x19000, DATA_MAX = 0x17c00, PARAM_BLOB_MAX = 0x2000, PARAMS_MAX = 100, PARAMS_ALL = PARAMS_MAX + 8, CERT_MAX = 0x1000 };
enum { FAILED = KM_ERROR_UNKNOWN_ERROR, NO_TA = KM_ERROR_SECURE_HW_COMMUNICATION_FAILED, BAD = KM_ERROR_INVALID_ARGUMENT };
enum { ADD_RNG = 1, GENERATE, CHARACTERISTICS, IMPORT, EXPORT, BEGIN = 8, UPDATE, FINISH, ABORT, ATTEST = 14, CONFIGURE, UPGRADE };
// Samsung's own tags: the time of a request, the running system's version, the phone's attestation keys and certificates
#define TAG_NOW (KM_DATE | 800)
#define TAG_SYSTEM_VERSION (KM_UINT | 805)
#define TAG_SYSTEM_PATCHLEVEL (KM_UINT | 806)
#define TAG_KEY(n) (KM_BYTES | (5021 + (n)))

static void wipe(void *p, size_t n) { memset(p, 0, n); __asm__ volatile("" : : "r"(p) : "memory"); }   // the compiler must not leave it out

/* ---------------------------------------------------------------- DER ---------------------------------------------------------------- */

struct buffer { uint8_t *start, *p; bool full; };           // filled from its end to its start: lengths are known when they are written

static void put(struct buffer *b, const void *data, size_t n) {
    if (n > (size_t)(b->p - b->start)) { b->full = true; return; }
    b->p -= n;
    if (n) memcpy(b->p, data, n);
}
static void put_byte(struct buffer *b, uint8_t v) { put(b, &v, 1); }
static void put_head(struct buffer *b, uint8_t tag, size_t n) {
    uint8_t bytes = 0;
    if (n >= 0x80) { for (size_t v = n; v; v >>= 8, bytes++) put_byte(b, (uint8_t)v); put_byte(b, 0x80 | bytes); }
    else put_byte(b, (uint8_t)n);
    put_byte(b, tag);
}
static void wrap(struct buffer *b, uint8_t tag, const uint8_t *end) { put_head(b, tag, b->full ? 0 : (size_t)(end - b->p)); }
static void put_integer(struct buffer *b, uint64_t v) {
    const uint8_t *end = b->p; uint8_t top;
    do { top = (uint8_t)v; put_byte(b, top); v >>= 8; } while (v);
    if (top & 0x80) put_byte(b, 0);
    wrap(b, 2, end);
}
static void put_octets(struct buffer *b, const void *data, size_t n) { put(b, data, n); put_head(b, 4, n); }

struct view { const uint8_t *p, *end; };                    // what is left to read

static bool next(struct view *v, uint8_t tag, struct view *out) {  // false and nothing read if the next field is another one
    if (v->end - v->p < 2 || *v->p != tag) return false;
    const uint8_t *p = v->p + 1; size_t n = *p++;
    if (n & 0x80) {
        size_t bytes = n & 0x7f; n = 0;
        if (!bytes || bytes > 4 || (size_t)(v->end - p) < bytes) return false;
        while (bytes--) n = n << 8 | *p++;
    }
    if (n > (size_t)(v->end - p)) return false;
    *out = (struct view){p, p + n}; v->p = p + n;
    return true;
}
static bool get_integer(struct view *v, int64_t *out) {     // two's complement, as DER has it
    struct view i;
    if (!next(v, 2, &i) || i.p == i.end || i.end - i.p > 9 || (i.end - i.p == 9 && *i.p)) return false;
    uint64_t u = *i.p & 0x80 ? ~0ull : 0;
    while (i.p < i.end) u = u << 8 | *i.p++;
    *out = (int64_t)u;
    return true;
}
static bool get_unsigned(struct view *v, uint64_t *out) {
    if (v->end - v->p < 3 || v->p[2] & 0x80) return false;  // all numbers here are shorter than 128 bytes; not negative
    return get_integer(v, (int64_t *)out);
}
static bool get_small(struct view *v, int32_t *out) {       // -1 cannot be told from an error in Samsung's library, and is one
    int64_t i;
    if (!get_integer(v, &i) || i == -1) return false;
    *out = (int32_t)i;
    return true;
}
static bool get_octets(struct view *v, uint8_t **data, size_t *n) {
    struct view o;
    *data = NULL; *n = 0;
    if (!next(v, 4, &o)) return false;
    if (o.p == o.end) return true;
    if (!(*data = malloc((size_t)(o.end - o.p)))) return false;
    memcpy(*data, o.p, *n = (size_t)(o.end - o.p));
    return true;
}

/* ------------------------------------------------------------ Parameters ------------------------------------------------------------ */

static bool is_blob(keymaster_tag_t t) { return keymaster_tag_get_type(t) == KM_BYTES || keymaster_tag_get_type(t) == KM_BIGNUM; }
static const param_t *find(const param_t *p, size_t n, keymaster_tag_t tag) {
    for (; n; p++, n--) if (p->tag == tag) return p;
    return NULL;
}
static void free_params(params_t *s) {
    for (size_t i = 0; i < s->length; i++) if (is_blob(s->params[i].tag)) free((void *)s->params[i].blob.data);
    free(s->params); *s = (params_t){0};
}
static uint64_t number(const param_t *p) {
    switch (keymaster_tag_get_type(p->tag)) {
        case KM_ENUM: case KM_ENUM_REP: case KM_UINT: case KM_UINT_REP: return p->integer;
        case KM_BOOL: return *(const uint8_t *)&p->boolean;
        default: return p->long_integer;
    }
}
static bool put_param(struct buffer *b, const param_t *all, size_t index) {
    const param_t *p = &all[index]; const uint8_t *end = b->p;
    keymaster_tag_type_t type = keymaster_tag_get_type(p->tag);
    if (type == KM_INVALID || (uint32_t)type > (uint32_t)KM_ULONG_REP) return false;
    bool repeats = type == KM_ENUM_REP || type == KM_UINT_REP || type == KM_ULONG_REP;
    for (const param_t *q = all; q < p; q++) if (q->tag == p->tag && (!repeats || number(q) == number(p))) return false;
    if (is_blob(p->tag)) {
        if (p->blob.data_length > PARAM_BLOB_MAX || (!p->blob.data && p->blob.data_length)) return false;
        put_octets(b, p->blob.data, p->blob.data_length); wrap(b, 0xa1, end);
    } else {
        put_integer(b, number(p)); wrap(b, 0xa0, end);
    }
    put_integer(b, (uint32_t)p->tag); wrap(b, 0x30, end);
    return !b->full;
}
static int by_content(const void *a, const void *b) {
    const struct view *x = a, *y = b; size_t n = (size_t)(x->end - x->p), m = (size_t)(y->end - y->p);
    int c = memcmp(x->p, y->p, n < m ? n : m);
    return c ? c : (n > m) - (n < m);
}
// DER wants the members of a set in the order of their bytes. They are encoded into `scratch` first.
static bool put_params(struct buffer *b, const params_t *s, struct buffer scratch) {
    struct view sorted[PARAMS_ALL]; const uint8_t *end = b->p;
    if (s->length > COUNT(sorted)) return false;
    for (size_t i = 0; i < s->length; i++) {
        sorted[i].end = scratch.p;
        if (!put_param(&scratch, s->params, i)) return false;
        sorted[i].p = scratch.p;
    }
    qsort(sorted, s->length, sizeof *sorted, by_content);
    for (size_t i = s->length; i--;) put(b, sorted[i].p, (size_t)(sorted[i].end - sorted[i].p));
    wrap(b, 0x31, end); wrap(b, 0xa8, end);
    return true;
}
static bool get_param(struct view *v, param_t *p) {
    struct view s, f; int64_t tag, i = 0; int32_t small = 0;
    memset(p, 0, sizeof *p);
    if (!next(v, 0x30, &s) || !get_integer(&s, &tag)) return false;
    keymaster_tag_t t = (keymaster_tag_t)(uint32_t)tag;
    bool has_i = next(&s, 0xa0, &f), ok = true;
    switch (keymaster_tag_get_type(t)) {
        case KM_ENUM: case KM_ENUM_REP: case KM_UINT: case KM_UINT_REP:
            ok = !has_i || get_small(&f, &small); p->integer = (uint32_t)small; break;
        case KM_BOOL:
            ok = !has_i || (get_integer(&f, &i) && (i == 0 || i == 1)); p->boolean = i == 1; break;
        case KM_ULONG: case KM_ULONG_REP: case KM_DATE:
            ok = has_i && get_unsigned(&f, &p->long_integer); break;
        case KM_BYTES: case KM_BIGNUM:
            ok = next(&s, 0xa1, &f) && get_octets(&f, (uint8_t **)&p->blob.data, &p->blob.data_length); break;
        default: break;
    }
    p->tag = t;                                             // last: only now the blob, if there is one, can be freed
    return ok;
}
static bool get_params(struct view v, params_t *out) {
    struct view set, count;
    *out = (params_t){0};
    if (!next(&v, 0x31, &set)) return false;
    size_t n = 0;
    for (struct view c = set; c.p < c.end; n++) if (!next(&c, 0x30, &count)) return false;
    if (n > PARAMS_MAX || !(out->params = calloc(n ? n : 1, sizeof *out->params))) return false;
    for (; out->length < n; out->length++) if (!get_param(&set, &out->params[out->length])) { free_params(out); return false; }
    return true;
}
// Tags whose rules the TA enforces; all others are for Android to enforce
static bool in_hardware(keymaster_tag_t t) {
    static const keymaster_tag_t tags[] = {
        KM_TAG_ALGORITHM, KM_TAG_EC_CURVE, KM_TAG_BLOB_USAGE_REQUIREMENTS, KM_TAG_USER_AUTH_TYPE, KM_TAG_ORIGIN, KM_TAG_PURPOSE, KM_TAG_BLOCK_MODE,
        KM_TAG_DIGEST, KM_TAG_PADDING, KM_TAG_KEY_SIZE, KM_TAG_MIN_MAC_LENGTH, KM_TAG_MIN_SECONDS_BETWEEN_OPS, KM_TAG_AUTH_TIMEOUT,
        KM_TAG_OS_VERSION, KM_TAG_OS_PATCHLEVEL, KM_TAG_MAC_LENGTH, KM_UINT | 2104, KM_TAG_RSA_PUBLIC_EXPONENT, KM_TAG_CALLER_NONCE,
        KM_TAG_INCLUDE_UNIQUE_ID, KM_TAG_BOOTLOADER_ONLY, KM_TAG_NO_AUTH_REQUIRED, KM_TAG_EXPORTABLE, KM_TAG_RESET_SINCE_ID_ROTATION,
        KM_BOOL | 2000, KM_BOOL | 2004, KM_TAG_APPLICATION_ID, KM_TAG_APPLICATION_DATA, KM_TAG_ROOT_OF_TRUST, KM_TAG_UNIQUE_ID,
        KM_TAG_ATTESTATION_CHALLENGE, KM_BYTES | 2001, KM_BYTES | 2002, KM_BYTES | 2003, KM_BYTES | 2101, KM_BYTES | 2102, KM_BYTES | 2103,
        KM_BYTES | 2105, KM_BYTES | 2106, KM_BYTES | 2300, KM_TAG_USER_SECURE_ID};
    for (size_t i = 0; i < COUNT(tags); i++) if (tags[i] == t) return true;
    return false;
}

/* ----------------------------------------------------- Connection to the secure world ----------------------------------------------------- */

static struct shared { uint64_t length; uint8_t data[RECORD_MAX]; } request __attribute__((aligned(4096))), reply __attribute__((aligned(4096)));
static uint64_t control[2] __attribute__((aligned(4096)));  // where the TA finds the two buffers
static uint8_t scratch[RECORD_MAX];
static mcSessionHandle_t session; static mcBulkMap_t request_map, reply_map;
static bool is_open;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;    // from here on: hold it for all of the above
static param_t version[2] = {{.tag = KM_TAG_OS_VERSION}, {.tag = KM_TAG_OS_PATCHLEVEL}};
static bool configured;                                     // then a TA that has been started again gets the version from here

static uint8_t *read_file(const char *path, size_t *n) {
    FILE *f = fopen(path, "rbe"); uint8_t *d = NULL; long size;
    if (!f) return NULL;
    if (!fseek(f, 0, SEEK_END) && (size = ftell(f)) > 0 && size < 1 << 24 && !fseek(f, 0, SEEK_SET) && (d = malloc((size_t)size))) {
        *n = (size_t)size;
        if (fread(d, 1, *n, f) != *n) { free(d); d = NULL; }
    }
    fclose(f);
    return d;
}
static void nap(void) { nanosleep(&(struct timespec){0, 50000000}, NULL); }

static void close_ta(void) {
    if (session.sessionId) {
        if (request_map.sVirtualAddr) mcUnmap(&session, &request, &request_map);
        if (reply_map.sVirtualAddr) mcUnmap(&session, &reply, &reply_map);
        mcCloseSession(&session);
    }
    mcCloseDevice(MC_DEVICE_ID_DEFAULT);
    memset(&session, 0, sizeof session); memset(&request_map, 0, sizeof request_map); memset(&reply_map, 0, sizeof reply_map);
    is_open = false;
}
static bool open_ta(void) {
    char ready[PROP_VALUE_MAX] = ""; mcResult_t r = MC_DRV_OK; size_t n = 0;
    for (int i = 0; i < 150; i++) {
        if (__system_property_get("vendor.sys.mobicoredaemon.enable", ready) == 4 && !strcmp(ready, "true")) break;
        nap();
    }
    if (strcmp(ready, "true")) { ALOGE("the secure world's daemon is not running"); return false; }
    for (int i = 0; i < 11 && (r = mcOpenDevice(MC_DEVICE_ID_DEFAULT)) != MC_DRV_OK; i++) { mcCloseDevice(MC_DEVICE_ID_DEFAULT); nap(); }
    if (r != MC_DRV_OK) { ALOGE("mcOpenDevice: %#x", r); return false; }
    uint8_t *ta = read_file(TA_PATH, &n);
    if (!ta) { ALOGE("%s: %s", TA_PATH, strerror(errno)); close_ta(); return false; }
    session.deviceId = MC_DEVICE_ID_DEFAULT;
    r = mcOpenTrustlet(&session, TA_SPID, ta, (uint32_t)n, (uint8_t *)control, sizeof control);
    free(ta);
    if (r != MC_DRV_OK) { ALOGE("mcOpenTrustlet: %#x", r); memset(&session, 0, sizeof session); close_ta(); return false; }
    if ((r = mcMap(&session, &request, sizeof request, &request_map)) != MC_DRV_OK || (r = mcMap(&session, &reply, sizeof reply, &reply_map)) != MC_DRV_OK) {
        ALOGE("mcMap: %#x", r); close_ta(); return false;
    }
    control[0] = request_map.sVirtualAddr; control[1] = reply_map.sVirtualAddr;
    return is_open = true;
}
static bool run_ta(void) {
    mcResult_t r = mcNotify(&session); int32_t why = 0;
    if (r == MC_DRV_OK) r = mcWaitNotification(&session, TIMEOUT_MS);
    if (r == MC_DRV_INFO_NOTIFICATION && mcGetSessionErrorCode(&session, &why) == MC_DRV_OK && why >= 0) return true;
    if (r != MC_DRV_OK) ALOGE("no answer: %#x, session error %d", r, why);
    return r == MC_DRV_OK;
}

/* ---------------------------------------------------------- One request ---------------------------------------------------------- */

struct in { const uint32_t *number; const uint64_t *handle; const blob_t *data, *data2; const key_t_ *key; const params_t *params; };
struct out { uint32_t *number; uint64_t *handle; blob_t *data, *data2; params_t *params; keymaster_key_characteristics_t *characteristics; };

static bool encode(uint32_t command, const struct in *in) {
    struct buffer b = {request.data, request.data + sizeof request.data, false}, s = {scratch, scratch + sizeof scratch, false};
    uint8_t *end = b.p, *field;
    if (in->params && !put_params(&b, in->params, s)) return false;
    const struct { uint8_t tag; const uint8_t *data; size_t n; bool given; } octets[] = {
        {0xa4, in->key ? in->key->key_material : NULL, in->key ? in->key->key_material_size : 0, in->key},
        {0xa3, in->data2 ? in->data2->data : NULL, in->data2 ? in->data2->data_length : 0, in->data2},
        {0xa2, in->data ? in->data->data : NULL, in->data ? in->data->data_length : 0, in->data}};
    for (size_t i = 0; i < COUNT(octets); i++) if (octets[i].given) {
        if (octets[i].n > DATA_MAX || (octets[i].n && !octets[i].data)) return false;
        field = b.p; put_octets(&b, octets[i].data, octets[i].n); wrap(&b, octets[i].tag, field);
    }
    if (in->handle) { field = b.p; put_integer(&b, *in->handle); wrap(&b, 0xa1, field); }
    if (in->number) { field = b.p; put_integer(&b, *in->number); wrap(&b, 0xa0, field); }
    put_integer(&b, (uint32_t)getpid()); put_integer(&b, command); put_integer(&b, 20); put_integer(&b, 2); wrap(&b, 0x30, end);
    if (b.full) return false;
    request.length = (uint64_t)(end - b.p);
    memmove(request.data, b.p, request.length); wipe(request.data + request.length, sizeof request.data - request.length);
    return true;
}

static bool split(params_t *all, keymaster_key_characteristics_t *c) {
    *c = (keymaster_key_characteristics_t){0};
    if (!(c->hw_enforced.params = calloc(all->length + 1, sizeof(param_t))) || !(c->sw_enforced.params = calloc(all->length + 1, sizeof(param_t)))) {
        free(c->hw_enforced.params); c->hw_enforced.params = NULL; free_params(all); return false;
    }
    for (size_t i = 0; i < all->length; i++) {
        params_t *to = in_hardware(all->params[i].tag) ? &c->hw_enforced : &c->sw_enforced;
        to->params[to->length++] = all->params[i];
    }
    free(all->params); *all = (params_t){0};
    return true;
}

static error_t decode(uint32_t command, struct out *out) {
    if (!reply.length || reply.length > RECORD_MAX) return FAILED;
    // A private copy: what has been checked cannot change any more
    memcpy(scratch, reply.data, reply.length);
    struct view all = {scratch, scratch + reply.length}, v, f; int32_t version_, command_, pid, error;
    if (!next(&all, 0x30, &v) || !get_small(&v, &version_) || !get_small(&v, &command_) || !get_small(&v, &pid) || !get_small(&v, &error)) {
        ALOGE("command %u: no valid answer", command); return FAILED;
    }
    if (pid != getpid()) { ALOGE("command %u: this is the answer to another process", command); return (error_t)-47; }
    if (error < 0) return (error_t)error;

    blob_t data = {0}, data2 = {0}; params_t params = {0}; int32_t n; uint64_t h; bool ok = true;
    if (next(&v, 0xa0, &f) && out->number) { if ((ok = get_small(&f, &n))) *out->number = (uint32_t)n; }
    if (ok && next(&v, 0xa1, &f) && out->handle) { if ((ok = get_unsigned(&f, &h))) *out->handle = h; }
    if (ok && next(&v, 0xa2, &f) && out->data) ok = get_octets(&f, (uint8_t **)&data.data, &data.data_length);
    if (ok && next(&v, 0xa3, &f) && out->data2) ok = get_octets(&f, (uint8_t **)&data2.data, &data2.data_length);
    if (ok && next(&v, 0xa4, &f) && (out->params || out->characteristics)) ok = get_params(f, &params);
    if (ok) next(&v, 0xa5, &f);
    if (ok && v.p != v.end) { ok = false; free_params(&params); }
    if (ok && out->characteristics) ok = split(&params, out->characteristics);
    if (!ok) { ALOGE("command %u: the answer is damaged", command); free((void *)data.data); free((void *)data2.data); return FAILED; }
    if (out->data) *out->data = data;
    if (out->data2) *out->data2 = data2;
    if (out->params) *out->params = params;
    return KM_ERROR_OK;
}

static error_t configure_ta(const params_t *);
static error_t ask(uint32_t command, struct in in, struct out out) {
    param_t with[PARAMS_ALL]; params_t params; error_t e; bool again = false;
    if (in.params) {
        params = *in.params;
        if (params.length > (command == CONFIGURE ? PARAMS_ALL : PARAMS_MAX) || (params.length && !params.params)) return BAD;
        if (params.length) memcpy(with, params.params, params.length * sizeof *with);
        params.params = with; in.params = &params;
        if (command == GENERATE || command == IMPORT || command == BEGIN) {     // the TA has no clock that shows the date
            struct timespec now; keymaster_tag_t tag = command == BEGIN ? TAG_NOW : KM_TAG_CREATION_DATETIME;
            if (find(with, params.length, tag) || clock_gettime(CLOCK_REALTIME, &now)) return BAD;
            with[params.length++] = (param_t){.tag = tag, .date_time = (uint64_t)now.tv_sec * 1000 + (uint64_t)now.tv_nsec / 1000000};
        }
    }
    pthread_mutex_lock(&lock);
    if (!is_open) e = NO_TA;
    else if (!encode(command, &in)) e = BAD;
    else {
        reply.length = 0;
        if (run_ta()) e = decode(command, &out);
        else { e = NO_TA; close_ta(); again = open_ta(); }  // the TA has died: the request is lost, the next one can work
    }
    wipe(scratch, sizeof scratch);
    pthread_mutex_unlock(&lock);
    wipe(with, sizeof with);
    if (again && command != CONFIGURE && configured) {
        error_t c = configure_ta(&(params_t){version, COUNT(version)});
        if (c) ALOGE("configuring the restarted TA: %d", c);
    }
    return e;
}

/* ------------------------------------------------------------ Keymaster 2 ------------------------------------------------------------ */

// "9" is 90000 and "8.1.2" is 80102, as in Android's boot image header; a security patch level of 2018-09-01 is 201809
static uint32_t system_version(void) {
    char s[PROP_VALUE_MAX] = ""; unsigned v[3] = {0};
    __system_property_get("ro.build.version.release", s);
    if (s[0] < '0' || s[0] > '9') return 0;
    sscanf(s, "%2u.%2u.%2u", &v[0], &v[1], &v[2]);
    return v[0] * 10000 + v[1] * 100 + v[2];
}
static uint32_t system_patchlevel(void) {
    char s[PROP_VALUE_MAX] = ""; unsigned y, m, d; int n = 0;
    __system_property_get("ro.build.version.security_patch", s);
    if (strlen(s) != 10 || sscanf(s, "%4u-%2u-%2u%n", &y, &m, &d, &n) != 3 || n != 10 || m < 1 || m > 12) return 0;
    return y * 100 + m;
}
static error_t configure_ta(const params_t *given) {
    param_t p[PARAMS_ALL]; size_t n = given->length; blob_t none = {0};
    if (n > PARAMS_MAX || (n && !given->params) || find(given->params, n, TAG_SYSTEM_VERSION) || find(given->params, n, TAG_SYSTEM_PATCHLEVEL)) return BAD;
    if (n) memcpy(p, given->params, n * sizeof *p);
    const uint32_t v = system_version(), l = system_patchlevel();
    const param_t more[] = {{.tag = TAG_SYSTEM_VERSION, .integer = v}, {.tag = TAG_SYSTEM_PATCHLEVEL, .integer = l}, {.tag = KM_TAG_OS_VERSION, .integer = v}, {.tag = KM_TAG_OS_PATCHLEVEL, .integer = l}};
    for (size_t i = 0; i < COUNT(more); i++) if (!find(p, n, more[i].tag)) p[n++] = more[i];
    return ask(CONFIGURE, (struct in){.data = &none, .params = &(params_t){p, n}}, (struct out){0});
}
static error_t configure(const device_t *d, const params_t *params) {
    if (!d || !params) return KM_ERROR_UNEXPECTED_NULL_POINTER;
    if (params->length && !params->params) return BAD;
    const param_t *v = find(params->params, params->length, KM_TAG_OS_VERSION), *l = find(params->params, params->length, KM_TAG_OS_PATCHLEVEL);
    if (v) version[0] = *v;
    if (l) version[1] = *l;
    configured = true;
    return configure_ta(params);
}
static error_t add_rng_entropy(const device_t *d, const uint8_t *data, size_t n) {
    if (!d) return KM_ERROR_UNEXPECTED_NULL_POINTER;
    if (!n) return KM_ERROR_INVALID_INPUT_LENGTH;
    if (!data) return KM_ERROR_UNEXPECTED_NULL_POINTER;
    return ask(ADD_RNG, (struct in){.data = &(blob_t){data, n}}, (struct out){0});
}
// A key goes out as a blob_t, which is laid out like keymaster_key_blob_t but names its members differently
static error_t give_key(error_t e, const blob_t *made, key_t_ *key) { if (!e) *key = (key_t_){made->data, made->data_length}; return e; }

static error_t generate_key(const device_t *d, const params_t *params, key_t_ *key, keymaster_key_characteristics_t *c) {
    if (!d || !params) return KM_ERROR_UNEXPECTED_NULL_POINTER;
    if (!key) return KM_ERROR_OUTPUT_PARAMETER_NULL;
    blob_t made = {0}; *key = (key_t_){0};
    return give_key(ask(GENERATE, (struct in){.params = params}, (struct out){.data2 = &made, .characteristics = c}), &made, key);
}
static error_t get_key_characteristics(const device_t *d, const key_t_ *key, const blob_t *id, const blob_t *data, keymaster_key_characteristics_t *c) {
    if (!d || !key) return KM_ERROR_UNEXPECTED_NULL_POINTER;
    if (!c) return KM_ERROR_OUTPUT_PARAMETER_NULL;
    return ask(CHARACTERISTICS, (struct in){.key = key, .data = id, .data2 = data}, (struct out){.characteristics = c});
}
static error_t import_key(const device_t *d, const params_t *params, keymaster_key_format_t format, const blob_t *data, key_t_ *key, keymaster_key_characteristics_t *c) {
    if (!d || !params || !data || !data->data || !data->data_length) return KM_ERROR_UNEXPECTED_NULL_POINTER;
    if (!key) return KM_ERROR_OUTPUT_PARAMETER_NULL;
    blob_t made = {0}; uint32_t f = format; *key = (key_t_){0};
    return give_key(ask(IMPORT, (struct in){.number = &f, .data = data, .params = params}, (struct out){.data2 = &made, .characteristics = c}), &made, key);
}
static error_t export_key(const device_t *d, keymaster_key_format_t format, const key_t_ *key, const blob_t *id, const blob_t *data, blob_t *out) {
    if (!d || !key) return KM_ERROR_UNEXPECTED_NULL_POINTER;
    if (!out) return KM_ERROR_OUTPUT_PARAMETER_NULL;
    uint32_t f = format; *out = (blob_t){0};
    return ask(EXPORT, (struct in){.number = &f, .key = key, .data = id, .data2 = data}, (struct out){.data = out});
}
static error_t upgrade_key(const device_t *d, const key_t_ *key, const params_t *params, key_t_ *out) {
    if (!d || !key || !params) return KM_ERROR_UNEXPECTED_NULL_POINTER;
    if (!out) return KM_ERROR_OUTPUT_PARAMETER_NULL;
    blob_t made = {0}; uint32_t one = 1; *out = (key_t_){0};
    return give_key(ask(UPGRADE, (struct in){.number = &one, .key = key, .params = params}, (struct out){.data2 = &made}), &made, out);
}
static error_t delete_key(const device_t *d, const key_t_ *key) { (void)key; return d ? KM_ERROR_UNIMPLEMENTED : KM_ERROR_UNEXPECTED_NULL_POINTER; }
static error_t delete_all_keys(const device_t *d) { return d ? KM_ERROR_UNIMPLEMENTED : KM_ERROR_UNEXPECTED_NULL_POINTER; }

static error_t begin(const device_t *d, keymaster_purpose_t purpose, const key_t_ *key, const params_t *params, params_t *out_params, keymaster_operation_handle_t *handle) {
    if (!d || !handle) return KM_ERROR_UNEXPECTED_NULL_POINTER;
    if (!key || !key->key_material || !key->key_material_size) return KM_ERROR_INVALID_KEY_BLOB;
    uint32_t p = purpose;
    if (out_params) *out_params = (params_t){0};
    return ask(BEGIN, (struct in){.number = &p, .key = key, .params = params}, (struct out){.handle = handle, .params = out_params});
}
static error_t update(const device_t *d, keymaster_operation_handle_t handle, const params_t *params, const blob_t *input, size_t *consumed, params_t *out_params, blob_t *output) {
    if (!d || !consumed) return KM_ERROR_UNEXPECTED_NULL_POINTER;
    blob_t data = input ? *input : (blob_t){0}; uint32_t used = 0;
    if (data.data_length > DATA_MAX) data.data_length = DATA_MAX;               // the caller sends the rest again
    if (out_params) *out_params = (params_t){0};
    if (output) *output = (blob_t){0};
    error_t e = ask(UPDATE, (struct in){.handle = &handle, .data = &data, .params = params}, (struct out){.number = &used, .data = output, .params = out_params});
    *consumed = e ? 0 : used;
    return e;
}
static error_t finish(const device_t *d, keymaster_operation_handle_t handle, const params_t *params, const blob_t *input, const blob_t *signature, params_t *out_params, blob_t *output) {
    if (!d) return KM_ERROR_UNEXPECTED_NULL_POINTER;
    blob_t data = input ? *input : (blob_t){0};
    if (data.data_length > DATA_MAX) return KM_ERROR_INVALID_INPUT_LENGTH;      // cutting it would give a wrong result
    if (out_params) *out_params = (params_t){0};
    if (output) *output = (blob_t){0};
    return ask(FINISH, (struct in){.handle = &handle, .data = &data, .data2 = signature, .params = params}, (struct out){.data = output, .params = out_params});
}
static error_t abort_(const device_t *d, keymaster_operation_handle_t handle) {
    return d ? ask(ABORT, (struct in){.handle = &handle}, (struct out){0}) : KM_ERROR_UNEXPECTED_NULL_POINTER;
}

/* ------------------------------------------------------------ Attestation ------------------------------------------------------------ */

// The phone's attestation keys lie in EFS, encrypted for the TA, each with a file of certificates: a 32-bit zero, another
// 32-bit value, their number, and for each 12 bytes, its size and its data
struct identity { uint8_t *key, *file; size_t key_size, file_size; uint32_t count; blob_t certificates[10]; };

static bool load_identity(const char *name, struct identity *id) {
    char path[64]; uint32_t head[3], size;
    snprintf(path, sizeof path, "/mnt/vendor/efs/DAK/%s.private", name);
    if (!(id->key = read_file(path, &id->key_size))) return false;
    snprintf(path, sizeof path, "/mnt/vendor/efs/DAK/%s.certs", name);
    if (!(id->file = read_file(path, &id->file_size)) || id->file_size < sizeof head) return false;
    memcpy(head, id->file, sizeof head);
    if (head[0] || !head[2] || head[2] > COUNT(id->certificates)) return false;
    size_t at = sizeof head;
    for (uint32_t i = 0; i < head[2]; i++) {
        if (id->file_size - at < 16) return false;
        memcpy(&size, id->file + at + 12, sizeof size); at += 16;
        if (!size || size > CERT_MAX || size > id->file_size - at) return false;
        id->certificates[i] = (blob_t){id->file + at, size}; at += size;
    }
    if (at != id->file_size) return false;
    id->count = head[2];
    return true;
}
static bool add_certificate(keymaster_cert_chain_t *chain, const blob_t *c) {
    uint8_t *copy = malloc(c->data_length ? c->data_length : 1);
    if (!copy) return false;
    if (c->data_length) memcpy(copy, c->data, c->data_length);
    chain->entries[chain->entry_count++] = (blob_t){copy, c->data_length};
    return true;
}
static error_t attest_key(const device_t *d, const key_t_ *key, const params_t *params, keymaster_cert_chain_t *chain) {
    static const struct { const char *name; uint8_t key, issuer; } files[] = {{"GAK_RSA", 0, 2}, {"GAK_EC", 1, 3}, {"SAK_EC", 5, 7}};
    struct identity id[COUNT(files)] = {0}; param_t p[PARAMS_ALL]; blob_t made = {0}; uint32_t rsa = 0; uint64_t gak = 0; error_t e = BAD;
    if (!d || !key || !params) return KM_ERROR_UNEXPECTED_NULL_POINTER;
    if (!key->key_material || !key->key_material_size) return KM_ERROR_INVALID_KEY_BLOB;
    if (!chain) return KM_ERROR_OUTPUT_PARAMETER_NULL;
    *chain = (keymaster_cert_chain_t){0};
    size_t n = params->length;
    if (n > PARAMS_MAX) return KM_ERROR_OUTPUT_PARAMETER_NULL;
    if (!n || params->params) {
        if (n) memcpy(p, params->params, n * sizeof *p);
        for (size_t i = 0; i < COUNT(files); i++) {
            if (!load_identity(files[i].name, &id[i])) { ALOGE("no attestation key %s", files[i].name); id[i].count = 0; continue; }
            p[n++] = (param_t){.tag = TAG_KEY(files[i].key), .blob = {id[i].key, id[i].key_size}};
            p[n++] = (param_t){.tag = TAG_KEY(files[i].issuer), .blob = id[i].certificates[0]};
        }
        e = ask(ATTEST, (struct in){.key = key, .params = &(params_t){p, n}}, (struct out){.number = &rsa, .handle = &gak, .data = &made});
    }
    if (!e) {
        const struct identity *signer = &id[!gak ? 2 : rsa == 1 ? 0 : 1];
        chain->entries = calloc(signer->count + 1, sizeof *chain->entries);
        bool ok = chain->entries && add_certificate(chain, &made);
        for (uint32_t i = 0; ok && i < signer->count; i++) ok = add_certificate(chain, &signer->certificates[i]);
        if (!ok) {
            for (size_t i = 0; i < chain->entry_count; i++) free((void *)chain->entries[i].data);
            free(chain->entries); *chain = (keymaster_cert_chain_t){0}; e = KM_ERROR_MEMORY_ALLOCATION_FAILED;
        }
        free((void *)made.data);
    }
    for (size_t i = 0; i < COUNT(id); i++) { free(id[i].key); free(id[i].file); }
    return e;
}

/* --------------------------------------------------------------- Module --------------------------------------------------------------- */

static int close_device(hw_device_t *d) {
    if (!d) return KM_ERROR_UNEXPECTED_NULL_POINTER;
    pthread_mutex_lock(&lock);
    close_ta(); configured = false;
    pthread_mutex_unlock(&lock);
    free(d);
    return 0;
}
static int open_device(const hw_module_t *module, const char *name, hw_device_t **out) {
    if (!name || !out || strcmp(name, KEYSTORE_KEYMASTER)) return -EINVAL;
    pthread_mutex_lock(&lock);
    bool ok = !is_open && open_ta();                        // one user at a time: there is one session and one pair of buffers
    pthread_mutex_unlock(&lock);
    device_t *d = ok ? calloc(1, sizeof *d) : NULL;
    if (!d) return -1;
    d->common = (hw_device_t){.tag = HARDWARE_DEVICE_TAG, .version = 2, .module = (hw_module_t *)module, .close = close_device};
    d->configure = configure; d->add_rng_entropy = add_rng_entropy; d->generate_key = generate_key; d->get_key_characteristics = get_key_characteristics;
    d->import_key = import_key; d->export_key = export_key; d->attest_key = attest_key; d->upgrade_key = upgrade_key;
    d->delete_key = delete_key; d->delete_all_keys = delete_all_keys; d->begin = begin; d->update = update; d->finish = finish; d->abort = abort_;
    *out = &d->common;
    return 0;
}
static hw_module_methods_t methods = {.open = open_device};
__attribute__((visibility("default"))) struct keystore_module HAL_MODULE_INFO_SYM = {.common = {
    .tag = HARDWARE_MODULE_TAG, .module_api_version = KEYMASTER_MODULE_API_VERSION_2_0, .hal_api_version = HARDWARE_HAL_API_VERSION,
    .id = KEYSTORE_HARDWARE_MODULE_ID, .name = "Free keymaster for the Galaxy S9", .author = "jflte-floss", .methods = &methods}};
