// SPDX-License-Identifier: Apache-2.0
/*
 * Compares the free libwrappergps.so with the stock one, on the phone but without the radio daemon and without gpsd.
 *
 * Built twice from this file: with -DFAKE it is a stand-in for libsecril-client.so and libsecnativefeature.so that records
 * every call and lets the test choose the return values; without it, it is the test. Each library runs in a process of its
 * own, performs the same fixed list of steps and writes down all it sees; the parent compares the two records byte by byte.
 *
 *   test_wrapper_gps STOCK FREE FAKE [BROKEN...]   compare; also hostile input for FREE, and each BROKEN library must be noticed
 *   test_wrapper_gps map LIB FAKE                  print which input byte each output byte comes from
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef int (*unsol_t)(void *, const void *, size_t);
typedef int (*err_t)(void *, int);
struct fake {   // shared between the stand-in and the test
    int connected, connect_ret, invoke_ret, reg_ret[3], other_ret; bool open_fails;
    const char *sales;
    void (*event)(int kind, uint64_t arg, const void *data, size_t len);
    unsol_t done, unsol; err_t error; void *error_data;
};
enum { OPEN = 'O', CLOSE = 'C', CONNECT = 'c', CONNECT2 = '2', DISCONNECT = 'D', IS = 'i', REG = 'r', SEND = 'S', FEATURE = 'f', CALL = 'V', ERROR = 'E', RET = 'R' };

#ifdef FAKE
#define API __attribute__((visibility("default")))
API struct fake fake;
static char client[64];
static void ev(int k, uint64_t a, const void *p, size_t n) { if (fake.event) fake.event(k, a, p, n); }
static uint64_t id(void *c) { return c == client ? 1 : c ? 2 : 0; }
API void *OpenClient_RILD(void) { ev(OPEN, 0, NULL, 0); return fake.open_fails ? NULL : client; }
API int CloseClient_RILD(void *c) { ev(CLOSE, id(c), NULL, 0); return fake.other_ret; }
API int Connect_RILD(void *c) { ev(CONNECT, id(c), NULL, 0); return fake.connect_ret; }
API int Connect_RILD_Second(void *c) { ev(CONNECT2, id(c), NULL, 0); return fake.connect_ret; }
API int Disconnect_RILD(void *c) { ev(DISCONNECT, id(c), NULL, 0); return fake.other_ret; }
API int isConnected_RILD(void *c) { ev(IS, id(c), NULL, 0); return fake.connected; }
API int RegisterRequestCompleteHandler(void *c, uint32_t i, unsol_t f) { ev(REG, id(c) << 32 | i, NULL, 0); fake.done = f; return c ? fake.reg_ret[0] : 3; }
API int RegisterUnsolicitedHandler(void *c, uint32_t i, unsol_t f) { ev(REG, id(c) << 32 | i, NULL, 0); fake.unsol = f; return c ? fake.reg_ret[1] : 3; }
API int RegisterErrorCallback(void *c, err_t f, void *d) { ev(REG, id(c) << 32 | !!d, NULL, 0); fake.error = f; fake.error_data = d; return c ? fake.reg_ret[2] : 3; }
API int InvokeOemRequestHookRaw(void *c, char *d, size_t n) { ev(SEND, id(c), d, n); return fake.invoke_ret; }
API const char *SecNativeFeature_getString(const char *name) { ev(FEATURE, 0, name, strlen(name)); return fake.sales; }
#else

#include <dlfcn.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

static struct fake *fake;
static struct {
    void *(*open)(void), *(*open2)(void);
    int (*close)(void *), (*connect)(void *), (*connect2)(void *), (*connected)(void *), (*disconnect)(void *), (*check)(void *);
    int (*on_unsol)(void *, int, void *), (*on_done)(void *, int, void *), (*on_error)(void *, void *);
    int (*invoke)(void *, const void *, size_t);
    int (*send)(const void *, void *, int, const char *, uint8_t, uint8_t);
} w;

static void *need(void *h, const char *n) { void *p = dlsym(h, n); if (!p) { fprintf(stderr, "missing: %s\n", n); _exit(3); } return p; }
static void load(const char *lib, const char *fakelib) {
    void *f = dlopen(fakelib, RTLD_NOW | RTLD_GLOBAL);  // first: its soname then stands for the real libsecril-client.so
    void *h = f ? dlopen(lib, RTLD_NOW | RTLD_LOCAL) : NULL;
    if (!h) { fprintf(stderr, "dlopen: %s\n", dlerror()); _exit(3); }
    fake = need(f, "fake");
    w.open = need(h, "wrapperOpenClient_RILD"); w.open2 = need(h, "wrapperOpenClient_RILD_second");
    w.close = need(h, "wrapperCloseClient_RILD"); w.connect = need(h, "wrapperConnect_RILD"); w.connect2 = need(h, "wrapperConnect_RILD_second");
    w.connected = need(h, "wrapperisConnected_RILD"); w.disconnect = need(h, "wrapperDisconnect_RILD"); w.check = need(h, "wrpperCheckConnectRILD");
    w.on_unsol = need(h, "wrapperRegisterUnsolicitedHandler"); w.on_done = need(h, "wrapperRegisterRequestCompleteHandler");
    w.on_error = need(h, "wrapperRegisterErrorCallback"); w.invoke = need(h, "wrapperInvokeOemRequestHookRaw");
    w.send = need(h, "wrapperSendInvokeOemRequestHookRaw");
}
// The stand-in must really be in the way: opening must reach it, or the test ends before anything could reach the radio daemon
static int opened;
static void count_open(int k, uint64_t a, const void *p, size_t n) { (void)a; (void)p; (void)n; opened += k == OPEN; }
static void check_fake(bool second) {   // second: do not ask for the operator
    fake->event = count_open; fake->sales = "VZW"; fake->connected = 1;
    (second ? w.open2 : w.open)();   // creates a client object only; it does not connect
    if (opened != 1 || !fake->unsol) { fprintf(stderr, "the library does not use the stand-in\n"); _exit(3); }
}

static uint64_t seed = 20261230;
static uint32_t rnd(void) { seed ^= seed << 13; seed ^= seed >> 7; seed ^= seed << 17; return (uint32_t)(seed >> 16); }
static void fill(uint8_t *p, size_t n) { for (size_t i = 0; i < n; i++) p[i] = (uint8_t)rnd(); }

// Leave known bytes on the stack, so that uninitialised output shows up as a difference
static __attribute__((noinline)) void dirty(int v) { volatile uint8_t s[40000]; for (size_t i = 0; i < sizeof s; i++) s[i] = (uint8_t)v; }

/* ---- map ---- */
static uint8_t last[8192]; static size_t last_len; static int last_n;
static void keep(int k, uint64_t a, const void *p, size_t n) { (void)a; if (k == SEND || k == CALL) { last_len = n; last_n++; memcpy(last, p, n < sizeof last ? n : sizeof last); } }
static int cb_keep(void *c, const void *p, size_t n) { (void)c; keep(CALL, 0, p, n); return 0; }

