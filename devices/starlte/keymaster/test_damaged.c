// SPDX-License-Identifier: Apache-2.0
// Damaged answers from a pretended secure world, for the PC: build with -fsanitize=address,undefined.
#include "keymaster_starlte.c"
static uint64_t r_ = 88172645463325252ull; static uint64_t rnd(void) { r_ ^= r_ << 13; r_ ^= r_ >> 7; return r_ ^= r_ << 17; }
static uint8_t *w, big[RECORD_MAX + 64]; static uint8_t *maps[2]; static int map_n;
int __android_log_print(int p, const char *t, const char *f, ...) { return 0; }
int __system_property_get(const char *n, char *v) { strcpy(v, strstr(n, "mobi") ? "true" : strstr(n, "patch") ? "2026-12-01" : "17"); return (int)strlen(v); }
mcResult_t mcOpenDevice(uint32_t d) { return 0; } mcResult_t mcCloseDevice(uint32_t d) { return 0; } mcResult_t mcCloseSession(mcSessionHandle_t *s) { return 0; }
mcResult_t mcOpenTrustlet(mcSessionHandle_t *s, mcSpid_t i, uint8_t *t, uint32_t n, uint8_t *c, uint32_t l) { s->sessionId = 3; map_n = 0; return 0; }
mcResult_t mcMap(mcSessionHandle_t *s, void *b, uint32_t n, mcBulkMap_t *m) { maps[map_n++ & 1] = b; m->sVirtualAddr = 4096; return 0; } mcResult_t mcUnmap(mcSessionHandle_t *s, void *b, mcBulkMap_t *m) { return 0; }
mcResult_t mcGetSessionErrorCode(mcSessionHandle_t *s, int32_t *e) { *e = -1; return 0; } mcResult_t mcNotify(mcSessionHandle_t *s) { return 0; }
static void wb(uint8_t b) { *--w = b; } static void hd(uint8_t t, size_t n) { int k = 0; if (n > 127) { for (size_t v = n; v; v >>= 8, k++) wb((uint8_t)v); wb(0x80 | k); } else wb((uint8_t)n); wb(t); }
static void num(uint64_t v) { uint8_t *e = w; do { wb((uint8_t)v); v >>= 8; } while (v); if (*w & 0x80) wb(0); hd(2, (size_t)(e - w)); }
mcResult_t mcWaitNotification(mcSessionHandle_t *s, int32_t t) {
    w = big + RECORD_MAX; uint8_t *end = w, *e = w; for (int i = (int)(rnd() % 6); i--;) { uint8_t *p = w; uint32_t y = 1 + (uint32_t)(rnd() % 10); if (y == 8 || y == 9) { size_t n = rnd() % 200; for (size_t j = 0; j < n; j++) wb((uint8_t)rnd()); hd(4, n); hd(0xa1, (size_t)(p - w)); } else { num(y == 7 ? rnd() & 1 : rnd() >> 33); hd(0xa0, (size_t)(p - w)); } num(y << 28 | rnd() % 800); hd(0x30, (size_t)(p - w)); } hd(0x31, (size_t)(e - w)); hd(0xa4, (size_t)(e - w));
    for (int f = 3; f >= 2; f--) { e = w; size_t n = rnd() % 300; for (size_t j = 0; j < n; j++) wb((uint8_t)rnd()); hd(4, n); hd(0xa0 | f, (size_t)(e - w)); } e = w; num(rnd()); hd(0xa1, (size_t)(e - w)); e = w; num(rnd() % 9); hd(0xa0, (size_t)(e - w)); num(0); num((uint32_t)getpid()); num(1); num(2); hd(0x30, (size_t)(end - w));
    size_t n = (size_t)(end - w); for (int i = (int)(rnd() % 5); i--;) w[rnd() % (rnd() & 1 ? 40 : n)] = rnd() & 1 ? (uint8_t)rnd() : (uint8_t[]){0x80, 0x84, 0xff, 0x82, 0x7f, 0, 0x30, 2}[rnd() & 7];
    memcpy(maps[1] + 8, w, n); if (rnd() % 20 == 0) n = rnd() & 1 ? rnd() : rnd() % (n + 1); memcpy(maps[1], &n, 8); return rnd() % 500 ? 0 : 5;
}
static void fp(params_t *p) { free_params(p); }
int main(void) {
    hw_device_t *hd_; if (methods.open(&HMI.common, "keymaster", &hd_)) return 1; device_t *d = (device_t *)hd_; long good = 0; const long all = 400000;
    uint8_t k[64] = {1}; key_t_ key = {k, sizeof k}; param_t p[] = {{.tag = KM_TAG_ALGORITHM, .enumerated = 32}, {.tag = KM_TAG_NO_AUTH_REQUIRED, .boolean = true}}; params_t ps = {p, 2}; blob_t in = {k, 33};
    for (long i = 0; i < all; i++) { keymaster_key_characteristics_t c = {0}; key_t_ ko = {0}; blob_t o = {0}; params_t po = {0}; size_t used; uint64_t h; error_t e;
        switch (rnd() % 6) { case 0: e = d->generate_key(d, &ps, &ko, &c); break; case 1: e = d->get_key_characteristics(d, &key, &in, NULL, &c); break; case 2: e = d->begin(d, 0, &key, &ps, &po, &h); break; case 3: e = d->update(d, 5, &ps, &in, &used, &po, &o); break; case 4: e = d->finish(d, 5, NULL, &in, &in, &po, &o); break; default: e = d->export_key(d, 0, &key, NULL, NULL, &o); }
        good += !e; free((void *)ko.key_material); free((void *)o.data); fp(&po); fp(&c.hw_enforced); fp(&c.sw_enforced); }
    d->common.close(&d->common); printf("PASS: %ld answers, %ld accepted\n", all, good); return 0;
}
