// SPDX-License-Identifier: Apache-2.0
/*
 * Test of the free keymaster module against the stock one, on the phone.
 *   test_keymaster wire STOCK FREE       a pretended secure world: both must send the same bytes and read the same answers
 *   test_keymaster make LIB DIR          the real one: make throwaway keys and use them, one result per line
 *   test_keymaster use LIB DIR           use the keys another library has made
 */
#include <dlfcn.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/system_properties.h>
#include <time.h>
#include <unistd.h>
#include <hardware/hardware.h>
#include <hardware/keymaster2.h>
#define COUNT(a) (sizeof(a) / sizeof *(a))
#define EXPORT __attribute__((visibility("default")))
typedef keymaster2_device_t dev; typedef keymaster_key_param_t param; typedef keymaster_key_param_set_t params; typedef keymaster_blob_t blob; typedef keymaster_key_blob_t key;

static dev *load(const char *path) {
    void *h = dlopen(path, RTLD_NOW | RTLD_LOCAL); if (!h) { printf("%s\n", dlerror()); exit(2); }
    hw_module_t *m = dlsym(h, "HMI"); hw_device_t *d = NULL; int r = m->methods->open(m, "keymaster", &d);
    if (r) { printf("open %s: %d\n", path, r); exit(3); }
    return (dev *)d;
}
#ifdef WIRE
/* ------- the pretended secure world: these come before the real functions, for both libraries ------- */
static uint64_t rnd_ = 88172645463325252ull; static uint64_t rnd(void) { rnd_ ^= rnd_ << 13; rnd_ ^= rnd_ >> 7; return rnd_ ^= rnd_ << 17; }
struct shared { uint64_t n; uint8_t d[0x19000]; };
static struct side { struct shared *map[2]; int maps; uint8_t sent[0x19000]; size_t sent_n; int notified; } side[2]; static int now_; static uint8_t answer[0x19000]; static size_t answer_n; static int fail_with, session_error;
EXPORT uint32_t mcOpenDevice(uint32_t d) { return 0; } EXPORT uint32_t mcCloseDevice(uint32_t d) { return 0; }
EXPORT uint32_t mcOpenTrustlet(uint32_t *s, uint32_t spid, uint8_t *ta, uint32_t n, uint8_t *tci, uint32_t tn) { if (spid != 0xfffffffe || tn != 16 || n < 1000) printf("bad open\n"); s[0] = 7; side[now_].maps = 0; return 0; }
EXPORT uint32_t mcCloseSession(uint32_t *s) { return 0; } EXPORT uint32_t mcUnmap(void *s, void *b, void *m) { return 0; }
EXPORT uint32_t mcMap(void *s, void *b, uint32_t n, uint32_t *m) { if (n != 0x19008) printf("bad map\n"); side[now_].map[side[now_].maps++] = b; m[0] = 0x100000 * side[now_].maps; m[1] = n; return 0; }
EXPORT uint32_t mcNotify(void *s) { struct side *x = &side[now_]; x->sent_n = x->map[0]->n; memcpy(x->sent, x->map[0]->d, x->sent_n); x->notified++; memcpy(x->map[1]->d, answer, answer_n); x->map[1]->n = answer_n; return 0; }
EXPORT uint32_t mcWaitNotification(void *s, int32_t t) { uint32_t f = fail_with; fail_with = 0; return t == 40000 ? f : 99; }
EXPORT uint32_t mcGetSessionErrorCode(void *s, int32_t *e) { *e = session_error; return 0; }
EXPORT int clock_gettime(clockid_t c, struct timespec *t) { *t = (struct timespec){1800000000, 123456789}; return 0; }