struct pin { int off, val; };
static void map(bool send, int type, const char *what, const struct pin *pins, int npins) {
    enum { RUNS = 6, IN = 6144 };
    static uint8_t in[RUNS][IN], out[RUNS][sizeof last]; size_t len = 0;
    last_n = 0;
    for (int r = 0; r < RUNS; r++) {
        fill(in[r], IN);
        if (send) { in[r][0] = 0x0e; in[r][1] = (uint8_t)type; } else in[r][5] = (uint8_t)type;
        for (int i = 0; i < npins; i++) in[r][(send ? 4 : 0) + pins[i].off] = (uint8_t)pins[i].val;
        last_len = 0; dirty(r * 37);
        if (send) w.invoke((void *)fake, in[r], 4096); else fake->unsol((void *)fake, in[r], IN);
        len = last_len; memcpy(out[r], last, len);
    }
    if (!last_n) return;
    printf("%s %02x %s: len %zx\n", send ? "send" : "note", type, what, len);
    static int src[sizeof last];   // >=0 input offset, -1-const, -1000 unknown
    for (size_t j = 0; j < len; j++) {
        bool same = true; for (int r = 1; r < RUNS; r++) same &= out[r][j] == out[0][j];
        src[j] = -1000;
        if (same) { src[j] = -1 - out[0][j]; continue; }
        for (int i = 0; i < IN; i++) { bool ok = true; for (int r = 0; r < RUNS && ok; r++) ok = in[r][i] == out[r][j]; if (ok) { src[j] = i - (send ? 4 : 0); break; } }
    }
    for (size_t j = 0, e; j < len; j = e) {
        e = j + 1;
        if (src[j] >= 0) { while (e < len && src[e] == src[j] + (int)(e - j)) e++; printf("   out %zx..%zx = in %x..%x\n", j, e, src[j], src[j] + (int)(e - j)); }
        else if (src[j] == -1000) { while (e < len && src[e] == -1000) e++; printf("   out %zx..%zx ???", j, e); for (int r = 0; r < RUNS; r++) printf(" %02x", out[r][j]); printf("\n"); }
        else if (src[j] == -1) { while (e < len && src[e] == -1) e++; printf("   out %zx..%zx = 0\n", j, e); }
        else { printf("   out %zx.. =", j); for (e = j; e < len && src[e] < -1 && src[e] > -1000; e++) printf(" %02x", -1 - src[e]); printf("\n"); }
    }
}
#define MAP(send, type, what, ...) do { static const struct pin p[] = {{0, 0}, ##__VA_ARGS__}; map(send, type, what, p + 1, (int)(sizeof p / sizeof *p) - 1); } while (0)
#define U32(o, v) {o, v}, {o + 1, 0}, {o + 2, 0}, {o + 3, 0}

