// SPDX-License-Identifier: Apache-2.0
/*
 * Prints what a set of helper libraries answers, for comparing the stock files with the free ones:
 *   test_helpers DIR      loads DIR/<library>.so; run it once per directory and diff the two outputs
 * The radio client talks to this program, not to the radio daemon: socket_local_client() below replaces libcutils'.
 */
#include <dlfcn.h>
#include <endian.h>
#include <poll.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static const char *dir;
static void *lib(const char *name) {
    char p[512]; snprintf(p, sizeof p, "%s/%s.so", dir, name);
    void *h = dlopen(p, RTLD_NOW | RTLD_LOCAL);
    if (!h) printf("%s: %s\n", name, dlerror());
    return h;
}
static void *sym(void *h, const char *n) { void *f = dlsym(h, n); if (!f) { printf("missing: %s\n", n); exit(1); } return f; }

static void features(const char *name, const char *cls, bool slots) {
    void *h = lib(name); char s[160]; size_t n = strlen(cls);
    if (!h) return;
#define M(var, type, fmt) snprintf(s, sizeof s, fmt, n, cls); __typeof__(type) var = (type)sym(h, s)
    M(instance, void *(*)(void), "_ZN%zu%s11getInstanceEv");
    M(on, bool (*)(void *, const char *), "_ZN%zu%s15getEnableStatusEPKc"); M(on2, bool (*)(void *, const char *, bool), "_ZN%zu%s15getEnableStatusEPKcb");
    M(num, int (*)(void *, const char *), "_ZN%zu%s10getIntegerEPKc"); M(num2, int (*)(void *, const char *, int), "_ZN%zu%s10getIntegerEPKci");
    M(str, const char *(*)(void *, const char *), "_ZN%zu%s9getStringEPKc"); M(str2, const char *(*)(void *, const char *, char *), "_ZN%zu%s9getStringEPKcPc");
    void *o = instance(); char *other = "other", key[256];
    printf("## %s instance %d\n", name, o != NULL);
    FILE *f = fopen("keys", "r"); int count = 0;
    while (f && fgets(key, sizeof key, f)) {
        key[strcspn(key, "\n")] = 0; count++;
        printf("%s %d %d %d %d %d [%s] [%s]\n", key, on(o, key), on2(o, key, true), on2(o, key, false), num(o, key), num2(o, key, 77), str(o, key), str2(o, key, other));
        if (!slots) continue;
        M(son, bool (*)(void *, int, const char *), "_ZN%zu%s15getEnableStatusEiPKc"); M(son2, bool (*)(void *, int, const char *, bool), "_ZN%zu%s15getEnableStatusEiPKcb");
        M(snum, int (*)(void *, int, const char *), "_ZN%zu%s10getIntegerEiPKc"); M(snum2, int (*)(void *, int, const char *, int), "_ZN%zu%s10getIntegerEiPKci");
        M(sstr, const char *(*)(void *, int, const char *), "_ZN%zu%s9getStringEiPKc"); M(sstr2, const char *(*)(void *, int, const char *, char *), "_ZN%zu%s9getStringEiPKcPc");
        for (int i = 0; i < 2; i++)
            printf(" slot %d: %d %d %d %d [%s] [%s]\n", i, son(o, i, key), son2(o, i, key, true), snum(o, i, key), snum2(o, i, key, 77), sstr(o, i, key), sstr2(o, i, key, other));
    }
    if (f) fclose(f);
    const char *c = slots ? "SecNativeFeature" : "FloatingFeature", *k = "SEC_FLOATING_FEATURE_COMMON_CONFIG_EDGE";
#define C(var, type, fn) snprintf(s, sizeof s, "%s_%s", c, fn); __typeof__(type) var = (type)sym(h, s)
    C(con, int (*)(const char *), "getEnableStatus"); C(con2, int (*)(const char *, int), "getEnableStatusWithDefault");
    C(cn, int (*)(const char *), "getInteger"); C(cn2, int (*)(const char *, int), "getIntegerWithDefault");
    C(cs, const char *(*)(const char *), "getString"); C(cs2, const char *(*)(const char *, char *), "getStringWithDefault");
    printf("C: %d %d %d %d [%s] [%s] [%s]; %d keys\n", con(k), con2("none", 1), cn(k), cn2("none", 5), cs(k), cs("none"), cs2("none", other), count);
}