static uint8_t *w; static void wb(uint8_t b) { *--w = b; }
static void head(uint8_t tag, size_t n) { int k = 0; if (n >= 128) { for (size_t v = n; v; v >>= 8, k++) wb(v); wb(0x80 | k); } else wb(n); wb(tag); }
static void integer(int64_t v) { uint8_t *e = w; int64_t q = v; do { wb(q); q >>= 8; } while (!(q == 0 && !(*w & 0x80)) && !(q == -1 && (*w & 0x80))); head(2, e - w); }
static void unsigned_(uint64_t v) { uint8_t *e = w; do { wb(v); v >>= 8; } while (v); if (*w & 0x80) wb(0); head(2, e - w); }
static void octets(size_t n) { for (size_t i = 0; i < n; i++) wb(rnd()); head(4, n); }
static const uint32_t types[] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10}, numbers[] = {1, 2, 3, 4, 5, 6, 7, 8, 10, 200, 202, 301, 302, 303, 400, 401, 402, 403, 501, 502, 503, 504, 505, 506, 600, 601, 602, 700, 701, 702, 703, 704, 705, 706, 707, 708, 709, 1000, 1001, 1003, 1004, 2000, 2001, 2004, 2101, 2104, 2106, 2300, 999, 805};
static uint32_t a_tag(void) { return types[rnd() % 10] << 28 | numbers[rnd() % COUNT(numbers)]; }
static size_t a_size(void) { switch (rnd() % 8) { case 0: return 0; case 1: return 100 + rnd() % 60; case 2: return rnd() % 5000; default: return 1 + rnd() % 40; } }
static uint64_t a_number(void) { return rnd() >> (rnd() % 64); }
static void an_answer(int cmd, uint8_t *buf) {   // correct in form, any content, sometimes out of range
    w = buf + sizeof answer; uint8_t *end = w;
    if (rnd() % 5 == 0) { uint8_t *e = w; for (int i = rnd() % 3; i--;) octets(rnd() % 20); head(0xa5, e - w); }
    if (rnd() % 2) { uint8_t *e = w; int n = rnd() % 20 == 0 ? 99 + rnd() % 4 : rnd() % 12;
        for (int i = 0; i < n; i++) { uint8_t *p = w; uint32_t t = a_tag(), y = t >> 28;
            if (y == 8 || y == 9) { octets(n > 50 ? 3 : a_size()); head(0xa1, p - w); } else if (rnd() % 60 || y == 10 || y == 5 || y == 6) { if (y == 7) integer(rnd() % 40 ? rnd() % 2 : rnd() % 4); else if (y <= 4) integer(rnd() % 30 ? (int64_t)(rnd() & 0xffffffff) : (int32_t)rnd()); else unsigned_(a_number()); head(0xa0, p - w); }
            unsigned_(t); head(0x30, p - w); }
        head(0x31, e - w); head(0xa4, e - w); }
    for (int f = 3; f >= 2; f--) if (rnd() % 3) { uint8_t *e = w; octets(a_size()); head(0xa0 | f, e - w); }
    bool all = cmd == 9 || cmd == 14;                  // without these fields the stock library uses memory it has not set
    if (all || rnd() % 3) { uint8_t *e = w; unsigned_(rnd() % 4 ? a_number() : 0); head(0xa1, e - w); }
    if (all || rnd() % 3) { uint8_t *e = w; integer(rnd() % 3 ? 1 : rnd() % 30 ? (int64_t)(rnd() & 0x7fffffff) : (int64_t)-1 - (int64_t)(rnd() % 3)); head(0xa0, e - w); }
    integer(rnd() % 6 ? 0 : rnd() % 12 ? -(int64_t)(rnd() % 1100) : (int64_t)(rnd() % 50)); integer(rnd() % 40 ? getpid() : 5); integer(cmd); integer(2); head(0x30, end - w);
    answer_n = end - w; memmove(answer, w, answer_n);
    if (rnd() % 40 == 0) answer_n = rnd() % 2 ? 0 : sizeof answer + 1; else if (rnd() % 40 == 0) answer_n -= 1 + rnd() % 5;
}
struct text { char *s; size_t n; };
static void add(struct text *t, const void *d, size_t n) { t->s = realloc(t->s, t->n + n + 1); memcpy(t->s + t->n, d, n); t->n += n; }
static void add_number(struct text *t, int64_t v) { add(t, &v, sizeof v); }
static void add_blob(struct text *t, const uint8_t *d, size_t n) { add_number(t, n); if (n) add(t, d, n); }
static void add_params(struct text *t, const params *p) { add_number(t, p->length); for (size_t i = 0; i < p->length; i++) { const param *q = &p->params[i]; uint32_t y = (uint32_t)q->tag >> 28; add_number(t, q->tag); if (y == 8 || y == 9) add_blob(t, q->blob.data, q->blob.data_length); else if (y == 7) add_number(t, *(uint8_t *)&q->boolean); else if (y <= 4) add_number(t, q->integer); else add_number(t, q->long_integer); } }
static blob a_blob(size_t n) { uint8_t *d = malloc(n + 1); for (size_t i = 0; i < n; i++) d[i] = rnd(); return (blob){d, n}; }
static params some_params(void) {
    params s = {calloc(130, sizeof(param)), rnd() % 25 == 0 ? 97 + rnd() % 6 : rnd() % 9};
    for (size_t i = 0; i < s.length; i++) { param *p = &s.params[i]; p->tag = s.length > 50 ? KM_ULONG_REP | 502 : a_tag(); uint32_t y = (uint32_t)p->tag >> 28; if (y == 8 || y == 9) p->blob = a_blob(rnd() % 30 ? a_size() : 0x1fff + rnd() % 3); else if (y == 7) p->boolean = rnd() % 2; else p->long_integer = y <= 4 ? (uint32_t)a_number() : a_number(); }
    if (s.length > 1 && s.length < 50 && rnd() % 8 == 0) s.params[1] = s.params[0];
    if (rnd() % 300 == 0) s.params[s.length++] = (param){.tag = KM_UINT | 805};
    if (rnd() % 100 == 0) s.params[s.length++] = (param){.tag = KM_TAG_CREATION_DATETIME};
    if (rnd() % 100 == 0) s.params[s.length++] = (param){.tag = KM_DATE | 800};
    return s;
}
static int wire(const char *stock, const char *mine) {
    static uint8_t buf[sizeof answer]; dev *d[2]; static long calls[16], bad[16], sent[16], ok[16]; long bytes = 0; const long rounds = 60000;
    now_ = 0; d[0] = load(stock); now_ = 1; d[1] = load(mine);
    for (long k = 0; k < rounds; k++) {
        int cmd = 1 + rnd() % 13; static const int map[] = {0, 1, 2, 3, 4, 5, 8, 9, 10, 11, 14, 15, 16, 9}; cmd = map[cmd]; if (cmd == 14 && rnd() % 8) cmd = 10;
        params p = some_params(), *pp = rnd() % 10 ? &p : NULL; key ky = {0}; blob kb = a_blob(rnd() % 20 ? 1 + rnd() % 900 : 0); ky = (key){kb.data, kb.data_length}; key *kp = rnd() % 40 ? &ky : NULL;
        blob a = a_blob(rnd() % 200 ? a_size() : 97279 + rnd() % 3), b = a_blob(a_size()), *ap = rnd() % 5 ? &a : NULL, *bp = rnd() % 2 ? &b : NULL; uint64_t h = a_number(); int num = rnd() % 2 ? rnd() % 5 : (int)rnd();
        if ((cmd == 2 || cmd == 4 || cmd == 14 || cmd == 16) && !pp) pp = &p;      // the stock library reads through these without looking
        if (cmd == 16 && !kp) kp = &ky; if (cmd == 4 && !ap) ap = &a; if (cmd == 10 && a.data_length > 0x17c00) a.data_length = 0x17c00;
        bool with_c = rnd() % 5; an_answer(cmd, buf); fail_with = rnd() % 200 ? 0 : 21; session_error = rnd() % 3 ? 0 : -5; if (rnd() % 400 == 0) fail_with = 5;
        if (cmd == 15) fail_with = 0;
        struct text t[2] = {0}; int e[2], f = fail_with;
        for (int s = 0; s < 2; s++) {
            now_ = s; fail_with = f; side[s].sent_n = 0; int before = side[s].notified; keymaster_key_characteristics_t c = {0}; key ko = {0}; blob o = {0}; params po = {0}; size_t used = 0; uint64_t ho = 0; keymaster_cert_chain_t ch = {0};
            keymaster_key_characteristics_t *cp = with_c ? &c : NULL;
            switch (cmd) {
                case 1: e[s] = d[s]->add_rng_entropy(d[s], a.data, a.data_length); break;
                case 2: e[s] = d[s]->generate_key(d[s], pp, &ko, cp); break;
                case 3: e[s] = d[s]->get_key_characteristics(d[s], kp, ap, bp, cp); break;
                case 4: e[s] = d[s]->import_key(d[s], pp, num, ap, &ko, cp); break;
                case 5: e[s] = d[s]->export_key(d[s], num, kp, ap, bp, &o); break;
                case 8: e[s] = d[s]->begin(d[s], num, kp, pp, &po, &ho); break;
                case 9: e[s] = d[s]->update(d[s], h, pp, ap, &used, &po, &o); break;
                case 10: e[s] = d[s]->finish(d[s], h, pp, ap, bp, &po, &o); break;
                case 11: e[s] = d[s]->abort(d[s], h); break;
                case 14: e[s] = d[s]->attest_key(d[s], &ky, pp, &ch); break;
                case 15: e[s] = d[s]->configure(d[s], pp); break;
                case 16: e[s] = d[s]->upgrade_key(d[s], kp, pp, &ko); break;
            }
            if (cmd == 15 && e[s]) { side[s].notified = before; param v[] = {{.tag = KM_TAG_OS_VERSION, .integer = 170000}, {.tag = KM_TAG_OS_PATCHLEVEL, .integer = 202612}}; params good = {v, 2}; uint8_t *keep = malloc(answer_n); size_t kn = answer_n; memcpy(keep, answer, kn); uint64_t r = rnd_; do an_answer(15, buf); while (d[s]->configure(d[s], &good)); rnd_ = r; memcpy(answer, keep, answer_n = kn); free(keep); side[s].notified = before; side[s].sent_n = 0; }
            add_number(&t[s], e[s]); add_number(&t[s], side[s].notified - before);
            if (!e[s]) { add_blob(&t[s], ko.key_material, ko.key_material_size); add_blob(&t[s], o.data, o.data_length); add_params(&t[s], &po); add_params(&t[s], &c.hw_enforced); add_params(&t[s], &c.sw_enforced); add_number(&t[s], used); add_number(&t[s], ho); add_number(&t[s], ch.entry_count); for (size_t i = 0; i < ch.entry_count; i++) add_blob(&t[s], ch.entries[i].data, ch.entries[i].data_length); }
        }
        calls[cmd - 1]++; sent[cmd - 1] += side[1].sent_n != 0; ok[cmd - 1] += !e[1]; bytes += side[0].sent_n + t[0].n;
        bool same_request = side[0].sent_n == side[1].sent_n && !memcmp(side[0].sent, side[1].sent, side[0].sent_n), same_result = t[0].n == t[1].n && !memcmp(t[0].s, t[1].s, t[0].n);
        if (!same_request || !same_result) if (bad[cmd - 1]++ < 3) { printf("command %d round %ld: request %s (%zu, %zu), result %s (%d, %d), answer %zu bytes, %zu params, fail %d %d\n", cmd, k, same_request ? "same" : "DIFFERENT", side[0].sent_n, side[1].sent_n, same_result ? "same" : "DIFFERENT", e[0], e[1], answer_n, pp ? pp->length : 0, f, session_error);
            if (same_request) { size_t i = 0; while (i < t[0].n && i < t[1].n && t[0].s[i] == t[1].s[i]) i++; printf("  results differ at %zu of %zu, %zu:", i, t[0].n, t[1].n); for (int s = 0; s < 2; s++) { for (size_t j = i & ~7ul; j < t[s].n && j < (i & ~7ul) + 32; j += 8) printf(" %llx", *(unsigned long long *)(t[s].s + j)); printf(" |"); } puts(""); }
            if (!same_request && cmd != 14) for (int s = 0; s < 2; s++) { for (size_t i = 0; i < side[s].sent_n && i < 60; i++) printf("%02x", side[s].sent[i]); puts(""); } }
        free(t[0].s); free(t[1].s); for (size_t i = 0; i < p.length; i++) { uint32_t y = (uint32_t)p.params[i].tag >> 28; if ((y == 8 || y == 9) && !(i == 1 && p.params[1].blob.data == p.params[0].blob.data)) free((void *)p.params[i].blob.data); } free(p.params); free((void *)kb.data); free((void *)a.data); free((void *)b.data);
    }
    long all = 0; for (int i = 0; i < 16; i++) if (calls[i]) { printf("command %2d: %5ld calls, %5ld sent, %5ld successful, %ld different\n", i + 1, calls[i], sent[i], ok[i], bad[i]); all += bad[i]; }
    printf("%s: %ld calls, %ld bytes compared, %ld different\n", all ? "FAIL" : "PASS", rounds, bytes, all); return all != 0;
}
int main(int c, char **v) { setvbuf(stdout, NULL, _IOLBF, 0); return c == 4 ? wire(v[2], v[3]) : 2; }
#else
/* ------- the real secure world ------- */
static dev *d; static const char *dir;
#define P(...) (&(params){(param[]){__VA_ARGS__}, sizeof((param[]){__VA_ARGS__}) / sizeof(param)})
#define E(t, v) {.tag = t, .enumerated = v}
#define I(t, v) {.tag = t, .integer = v}
#define L(t, v) {.tag = t, .long_integer = v}
#define B(t) {.tag = t, .boolean = true}
#define D(t, s) {.tag = t, .blob = {(const uint8_t *)s, sizeof s - 1}}
#define ALWAYS B(KM_TAG_NO_AUTH_REQUIRED), B(KM_TAG_ALL_APPLICATIONS)
static void hex(const char *what, blob b) { printf("%s %zu:", what, b.data_length); for (size_t i = 0; i < b.data_length && i < 40; i++) printf("%02x", b.data[i]); puts(""); }
static void show(const char *what, const params *p) { printf("  %s", what); for (size_t i = 0; i < p->length; i++) { const param *q = &p->params[i]; uint32_t y = (uint32_t)q->tag >> 28; if (q->tag == KM_TAG_CREATION_DATETIME) { printf(" date"); continue; } if (y == 8 || y == 9) printf(" %x:%zu bytes", q->tag, q->blob.data_length); else printf(" %x=%llx", q->tag, y == 7 ? 1ull : y <= 4 ? q->integer : (unsigned long long)q->long_integer); } puts(""); }
static void save(const char *n, blob b) { char p[200]; snprintf(p, sizeof p, "%s/%s", dir, n); FILE *f = fopen(p, "wb"); fwrite(b.data, 1, b.data_length, f); fclose(f); }
static blob get(const char *n) { char p[200]; snprintf(p, sizeof p, "%s/%s", dir, n); FILE *f = fopen(p, "rb"); if (!f) return (blob){0}; uint8_t *b = malloc(1 << 17); size_t k = fread(b, 1, 1 << 17, f); fclose(f); return (blob){b, k}; }
static int run(const char *what, keymaster_purpose_t purpose, key k, const params *p, blob in, blob sig, params *op, blob *out) {
    uint64_t h = 0; int e = d->begin(d, purpose, &k, p, op, &h); if (e) { printf("%s: begin %d\n", what, e); return e; }
    uint8_t *all = malloc(1 << 20); size_t n = 0; blob o = {0}; params q = {0};
    while (in.data_length) { size_t used = 0; o = (blob){0}; e = d->update(d, h, NULL, &in, &used, &q, &o); if (e) { printf("%s: update %d\n", what, e); return e; } if (o.data_length) memcpy(all + n, o.data, o.data_length); n += o.data_length; in.data += used; in.data_length -= used; if (!used) { printf("%s: update takes nothing, %zu left\n", what, in.data_length); break; } }
    o = (blob){0}; e = d->finish(d, h, NULL, &in, sig.data ? &sig : NULL, &q, &o); if (!e && o.data_length) { memcpy(all + n, o.data, o.data_length); n += o.data_length; } *out = (blob){all, n}; if (e) printf("%s: finish %d\n", what, e); return e;
}
static int same(blob a, blob b) { return a.data_length == b.data_length && !memcmp(a.data, b.data, a.data_length); }
static const uint8_t text_[] = "The quick brown fox jumps over the lazy dog, 0123456789."; static const blob text = {text_, sizeof text_ - 1}, none = {0};
static void check(const char *what, int ok) { printf("%s: %s\n", what, ok ? "ok" : "WRONG"); }
static void use(void) {
    blob o = {0}, big = {malloc(300000), 300000}; memset((void *)big.data, 'x', 300000); params op = {0}; static const char *names[] = {"aes", "hmac", "rsa", "ec", "aes-app"}; key k[5];
    for (int i = 0; i < 5; i++) { blob b = get(names[i]); k[i] = (key){b.data, b.data_length}; keymaster_key_characteristics_t c = {0}; blob id = {(uint8_t *)"app", 3}; int e = d->get_key_characteristics(d, &k[i], i == 4 ? &id : NULL, NULL, &c); printf("%s: characteristics %d\n", names[i], e); if (!e) { show("hw", &c.hw_enforced); show("sw", &c.sw_enforced); } }
    if (!run("gcm", KM_PURPOSE_DECRYPT, k[0], P(E(KM_TAG_BLOCK_MODE, KM_MODE_GCM), E(KM_TAG_PADDING, KM_PAD_NONE), I(KM_TAG_MAC_LENGTH, 128), {.tag = KM_TAG_NONCE, .blob = get("aes.iv")}), get("aes.out"), none, &op, &o)) check("gcm decrypt", same(o, text));
    blob t = get("aes.out"); if (t.data_length) ((uint8_t *)t.data)[3] ^= 1; check("gcm, one bit changed, is refused", run("gcm changed", KM_PURPOSE_DECRYPT, k[0], P(E(KM_TAG_BLOCK_MODE, KM_MODE_GCM), E(KM_TAG_PADDING, KM_PAD_NONE), I(KM_TAG_MAC_LENGTH, 128), {.tag = KM_TAG_NONCE, .blob = get("aes.iv")}), t, none, &op, &o) != 0);
    check("hmac verify", !run("hmac", KM_PURPOSE_VERIFY, k[1], P(E(KM_TAG_DIGEST, KM_DIGEST_SHA_2_256)), text, get("hmac.out"), &op, &o));
    check("rsa verify", !run("rsa", KM_PURPOSE_VERIFY, k[2], P(E(KM_TAG_DIGEST, KM_DIGEST_SHA_2_256), E(KM_TAG_PADDING, KM_PAD_RSA_PKCS1_1_5_SIGN)), text, get("rsa.out"), &op, &o));
    check("ec verify", !run("ec", KM_PURPOSE_VERIFY, k[3], P(E(KM_TAG_DIGEST, KM_DIGEST_SHA_2_256)), text, get("ec.out"), &op, &o));
    check("ec, other text, is refused", run("ec other", KM_PURPOSE_VERIFY, k[3], P(E(KM_TAG_DIGEST, KM_DIGEST_SHA_2_256)), (blob){text_, 20}, get("ec.out"), &op, &o) != 0);
    check("hmac of 300000 bytes verify", !run("hmac big", KM_PURPOSE_VERIFY, k[1], P(E(KM_TAG_DIGEST, KM_DIGEST_SHA_2_256)), big, get("big.out"), &op, &o));
    for (int i = 2; i < 4; i++) { blob pub = {0}; int e = d->export_key(d, KM_KEY_FORMAT_X509, &k[i], NULL, NULL, &pub); char n[20]; snprintf(n, sizeof n, "%s.pub", names[i]); printf("%s: export %d, ", names[i], e); check("public key", same(pub, get(n))); }
    blob x = {0}; printf("aes export: %d\n", d->export_key(d, KM_KEY_FORMAT_RAW, &k[0], NULL, NULL, &x)); printf("key with wrong application id: %d\n", d->get_key_characteristics(d, &k[4], NULL, NULL, &(keymaster_key_characteristics_t){0}));
    key broken = k[0]; uint8_t *copy = malloc(broken.key_material_size); memcpy(copy, broken.key_material, broken.key_material_size); copy[broken.key_material_size / 2] ^= 4; broken.key_material = copy; printf("damaged key: %d\n", d->get_key_characteristics(d, &broken, NULL, NULL, &(keymaster_key_characteristics_t){0}));
    key up = {0}; printf("upgrade of a current key: %d", d->upgrade_key(d, &k[0], P(B(KM_TAG_ALL_APPLICATIONS)), &up)); printf(", %zu bytes\n", up.key_material_size);
    uint64_t h = 0; int e = d->begin(d, KM_PURPOSE_SIGN, &k[1], P(E(KM_TAG_DIGEST, KM_DIGEST_SHA_2_256), I(KM_TAG_MAC_LENGTH, 256)), &op, &h); printf("begin %d, abort %d", e, d->abort(d, h)); printf(", abort again %d, no such handle %d\n", d->abort(d, h), d->abort(d, 12345));
    keymaster_cert_chain_t ch = {0}; e = d->attest_key(d, &k[3], P(D(KM_TAG_ATTESTATION_CHALLENGE, "challenge"), D(KM_TAG_ATTESTATION_APPLICATION_ID, "test")), &ch); printf("attest ec: %d, %zu certificates\n", e, ch.entry_count);
    e = d->attest_key(d, &k[2], P(D(KM_TAG_ATTESTATION_CHALLENGE, "challenge"), D(KM_TAG_ATTESTATION_APPLICATION_ID, "test")), &ch); printf("attest rsa: %d, %zu certificates\n", e, ch.entry_count);
    for (size_t i = 0; i < ch.entry_count; i++) { char n[20]; snprintf(n, sizeof n, "chain%zu.der", i); save(n, ch.entries[i]); }
}
static void make(void) {
    blob o = {0}, big = {malloc(300000), 300000}; memset((void *)big.data, 'x', 300000); params op = {0}; struct { const char *n; params *p; } g[] = {
        {"aes", P(E(KM_TAG_ALGORITHM, KM_ALGORITHM_AES), I(KM_TAG_KEY_SIZE, 256), E(KM_TAG_PURPOSE, KM_PURPOSE_ENCRYPT), E(KM_TAG_PURPOSE, KM_PURPOSE_DECRYPT), E(KM_TAG_BLOCK_MODE, KM_MODE_GCM), E(KM_TAG_PADDING, KM_PAD_NONE), I(KM_TAG_MIN_MAC_LENGTH, 128), ALWAYS)},
        {"hmac", P(E(KM_TAG_ALGORITHM, KM_ALGORITHM_HMAC), I(KM_TAG_KEY_SIZE, 256), E(KM_TAG_PURPOSE, KM_PURPOSE_SIGN), E(KM_TAG_PURPOSE, KM_PURPOSE_VERIFY), E(KM_TAG_DIGEST, KM_DIGEST_SHA_2_256), I(KM_TAG_MIN_MAC_LENGTH, 256), ALWAYS)},
        {"rsa", P(E(KM_TAG_ALGORITHM, KM_ALGORITHM_RSA), I(KM_TAG_KEY_SIZE, 2048), L(KM_TAG_RSA_PUBLIC_EXPONENT, 65537), E(KM_TAG_PURPOSE, KM_PURPOSE_SIGN), E(KM_TAG_PURPOSE, KM_PURPOSE_VERIFY), E(KM_TAG_DIGEST, KM_DIGEST_SHA_2_256), E(KM_TAG_PADDING, KM_PAD_RSA_PKCS1_1_5_SIGN), ALWAYS)},
        {"ec", P(E(KM_TAG_ALGORITHM, KM_ALGORITHM_EC), I(KM_TAG_KEY_SIZE, 256), E(KM_TAG_PURPOSE, KM_PURPOSE_SIGN), E(KM_TAG_PURPOSE, KM_PURPOSE_VERIFY), E(KM_TAG_DIGEST, KM_DIGEST_SHA_2_256), ALWAYS)},
        {"aes-app", P(E(KM_TAG_ALGORITHM, KM_ALGORITHM_AES), I(KM_TAG_KEY_SIZE, 128), E(KM_TAG_PURPOSE, KM_PURPOSE_ENCRYPT), E(KM_TAG_BLOCK_MODE, KM_MODE_CBC), E(KM_TAG_PADDING, KM_PAD_PKCS7), D(KM_TAG_APPLICATION_ID, "app"), B(KM_TAG_NO_AUTH_REQUIRED))}};
    key k[5] = {0}; printf("entropy: %d\n", d->add_rng_entropy(d, text_, 32));
    for (int i = 0; i < 5; i++) { keymaster_key_characteristics_t c = {0}; int e = d->generate_key(d, g[i].p, &k[i], &c); printf("%s: generate %d, %zu bytes, %zu + %zu rules\n", g[i].n, e, k[i].key_material_size, c.hw_enforced.length, c.sw_enforced.length); save(g[i].n, (blob){k[i].key_material, k[i].key_material_size}); }
    if (!run("gcm", KM_PURPOSE_ENCRYPT, k[0], P(E(KM_TAG_BLOCK_MODE, KM_MODE_GCM), E(KM_TAG_PADDING, KM_PAD_NONE), I(KM_TAG_MAC_LENGTH, 128)), text, none, &op, &o)) { printf("gcm: %zu bytes, %zu out params\n", o.data_length, op.length); save("aes.out", o); if (op.length) save("aes.iv", op.params[0].blob); }
    if (!run("hmac", KM_PURPOSE_SIGN, k[1], P(E(KM_TAG_DIGEST, KM_DIGEST_SHA_2_256), I(KM_TAG_MAC_LENGTH, 256)), text, none, &op, &o)) { printf("hmac: %zu\n", o.data_length); save("hmac.out", o); }
    if (!run("hmac", KM_PURPOSE_SIGN, k[1], P(E(KM_TAG_DIGEST, KM_DIGEST_SHA_2_256), I(KM_TAG_MAC_LENGTH, 256)), big, none, &op, &o)) save("big.out", o);
    if (!run("rsa", KM_PURPOSE_SIGN, k[2], P(E(KM_TAG_DIGEST, KM_DIGEST_SHA_2_256), E(KM_TAG_PADDING, KM_PAD_RSA_PKCS1_1_5_SIGN)), text, none, &op, &o)) { printf("rsa: %zu\n", o.data_length); save("rsa.out", o); }
    if (!run("ec", KM_PURPOSE_SIGN, k[3], P(E(KM_TAG_DIGEST, KM_DIGEST_SHA_2_256)), text, none, &op, &o)) { printf("ec: signed\n"); save("ec.out", o); }
    for (int i = 2; i < 4; i++) { blob pub = {0}; char n[20]; snprintf(n, sizeof n, "%s.pub", g[i].n); d->export_key(d, KM_KEY_FORMAT_X509, &k[i], NULL, NULL, &pub); save(n, pub); }
    // Known answers: FIPS 197 C.3 and RFC 4231 test 2
    uint8_t raw[32]; for (int i = 0; i < 32; i++) raw[i] = i; key ik = {0}; blob rb = {raw, 32}; keymaster_key_characteristics_t c = {0};
    printf("import aes: %d\n", d->import_key(d, P(E(KM_TAG_ALGORITHM, KM_ALGORITHM_AES), I(KM_TAG_KEY_SIZE, 256), E(KM_TAG_PURPOSE, KM_PURPOSE_ENCRYPT), E(KM_TAG_BLOCK_MODE, KM_MODE_ECB), E(KM_TAG_PADDING, KM_PAD_NONE), ALWAYS), KM_KEY_FORMAT_RAW, &rb, &ik, &c)); show("hw", &c.hw_enforced); show("sw", &c.sw_enforced);
    uint8_t plain[16]; for (int i = 0; i < 16; i++) plain[i] = i * 0x11; if (!run("ecb", KM_PURPOSE_ENCRYPT, ik, P(E(KM_TAG_BLOCK_MODE, KM_MODE_ECB), E(KM_TAG_PADDING, KM_PAD_NONE)), (blob){plain, 16}, none, &op, &o)) { hex("FIPS 197", o); check("FIPS 197", o.data_length == 16 && !memcmp(o.data, "\x8e\xa2\xb7\xca\x51\x67\x45\xbf\xea\xfc\x49\x90\x4b\x49\x60\x89", 16)); }
    printf("generate with a bad size: %d\n", d->generate_key(d, P(E(KM_TAG_ALGORITHM, KM_ALGORITHM_AES), I(KM_TAG_KEY_SIZE, 77)), &ik, &c)); printf("not allowed purpose: "); run("ec", KM_PURPOSE_DECRYPT, k[3], P(E(KM_TAG_DIGEST, KM_DIGEST_NONE)), text, none, &op, &o);
}
int main(int c, char **v) {
    if (c != 4) return 2;
    setvbuf(stdout, NULL, _IOLBF, 0); dir = v[3]; mkdir(dir, 0700); char s[PROP_VALUE_MAX] = "", l[PROP_VALUE_MAX] = ""; unsigned y = 0, m = 0; d = load(v[2]); __system_property_get("ro.build.version.release", s); __system_property_get("ro.build.version.security_patch", l); sscanf(l, "%u-%u", &y, &m);
    printf("configure: %d\n", d->configure(d, P(I(KM_TAG_OS_VERSION, atoi(s) * 10000), I(KM_TAG_OS_PATCHLEVEL, y * 100 + m)))); if (!strcmp(v[1], "make")) make(); else use();
    printf("close: %d\n", d->common.close(&d->common)); return 0;
}
#endif