static void maps(void) {
    fake->event = keep;
    w.on_unsol(NULL, 0x2ee9, (void *)cb_keep);
    for (int t = 0; t < 256; t++) {
        if (t == 0x35 || t == 0x44 || t == 0x45 || t == 0x63 || t == 0x64 || (t >= 0x52 && t <= 0x57) || t == 0x62) continue;
        map(true, t, "", NULL, 0);
    }
    MAP(true, 0x35, "type 0 count 0", U32(1, 0), {0xf8, 0}); MAP(true, 0x35, "type 0 count 15", U32(1, 0), {0xf8, 15});
    MAP(true, 0x35, "type 1 count 0", U32(1, 1), {0xb, 0}); MAP(true, 0x35, "type 1 count 16", U32(1, 1), {0xb, 16});
    MAP(true, 0x35, "type 2 count 0", U32(1, 2), {0x178, 0}); MAP(true, 0x35, "type 2 count 16", U32(1, 2), {0x178, 16}); MAP(true, 0x35, "type 3", U32(1, 3));
    MAP(true, 0x44, "count 0", {5, 0}); MAP(true, 0x44, "count 32", {5, 32});
    MAP(true, 0x45, "mode 0", {5, 0}, {0x11, 5}); MAP(true, 0x45, "mode 1, no 11", {5, 1}, {0x11, 0});
    MAP(true, 0x45, "mode 1", {5, 1}, {0x11, 5}); MAP(true, 0x45, "mode 2", {5, 2}, {0x11, 5}); MAP(true, 0x45, "mode 3", {5, 3}, {0x11, 5});
    MAP(true, 0x63, "1", {0, 1}); MAP(true, 0x63, "2", {0, 2}); MAP(true, 0x64, "1", {0, 1}); MAP(true, 0x64, "2", {0, 2});
    MAP(true, 0x52, "flag 0", {4, 0}); MAP(true, 0x52, "flag 2", {4, 2}); MAP(true, 0x53, "flag 0", {4, 0}); MAP(true, 0x53, "flag 8", {4, 8});
    MAP(true, 0x56, "0", {4, 0}); MAP(true, 0x56, "1", {4, 1}); MAP(true, 0x56, "2", {4, 2}); MAP(true, 0x56, "10", {4, 0x10}); MAP(true, 0x56, "20", {4, 0x20}, {5, 0}); MAP(true, 0x56, "20 with 5&3", {4, 0x20}, {5, 1}); MAP(true, 0x56, "ff", {4, 0xff}, {5, 1});
    MAP(true, 0x57, "0", {4, 0}); MAP(true, 0x57, "10", {4, 0x10}); MAP(true, 0x57, "20", {4, 0x20}); MAP(true, 0x57, "30", {4, 0x30}); MAP(true, 0x57, "e5", {4, 0xe5}); MAP(true, 0x57, "c5", {4, 0xc5});
    MAP(true, 0x62, "flags 0", {4, 0}); MAP(true, 0x62, "flags 4", {4, 4}); MAP(true, 0x62, "flags 10", {4, 0x10});
    for (int t = 0; t < 256; t++) { if (t == 0x23 || t == 0x35 || t == 0x36 || t == 0x64 || t == 0x54 || t == 0x55 || t == 0x57 || t == 0x61) continue; map(false, t, "", NULL, 0); }
    for (int b = 0; b < 9; b++) {
        char s[16]; snprintf(s, sizeof s, "bit %d", b);
        struct pin p[] = {U32(7, 0), U32(0x9c, 16), U32(0x120, 16), U32(0x65b, 64), U32(0xdfa, 16)}; p[b / 8].val = 1 << b % 8;
        map(false, 0x23, s, p, sizeof p / sizeof *p);
    }
    MAP(false, 0x35, "small", U32(0x1f, 3)); MAP(false, 0x35, "0x10", U32(0x1f, 16)); MAP(false, 0x36, "count 0", {0xb, 0}); MAP(false, 0x36, "count 32", {0xb, 32});
    MAP(false, 0x64, "1", {7, 1}); MAP(false, 0x64, "2 1", {7, 2}, {9, 1}); MAP(false, 0x64, "2 2", {7, 2}, {9, 2}); MAP(false, 0x64, "2 3", {7, 2}, {9, 3});
    MAP(false, 0x54, "0", {0xb, 0}); MAP(false, 0x54, "8", {0xb, 8}); MAP(false, 0x54, "2 1", {0xb, 2}, {0xc, 1}); MAP(false, 0x54, "2 2", {0xb, 2}, {0xc, 2}); MAP(false, 0x54, "2 3", {0xb, 2}, {0xc, 3}); MAP(false, 0x54, "2 4", {0xb, 2}, {0xc, 4}); MAP(false, 0x54, "2 8", {0xb, 2}, {0xc, 8}); MAP(false, 0x54, "a 8", {0xb, 10}, {0xc, 8});
    MAP(false, 0x55, "0", {0xb, 0}); MAP(false, 0x55, "1", {0xb, 1}); MAP(false, 0x55, "2", {0xb, 2}); MAP(false, 0x55, "10", {0xb, 0x10}); MAP(false, 0x55, "ff", {0xb, 0xff});
    MAP(false, 0x57, "0 0", {0xb, 0}, {0xd, 0}); MAP(false, 0x57, "4 0", {0xb, 4}, {0xd, 0}); MAP(false, 0x57, "0 1", {0xb, 0}, {0xd, 1});
    MAP(false, 0x61, "len 0", {8, 0}, {9, 0}); MAP(false, 0x61, "len 5", {8, 5}, {9, 0}); MAP(false, 0x61, "len 100", {8, 0}, {9, 1});
}
/* ---- compare: what each library does with the same steps ---- */
enum { STEP = 's', CASES = 260, MSG = 8192 };
struct rec { uint32_t kind, len; uint64_t arg; };
static FILE *out;
static void put(int k, uint64_t a, const void *p, size_t n) { struct rec r = {(uint32_t)k, (uint32_t)n, a}; fwrite(&r, sizeof r, 1, out); if (n) fwrite(p, 1, n, out); }
static void step(const char *what, int id, int i) { char s[64]; int n = snprintf(s, sizeof s, "%s %02x case %d", what, id, i); put(STEP, (uint64_t)id, s, (size_t)n); }
static void ret(int64_t r) { put(RET, (uint64_t)r, NULL, 0); }
static int cb_ret;
static int cb_put(void *c, const void *p, size_t n) { put(CALL, c == (void *)fake, p, n); return cb_ret; }
static int cb_err(void *d, int e) { put(ERROR, (uint64_t)!!d << 32 | (uint32_t)e, NULL, 0); return cb_ret; }