static void carrier(void) {
    void *h = lib("libsemnativecarrierfeature"), *o;
    if (!h) return;
    o = ((void *(*)(void))sym(h, "_ZN23SemNativeCarrierFeature11getInstanceEv"))();
    printf("## carrier instance %d\n", o != NULL);
    bool (*on)(void *, int, const char *, bool, bool) = sym(h, "_ZN23SemNativeCarrierFeature15getEnableStatusEiPKcbb");
    int (*num)(void *, int, const char *, int, bool) = sym(h, "_ZN23SemNativeCarrierFeature6getIntEiPKcib");
    const char *(*str)(void *, int, const char *, const char *, bool) = sym(h, "_ZN23SemNativeCarrierFeature9getStringEiPKcS1_b");
    const char *keys[] = {"CarrierFeature_RIL_ConfigNetworkTypeCapability", "CarrierFeature_VoiceCall_ConfigOpStyleForVolte", "none"};
    for (int k = 0; k < 3; k++) for (int slot = 0; slot < 2; slot++) for (int b = 0; b < 2; b++)
        printf("%s %d %d: %d %d %d [%s] %d\n", keys[k], slot, b, on(o, slot, keys[k], true, b), on(o, slot, keys[k], false, b), num(o, slot, keys[k], 42, b),
               str(o, slot, keys[k], "dflt", b), str(o, slot, keys[k], NULL, b) == NULL);
}

static void services(void) {
    void *h = lib("libengmode_client");
    if (h) { uint32_t (*st)(int, int) = sym(h, "getStatus"); printf("## engmode %08x %08x %08x\n", st(0x10, 200), st(1, 100), st(0, 0)); }
    if ((h = lib("libvkmanager_vendor"))) {
        char fake[64] = {0};
        printf("## vault instance %d writable %d destroy %d\n", ((void *(*)(void))sym(h, "_ZN18VaultKeeperManager11getInstanceEv"))() != NULL,
               ((int (*)(void *))sym(h, "_ZN18VaultKeeperManager17checkDataWritableEv"))(fake), ((int (*)(void *))sym(h, "_ZN18VaultKeeperManager7destroyEv"))(fake));
    }
}

// The radio daemon's side
static int server = -1; static int wake;
__attribute__((visibility("default"))) int socket_local_client(const char *name, int space, int type) {
    int v[2]; printf("connect %s %d %d\n", name, space, type);
    if (server >= 0) close(server);
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, v)) return -1;
    server = v[1]; return v[0];
}
__attribute__((visibility("default"))) int acquire_wake_lock(int l, const char *id) { (void)l; (void)id; wake++; return 0; }
__attribute__((visibility("default"))) int release_wake_lock(const char *id) { (void)id; wake--; return 0; }