static uint32_t g32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static void p32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
static void most(uint8_t *p, uint32_t max) { if (*p > max) *p = (uint8_t)(*p % (max + 1)); }
// Counts: the stock library writes past its tables with more than max entries, so that is only tested with the free one
static void count32(uint8_t *p, uint32_t max) { switch (rnd() % 6) { case 0: p32(p, max); break; case 1: p32(p, 0x80000000u | rnd()); break; default: p32(p, rnd() % (max + 1)); } }
static void fix32(uint8_t *p, uint32_t max) { if (g32(p) > max && g32(p) <= INT32_MAX) p32(p, 0); }
static void epdu16(uint8_t *p) { uint16_t v = (uint16_t)(rnd() % 8 ? rnd() % 0x401 : 0x400); memcpy(p, &v, 2); }

static void pattern(uint8_t *p, size_t n, int i) {
    if (i == 0) memset(p, 0, n); else if (i == 1) memset(p, 0xff, n); else if (i == 2) for (size_t j = 0; j < n; j++) p[j] = (uint8_t)(j * 7 + (j >> 8)); else fill(p, n);
}
// Choose the fields on which the conversion depends
static void steer_send(int t, uint8_t *p, int i) {
    uint32_t r = rnd();
    if (t == 0x35) { if (r % 16) p32(p + 1, r / 16 % 4); if (p[0xf8] < 0x80) most(p + 0xf8, 15); if (i % 9 == 4) p[0xf8] = 15; most(p + 0xb, 16); if (i % 9 == 5) p[0xb] = 16; most(p + 0x178, 16); if (i % 9 == 6) p[0x178] = 16; }
    if (t == 0x44) { most(p + 5, 32); if (i % 9 == 4) p[5] = 32; }
    if (t == 0x45) { if (r % 8) p[5] = r / 8 % 5; if (r >> 16 & 1) p[0x11] = 0; }
    if (t == 0x63 || t == 0x64) if (r % 8) p[0] = r / 8 % 4;
    if (t >= 0x52 && t <= 0x62 && i > 2 && i < 35) p[4] = i < 11 ? (uint8_t)(1 << (i - 3)) : i < 19 ? (uint8_t)~(1 << (i - 11)) : (uint8_t)(i * 13);
    if (t == 0x56 && r & 1) p[5] = (uint8_t)(r >> 8 & 4);
}
static void steer_note(int t, uint8_t *p, int i) {     // p: the payload, 7 bytes after the start
    uint32_t r = rnd();
    if (t == 0x23) { p32(p, i < 9 ? 1u << i : i < 18 ? 0x1ffu & ~(1u << (i - 9)) : r % 4 ? r >> 8 & 0x1ff : r); count32(p + 0x95, 16); count32(p + 0x119, 16); count32(p + 0x654, 64); count32(p + 0xdf3, 16); }
    if (t == 0x35 && r % 4) p32(p + 0x18, r / 4 % 20);
    if (t == 0x36) { most(p + 4, 32); if (i % 9 == 4) p[4] = 32; }
    if (t == 0x51 || t == 0x57) epdu16(p + 7);
    if (t == 0x54) { epdu16(p + 0xdc4); if (r % 8) { p[4] = (uint8_t[]){2, 8, 10, 2}[r / 8 % 4]; p[5] = r / 32 % 10; } }
    if (t == 0x55) { epdu16(p + 0x24); if (i < 32) p[4] = (uint8_t)i; }
    if (t == 0x57) { p[4] = r % 6; if (r >> 8 & 1) p[6] = 0; }
    if (t == 0x61) { uint16_t v = (uint16_t)(i % 9 == 4 ? 0x100 : r % 0x101); memcpy(p + 1, &v, 2); }
    if (t == 0x64) { if (r % 8) p[0] = r / 8 % 4; if (r >> 16 & 7) p[2] = r >> 20 & 3; }
}
static void results(void) {     // mostly a good connection, sometimes a broken one
    uint32_t r = rnd();
    fake->connected = r & 7 ? 1 : 0; fake->connect_ret = r >> 3 & 3 ? 0 : r >> 5 & 1 ? 4 : -1; fake->invoke_ret = (int[]){0, 0, 0, 0, 3, 5, -1, -7}[r >> 8 & 7];
}
static void run_api(void) {
    static uint8_t m[MSG];
    int n = 0; fake->other_ret = 0;
    fake->sales = "VZW"; w.on_unsol(NULL, 0, (void *)cb_put); w.on_error(NULL, NULL);
    for (int fail = 0; fail < 5; fail++) for (int second = 0; second < 2; second++) {
        step("open", second, n++); memset(fake->reg_ret, 0, sizeof fake->reg_ret); fake->open_fails = fail == 4; if (fail && fail < 4) fake->reg_ret[fail - 1] = 6;
        ret((second ? w.open2 : w.open)() != NULL);
    }
    fake->open_fails = false; memset(fake->reg_ret, 0, sizeof fake->reg_ret); w.open();
    for (int v = -2; v < 6; v++) {
        fake->other_ret = fake->connect_ret = fake->connected = v; void *c = v & 1 ? (void *)fake : NULL;
        step("api", 0, n++); ret(w.close(c)); ret(w.connect(c)); ret(w.connect2(c)); ret(w.connected(c)); ret(w.disconnect(c));
        for (int i = 0; i < 2; i++) { fake->connected = i; ret(w.check(c)); }
    }
    step("handlers", 0, n++);
    ret(fake->error(fake->error_data, 5)); ret(w.on_error(NULL, (void *)cb_err));
    for (int e = -1; e < 8; e++) { cb_ret = e * 3; ret(fake->error(fake->error_data, e)); }
    ret(w.on_done(NULL, 59, (void *)cb_put)); fill(m, sizeof m);
    for (int i = 0; i < 256; i++) { m[1] = (uint8_t)i; ret(fake->done((void *)fake, m, 100)); }
    ret(w.on_unsol(NULL, 0x2ee9, NULL));
    for (int i = 0; i < 256; i++) { memset(m, 0, sizeof m); m[5] = (uint8_t)i; step("no handler", i, 0); ret(fake->unsol((void *)fake, m, sizeof m)); }
    ret(w.on_unsol(NULL, 0x2ee9, (void *)cb_put));
    static const char *const codes[] = {"VZW", "SPR", "XAS", "TMB", "", "VZWX", "VZ", "vzw"};
    for (size_t k = 0; k < sizeof codes / sizeof *codes; k++) {
        fake->sales = codes[k]; w.open();
        for (int t = 0x60; t < 0x64; t++) { memset(m, 3, sizeof m); m[5] = (uint8_t)t; m[9] = 0; step("operator", t, (int)k); ret(fake->unsol((void *)fake, m, sizeof m)); }
    }
    fake->sales = "VZW"; w.open();
    static const int lens[] = {0, 1, 2, 7, 100, 250, 251, 252, 256, 1000, 0xff9, 0xffa};
    for (size_t k = 0; k < sizeof lens / sizeof *lens; k++) { fill(m, sizeof m); fake->invoke_ret = (int)k - 3; step("raw", 0, (int)k); ret(w.send(m, (void *)fake, lens[k], "x", (uint8_t)rnd(), (uint8_t)rnd())); }
}
static void run_messages(void) {
    static uint8_t m[MSG]; static const uint16_t edge[] = {0, 1, 3, 4, 5, 6, 8, 9, 12, 16, 100, 256, 1000, 4095, 4096};
    for (int t = 0; t < 256; t++) for (int i = 0; i < (t < 0x68 ? CASES : 12); i++) {     // no message has a higher id
        pattern(m, sizeof m, i % 40); m[0] = 0x0e; m[1] = (uint8_t)t; steer_send(t, m + 4, i % 40);
        size_t len = i % 5 ? 4096 : i % 2 ? edge[rnd() % (sizeof edge / sizeof *edge)] : rnd() % 4097;
        size_t end = len < 4 ? 4 : len; memset(m + end, 0, sizeof m - end);     // gpsd leaves the last 4 bytes undefined; see NOTES.md
        results(); step("request", t, i); dirty((int)rnd());
        ret(w.invoke((void *)(i & 1 ? (void *)fake : NULL), m, len));
    }
    for (int t = 0; t < 256; t++) for (int i = 0; i < (t < 0x68 ? CASES : 12); i++) {     // no message has a higher id
        pattern(m, sizeof m, i % 40); m[5] = (uint8_t)t; steer_note(t, m + 7, i % 40);
        size_t len = i % 5 ? sizeof m : 7 + rnd() % (i % 2 ? 40 : 4600); memset(m + len, 0, sizeof m - len);
        if (t == 0x23) { fix32(m + 7 + 0x95, 16); fix32(m + 7 + 0x119, 16); fix32(m + 7 + 0x654, 64); fix32(m + 7 + 0xdf3, 16); }
        cb_ret = (int)rnd(); step("notification", t, i); dirty((int)rnd());
        ret(fake->unsol((void *)fake, m, len));
    }
}

/* ---- hostile input: only what the stock library cannot survive ---- */
static uint8_t *guard;      // a page that cannot be read follows
static uint8_t *at_end(const uint8_t *p, size_t n) { uint8_t *q = guard - n; memcpy(q, p, n); return q; }
static int bad;
#define EXPECT(c) do { if (!(c)) { bad++; printf("  not as expected: %s (line %d)\n", #c, __LINE__); } } while (0)
static uint32_t h32(size_t o) { return g32(last + o); }
static uint32_t h16(size_t o) { return last[o] | last[o + 1] << 8; }
static void hostile(void) {
    static uint8_t m[MSG], first[MSG]; void *c = (void *)fake;
    fake->event = keep; fake->connected = 1; fake->sales = "VZW"; w.open(); w.on_unsol(NULL, 0, (void *)cb_keep);
    int n = 0;
    // every length, with unreadable memory right behind the message, and unlimited counts
    for (int t = 0; t < 256; t++) for (int i = 0; i < 400; i++) {
        size_t len = i < 200 ? (size_t)i : rnd() % 4600; fill(m, sizeof m); if (i & 1) memset(m, 0xff, sizeof m);
        m[0] = 0x0e; m[1] = (uint8_t)t; size_t s = len > 4 ? len : 4; if (t == 0x35 && i % 3) p32(m + 5, i % 3 + (i >> 2 & 1) - 1);
        w.invoke(c, at_end(m, s), s); n++;     // gpsd's length counts the 4 bytes of the head
        m[5] = (uint8_t)t; if (t == 0x23) for (int o = 0; o < 4; o++) p32(m + 7 + (int[]){0x95, 0x119, 0x654, 0xdf3}[o], 0x7fffffff);
        fake->unsol(c, at_end(m, len), len); n++;
    }
    last_n = 0; EXPECT(w.invoke(c, m, 4097) == -1); EXPECT(w.invoke(c, m, SIZE_MAX) == -1); EXPECT(w.invoke(c, NULL, 10) == -1);
    EXPECT(w.send(m, c, -1, "", 1, 1) == -1); EXPECT(w.send(m, c, 0xffc, "", 1, 1) == -1);
    fake->unsol(c, NULL, 100); m[5] = 4; fake->unsol(c, m, 6); fake->unsol(c, m, 0); EXPECT(last_n == 0);
#define NOTE(t, setup) do { memset(m, 0xff, sizeof m); m[5] = t; uint8_t *p = m + 7; setup; last_len = 0; fake->unsol(c, m, sizeof m); } while (0)
    NOTE(0x23, { p32(p, 0x1ff); p32(p + 0x95, 17); p32(p + 0x119, 0x7fffffff); p32(p + 0x654, 65); p32(p + 0xdf3, 1000); });
    EXPECT(last_len == 0xec9 && h32(0x96) == 16 && h32(0x11a) == 16 && h32(0x655) == 64 && h32(0xdf4) == 16);
    NOTE(0x36, { p[4] = 33; }); EXPECT(last_len == 0x18a && last[5] == 32);
    NOTE(0x61, { p[1] = 1; p[2] = 1; }); EXPECT(last_len == 0x104 && h16(2) == 0x100);
    NOTE(0x51, { p[0] = 0; }); EXPECT(h16(8) == 0x400);
    NOTE(0x54, { p[0] = 0; }); EXPECT(h16(1 + 0xdc4) == 0x400);
    NOTE(0x55, { p[0] = 0; }); EXPECT(h16(1 + 0x24) == 0x400);
    NOTE(0x57, { p[0] = 0; }); EXPECT(h16(8) == 0x400);
#define REQ(t, setup) do { memset(m, 0xff, sizeof m); m[1] = t; uint8_t *p = m + 4; setup; last_len = 0; w.invoke(c, m, 4096); } while (0)
    REQ(0x35, { p32(p + 1, 0); p[0xf8] = 127; }); EXPECT(last_len == 0x1bb && last[0xc + 0xf8] == 15);
    REQ(0x35, { p32(p + 1, 1); }); EXPECT(last_len == 0x1bb && last[0xc + 0xb] == 16);
    REQ(0x35, { p32(p + 1, 2); }); EXPECT(last_len == 0x1bb && last[0xc + 0x178] == 16);
    REQ(0x44, { p[0] = 0; }); EXPECT(last_len == 0x152 && last[0xc + 5] == 32);
    // the 4 bytes that gpsd leaves undefined behind its message are not sent
    int same = 0, types = 0;
    for (int t = 0; t < 256; t++) for (int i = 0; i < 20; i++) {
        size_t len = 4 + rnd() % 500; fill(m, sizeof m); m[1] = (uint8_t)t;
        last_len = 0; w.invoke(c, m, len); if (!last_len) continue;
        size_t l = last_len; memcpy(first, last, l); fill(m + len, 4); w.invoke(c, m, len); types++; same += last_len == l && !memcmp(first, last, l);
    }
    EXPECT(types && same == types);
    printf("hostile input: %d messages, %d wrong\n", n, bad);
}
static void unknown_operator(void) { static uint8_t m[MSG]; fake->event = keep; w.on_unsol(NULL, 0, (void *)cb_keep); w.open2(); m[5] = 0x60; last_n = 0; fake->unsol((void *)fake, m, sizeof m); EXPECT(last_n == 0); }