typedef struct RilClient RilClient; static RilClient *me;
static void hex(const char *t, const void *p, size_t n) { printf("%s", t); for (size_t i = 0; i < n; i++) printf(" %02x", ((const uint8_t *)p)[i]); printf("\n"); }
static int done(RilClient *c, const void *d, size_t n) { printf("  done own %d len %zu", c == me, n); hex("", d, d ? n : 0); return 0; }
static int done2(RilClient *c, const void *d, size_t n) { printf("  second own %d len %zu", c == me, n); hex("", d, d ? n : 0); return 0; }
static int unsol(RilClient *c, const void *d, size_t n) { printf("  unsol own %d len %zu", c == me, n); hex("", d, d ? n : 0); return 0; }
static int error(void *d, int e) { printf("  error %s %d\n", (char *)d, e); return 0; }
static uint32_t sent(void) {    // print what the client sent, return the token
    uint8_t b[9000]; size_t n = 0; struct pollfd p = {server, POLLIN, 0};
    while (poll(&p, 1, 60) > 0) { ssize_t r = read(server, b + n, sizeof b - n); if (r <= 0) break; n += (size_t)r; }
    if (n > 200) { uint32_t s = 0; for (size_t i = 0; i < n; i++) s = s * 31 + b[i]; printf("  sent %zu bytes, sum %08x\n", n, s); } else hex("  sent", b, n);
    uint32_t t = 0; if (n >= 12) memcpy(&t, b + 8, 4);
    return t;
}
static void answer(const char *what, const void *words, size_t n, size_t split) {
    uint8_t b[9000]; uint32_t len = htobe32((uint32_t)n); memcpy(b, &len, 4); memcpy(b + 4, words, n); n += 4;
    printf("answer: %s\n", what);
    if (split) { (void)!write(server, b, split); usleep(20000); (void)!write(server, b + split, n - split); } else (void)!write(server, b, n);
    usleep(40000); printf("  wake locks %d\n", wake);
}
static void client(void) {
    void *h = lib("libsecril-client"); if (!h) return;
    printf("## radio client\n");
    RilClient *(*OpenClient_RILD)(void) = sym(h, "OpenClient_RILD");
    int (*Connect_RILD)(RilClient *) = sym(h, "Connect_RILD"), (*Connect_RILD_Second)(RilClient *) = sym(h, "Connect_RILD_Second"), (*isConnected_RILD)(RilClient *) = sym(h, "isConnected_RILD"),
        (*Disconnect_RILD)(RilClient *) = sym(h, "Disconnect_RILD"), (*CloseClient_RILD)(RilClient *) = sym(h, "CloseClient_RILD"),
        (*RegisterUnsolicitedHandler)(RilClient *, uint32_t, void *) = sym(h, "RegisterUnsolicitedHandler"), (*RegisterRequestCompleteHandler)(RilClient *, uint32_t, void *) = sym(h, "RegisterRequestCompleteHandler"),
        (*RegisterErrorCallback)(RilClient *, void *, void *) = sym(h, "RegisterErrorCallback"), (*Invoke)(RilClient *, char *, size_t) = sym(h, "InvokeOemRequestHookRaw");
    bool (*connected)(RilClient *) = (void *)isConnected_RILD;
    int (*two[])(RilClient *, int, int) = {sym(h, "SetCallVolume"), sym(h, "SetCallAudioPath"), sym(h, "SetTwoMicControl")}, (*one[])(RilClient *, int) = {sym(h, "SetCallClockSync"), sym(h, "SetMute")};
    char data[4096]; for (size_t i = 0; i < sizeof data; i++) data[i] = (char)(i * 7 + 1);
    printf("no client: %d %d %d %d %d %d\n", Connect_RILD(NULL), Disconnect_RILD(NULL), CloseClient_RILD(NULL), Invoke(NULL, data, 4), two[0](NULL, 1, 2), RegisterErrorCallback(NULL, NULL, NULL));
    me = OpenClient_RILD(); printf("open %d connected %d\n", me != NULL, connected(me));
    printf("not connected: %d %d\n", Invoke(me, data, 4), two[0](me, 1, 2));
    printf("register %d %d %d\n", RegisterRequestCompleteHandler(me, 59, (void *)done), RegisterUnsolicitedHandler(me, 11009, (void *)unsol), RegisterErrorCallback(me, (void *)error, "data"));
    printf("connect %d again %d connected %d\n", Connect_RILD(me), Connect_RILD(me), connected(me));
    for (size_t n = 0; n < 9; n++) { printf("invoke %zu: %d\n", n, Invoke(me, data, n)); uint32_t t = sent(); uint32_t a[] = {0, t, 0, (uint32_t)n, 0x64636261, 0x68676665}; answer("data", a, 16 + ((n + 3) & ~3u), 0); }
    printf("invoke 4096: %d\n", Invoke(me, data, 4096)); uint32_t t = sent();
    { uint32_t a[] = {0, t, 2}; answer("request failed", a, 12, 0); answer("same token again", a, 12, 0); }
    { uint32_t a[] = {0, 0x40, 0, 0}; answer("unknown token", a, 16, 0); uint32_t z[] = {0, 0, 0, 0}; answer("token 0", z, 16, 0); }
    { uint32_t a[] = {1, 11009, 6, 0x64636261, 0x6665}; answer("notification", a, 20, 0); answer("in two pieces", a, 20, 2); answer("in two pieces", a, 20, 13); a[1] = 11010; answer("nobody listens", a, 20, 0); a[2] = 0; a[1] = 11009; answer("empty", a, 12, 0); }
    { uint32_t a[] = {7, 1, 2}; answer("unknown type", a, 12, 0); }
    { uint32_t a[] = {htobe32(12), 1, 11009, 0, htobe32(16), 1, 11009, 2, 0x4241}; printf("two at once\n"); (void)!write(server, a, sizeof a); usleep(40000); }
    printf("replace handler %d\n", RegisterRequestCompleteHandler(me, 59, (void *)done2)); Invoke(me, data, 2); t = sent(); { uint32_t a[] = {0, t, 0, 0}; answer("no data", a, 16, 0); }
    printf("remove handler %d again %d\n", RegisterRequestCompleteHandler(me, 59, NULL), RegisterRequestCompleteHandler(me, 59, NULL)); Invoke(me, data, 2); t = sent(); { uint32_t a[] = {0, t, 0, 0}; answer("not wanted", a, 16, 0); }
    for (int i = 0; i < 3; i++) for (int v = 0; v < 3; v++) { printf("two values %d: %d\n", i, two[i](me, v, 5 - v)); t = sent(); uint32_t a[] = {0, t, 0, 0}; answer("ok", a, 16, 0); }
    for (int i = 0; i < 2; i++) for (int v = 0; v < 2; v++) { printf("one value %d: %d\n", i, one[i](me, v)); t = sent(); uint32_t a[] = {0, t, 0, 0}; answer("ok", a, 16, 0); }
    int full = 0; for (uint32_t id = 1; id <= 40; id++) full += RegisterUnsolicitedHandler(me, id, (void *)unsol) == 6;
    for (uint32_t id = 1; id <= 40; id++) RegisterUnsolicitedHandler(me, id, NULL);
    printf("handlers refused %d\n", full);
    printf("33 requests:"); for (int i = 0; i < 33; i++) printf(" %d", Invoke(me, data, 1)); printf("\n"); sent();
    printf("reset handler %d\n", RegisterUnsolicitedHandler(me, 11020, (void *)unsol)); printf("server closes\n"); close(server); server = -1; usleep(100000);
    printf("connected %d invoke %d\n", connected(me), Invoke(me, data, 1));
    printf("second %d connected %d\n", Connect_RILD_Second(me), connected(me)); Invoke(me, data, 3); sent();
    printf("disconnect %d connected %d\n", Disconnect_RILD(me), connected(me)); usleep(50000);
    printf("connect %d close %d wake %d\n", Connect_RILD(me), CloseClient_RILD(me), wake);
}

int main(int argc, char **argv) {
    if (argc < 2) return 2;
    dir = argv[1]; setvbuf(stdout, NULL, _IOLBF, 0);
    alarm(40);
#ifdef __LP64__
    features("libfloatingfeature", "SemFloatingFeature", false); carrier(); services();
#endif
    features("libsecnativefeature", "SecNativeFeature", true); client();
    printf("end\n");
    return 0;
}