// What the stock library does with such input, for NOTES.md
static void stock_hostile(int i) {
    static uint8_t m[MSG]; void *c = (void *)fake; fake->event = keep; fake->connected = 1; w.on_unsol(NULL, 0, (void *)cb_keep);
    memset(m, 0xff, sizeof m); m[1] = 0x35;
    if (i == 0) { fake->sales = "VZW"; w.open(); w.invoke(c, m, 4097); }
    if (i == 1) { fake->sales = "VZW"; w.open(); m[5] = 0x61; fake->unsol(c, m, sizeof m); }
    if (i == 2) { fake->sales = "VZW"; w.open(); m[5] = 0x23; p32(m + 7 + 0x119, 200); fake->unsol(c, m, sizeof m); }
    if (i == 3) { fake->sales = "VZW"; w.open(); m[1] = 0x44; w.invoke(c, m, 4096); }
    if (i == 4) { w.open2(); m[5] = 0x60; fake->unsol(c, m, sizeof m); }
}

/* ---- the parent ---- */
static pid_t spawn(const char *lib, const char *fakelib, int *fd, int mode) {   // mode 0: compare, 1: hostile, 2: unknown operator, 3...: stock
    int p[2]; if (pipe(p)) _exit(3);
    fflush(NULL); pid_t pid = fork();
    if (pid) { close(p[1]); *fd = p[0]; return pid; }
    close(p[0]);
    for (int s = 1; s < 32; s++) signal(s, SIG_DFL);    // no crash reports on the phone for what is expected here
    static uint8_t area[4 * 16384] __attribute__((aligned(16384))); guard = area + 3 * 16384; mprotect(guard, 16384, PROT_NONE);
    load(lib, fakelib); check_fake(mode == 2 || mode == 7);
    if (mode == 1) { hostile(); fflush(stdout); _exit(bad ? 1 : 0); }
    if (mode == 2) { unknown_operator(); fflush(stdout); _exit(bad ? 1 : 0); }
    if (mode >= 3) { stock_hostile(mode - 3); _exit(0); }
    out = fdopen(p[1], "wb"); setvbuf(out, NULL, _IOFBF, 1 << 16); fake->event = put;
    run_api(); run_messages();
    put(STEP, 999, "end", 3); fclose(out); _exit(0);
}
struct result { long steps, records, bytes, wrong; int sent, told, differ_types; bool complete; };
static bool get(FILE *f, struct rec *r, uint8_t *d, size_t cap) { return fread(r, sizeof *r, 1, f) == 1 && r->len < cap && (!r->len || fread(d, 1, r->len, f) == r->len); }
static struct result compare(const char *a, const char *b, const char *fakelib, bool quiet) {
    static uint8_t da[MSG * 2], db[MSG * 2]; char what[2 * MSG] = "start"; bool sent[256] = {0}, told[256] = {0}, wrong[2][256] = {{0}};
    int fa, fb; pid_t pa = spawn(a, fakelib, &fa, 0), pb = spawn(b, fakelib, &fb, 0);
    FILE *A = fdopen(fa, "rb"), *B = fdopen(fb, "rb"); struct result r = {0}; struct rec x, y; int id = 0, note = 0;
    for (;;) {
        bool ga = get(A, &x, da, sizeof da), gb = get(B, &y, db, sizeof db);
        if (!ga && !gb) break;
        if (ga != gb || x.kind != y.kind) { r.wrong++; if (!quiet) printf("  %s: the libraries do different things\n", what); break; }
        r.records++; r.bytes += x.len;
        if (x.kind == STEP) { r.steps++; memcpy(what, da, x.len); what[x.len] = 0; id = (int)x.arg; note = !strncmp(what, "notification", 12); if (id == 999) r.complete = true; }
        if (x.kind == SEND && !strncmp(what, "request", 7)) sent[id & 255] = true;
        if (x.kind == CALL && note) told[id & 255] = true;
        if (x.len != y.len || x.arg != y.arg || memcmp(da, db, x.len)) {
            r.wrong++; wrong[note][id & 255] = true;
            size_t i = 0; while (i < x.len && i < y.len && da[i] == db[i]) i++;
            if (!quiet && r.wrong <= 40) printf("  %s, %c: length %x %x, value %llx %llx, byte %zx is %02x %02x\n", what, (char)x.kind, x.len, y.len, (unsigned long long)x.arg, (unsigned long long)y.arg, i, da[i], db[i]);
        }
    }
    fclose(A); fclose(B); int sa, sb; waitpid(pa, &sa, 0); waitpid(pb, &sb, 0);
    if (sa || sb) { r.complete = false; if (!quiet) printf("  exit status %x and %x, last step: %s\n", sa, sb, what); }
    for (int t = 0; t < 256; t++) { r.sent += sent[t]; r.told += told[t]; r.differ_types += wrong[0][t] + wrong[1][t]; }
    return r;
}
int main(int argc, char **argv) {
    if (argc == 4 && !strcmp(argv[1], "map")) { load(argv[2], argv[3]); check_fake(false); maps(); return 0; }
    if (argc < 4) { fprintf(stderr, "usage: test_wrapper_gps STOCK FREE FAKE [BROKEN...] | map LIB FAKE\n"); return 2; }
    int fail = 0, fd, st;
    struct result r = compare(argv[1], argv[2], argv[3], false);
    printf("%s: %d request types and %d notification types, %ld steps, %ld records, %ld bytes compared, %ld differences%s\n", r.wrong || !r.complete ? "FAIL" : "PASS",
           r.sent, r.told, r.steps, r.records, r.bytes, r.wrong, r.complete ? "" : ", did not finish");
    fail |= r.wrong || !r.complete;
    for (int mode = 1; mode < 3; mode++) {
        waitpid(spawn(argv[2], argv[3], &fd, mode), &st, 0); close(fd);
        printf("%s: free library, %s (status %x)\n", st ? "FAIL" : "PASS", mode == 1 ? "hostile input" : "notification before the operator is known", st); fail |= !!st;
    }
    static const char *const what[] = {"4097 bytes from gpsd", "SUPL message of 65535 bytes", "200 ephemerides", "255 pseudoranges from gpsd", "operator not known"};
    for (int i = 0; i < 5; i++) { waitpid(spawn(argv[1], argv[3], &fd, 3 + i), &st, 0); close(fd); printf("info: stock library, %s: %s %d\n", what[i], WIFSIGNALED(st) ? "killed by signal" : "exit", WIFSIGNALED(st) ? WTERMSIG(st) : WEXITSTATUS(st)); }
    for (int i = 4; i < argc; i++) {
        r = compare(argv[1], argv[i], argv[3], true); bool ok = r.wrong && r.complete && r.differ_types == 1;
        printf("%s: negative control %s: %ld differences in %d message type(s)\n", ok ? "PASS" : "FAIL", strrchr(argv[i], '/') + 1, r.wrong, r.differ_types); fail |= !ok;
    }
    printf("%s\n", fail ? "FAILED" : "ALL PASSED");
    return fail;
}
#endif
