// SPDX-License-Identifier: Apache-2.0
// test_camera DIR: what the camera's helper libraries in DIR answer; run it on the stock and the free ones and compare.
// The sensor service is only reachable from the linker's vendor section, so put everything in /data/nativetest/vendor/x
// and run LD_LIBRARY_PATH=$PWD/stock ./test_camera $PWD/stock
// Lines that start with a sensor's name carry live readings and differ a little from run to run.
#include <dlfcn.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static const char *dir;
static void *lib(const char *n) { char p[300]; snprintf(p, sizeof p, "%s/%s", dir, n); void *h = dlopen(p, RTLD_NOW); if (!h) { puts(dlerror()); exit(1); } return h; }
static void *sym(void *h, const char *n) { void *f = dlsym(h, n); if (!f) { printf("missing: %s\n", n); exit(1); } return f; }

static void plugin(void) {
    void *h = lib("libuniplugin.so");
    void *(*load)(const char *) = (void *(*)(const char *))sym(h, "uni_plugin_load");
    const char *names[] = {"com.samsung.vdis", "nothing", "a name that is longer than the forty characters allowed"};
    for (int i = 0; i < 3; i++) printf("load %d\n", load(names[i]) != NULL);
    const char *one[] = {"uni_plugin_init", "uni_plugin_deinit", "uni_plugin_process"};
    for (int i = 0; i < 3; i++) printf("%s %d\n", one[i], ((int (*)(void *))sym(h, one[i]))(NULL));
    printf("set %d get %d unload %d\n", ((int (*)(void *, const char *, int, void *))sym(h, "uni_plugin_set"))(NULL, "x", 1, NULL),
           ((int (*)(void *, const char *, int, void *))sym(h, "uni_plugin_get"))(NULL, "x", 1, NULL), ((int (*)(void **))sym(h, "uni_plugin_unload"))(NULL));
}

static void marker(void) {
    void *h = lib("libuniapi.so");
    int (*add)(const char *, const char *, int, int) = (int (*)(const char *, const char *, int, int))sym(h, "_Z17uni_appMarker_addPKcS0_ii");
    int (*size)(int) = (int (*)(int))sym(h, "_Z21uni_appMarker_getSizei");
    void (*flat)(char *, int) = (void (*)(char *, int))sym(h, "_Z21uni_appMarker_flattenPci");
    void (*init)(void) = (void (*)(void))sym(h, "_Z12uni_api_initv"), (*deinit)(void) = (void (*)(void))sym(h, "_Z14uni_api_deinitv");
    char big[700], out[2048]; memset(big, 'b', sizeof big);
    init();
    printf("add %d %d %d %d\n", add("one", "123", 3, 0), add("two", big, 700, 0), add("three", "x\0y", 3, 0), add("one", "9", 1, 9));
    printf("bad %d %d %d %d %d\n", add("one", "1", 0, 0), add("one", "1", 1, 10), add("one", "1", 1, -1), add(NULL, "1", 1, 0), add("n", NULL, 1, 0));
    printf("replace %d %d sizes %d %d %d %d\n", add("two", "zz", 2, 0), add("one", big, 300, 0), size(0), size(9), size(5), size(10));
    int n = size(0); memset(out, '.', sizeof out); flat(out, 0);
    for (int i = 0; i < n + 3; i++) printf("%02x", (unsigned char)out[i]);
    printf("\nafter %d %d again %d\n", size(0), size(9), add("one", "123", 3, 0));
    memset(out, '.', 8); flat(out, 5); flat(NULL, 0); printf("empty %.4s left %d\n", out, size(0));
    deinit(); init(); printf("new %d %d\n", size(0), size(9)); deinit();
}

static double ms(void) { struct timespec t; clock_gettime(CLOCK_BOOTTIME, &t); return t.tv_sec * 1e3 + t.tv_nsec / 1e6; }
static void sensors(void) {
    void *h = lib("libsensorlistener.so");
    void *(*load)(void) = (void *(*)(void))sym(h, "_ZN7android20sensor_listener_loadEv");
    int (*unload)(void **) = (int (*)(void **))sym(h, "_ZN7android22sensor_listener_unloadEPPv");
    int (*on)(void *, int, int) = (int (*)(void *, int, int))sym(h, "_ZN7android29sensor_listener_enable_sensorEPvii");
    int (*off)(void *, int) = (int (*)(void *, int))sym(h, "_ZN7android30sensor_listener_disable_sensorEPvi");
    int (*get)(void *, int, void *, bool) = (int (*)(void *, int, void *, bool))sym(h, "_ZN7android24sensor_listener_get_dataEPviPNS_19SensorListenerEventEb");
    union { float f[32]; uint32_t u[32]; int64_t t[16]; } e;
    void *l = load(); printf("load %d twice the same %d\n", l != NULL, l == load());
    printf("no handle %d %d %d\n", on(NULL, 1, 0), off(NULL, 1), get(NULL, 1, &e, false));
    printf("before %d; unknown sensor %d; rotation %d\n", get(l, 1, &e, false), on(l, 3, 0), on(l, 8, 0));
    const struct { const char *n; int id, us, first, last; } s[] = {{"accel", 1, 10000, 0, 2}, {"gyro", 2, 5000, 4, 9}, {"light", 4, 200000, 10, 10}, {"flicker", 16, 10000, 12, 20}, {"light_ir", 32, 200000, 21, 27}, {"prox_flicker", 64, 0, 28, 28}};
    for (int i = 0; i < 6; i++) printf("enable %s %d\n", s[i].n, on(l, s[i].id, s[i].us));
    sleep(2);
    for (int i = 0; i < 6; i++) {
        memset(&e, 0x7f, sizeof e); int r = get(l, s[i].id, &e, false), touched = 0;
        for (int k = 0; k < 32; k++) if (e.u[k] != 0x7f7f7f7f) { if (k < s[i].first || k > s[i].last) printf("%s wrote word %d\n", s[i].n, k); touched++; }
        printf("%s: %d, %d words:", s[i].n, r, touched);
        for (int k = s[i].first; k <= s[i].last; k++) if (e.u[k] != 0x7f7f7f7f && !(s[i].id == 2 && k > 6)) printf(" %.2f", (double)e.f[k]);
        if (s[i].id == 2) printf(" age %.0f ms", ms() - (double)e.t[4] / 1e6);
        puts("");
    }
    int64_t last = 0; int fresh = 0; double t0 = ms();
    for (int i = 0; i < 100; i++) { get(l, 2, &e, true); fresh += e.t[4] > last; last = e.t[4]; }
    printf("gyro waited: %d of 100 new, %.1f ms each\n", fresh, (ms() - t0) / 100);
    on(l, 2, 5000); off(l, 2); printf("second user left, still on %d\n", get(l, 2, &e, false));
    void *copy = l; unload(&copy); printf("unload while in use keeps the handle %d\n", copy == l);
    for (int i = 0; i < 6; i++) printf("disable %s %d then get %d\n", s[i].n, off(l, s[i].id), get(l, s[i].id, &e, false));
    printf("disable again %d\n", off(l, 1)); printf("unload %d handle %d\n", unload(&l), l != NULL); printf("unload nothing %d\n", unload(NULL));
    l = load(); int r = on(l, 1, 10000); sleep(1); memset(&e, 0, sizeof e); int g = get(l, 1, &e, true);
    printf("second round %d %d gravity %d\n", r, g, fabsf(sqrtf(e.f[0] * e.f[0] + e.f[1] * e.f[1] + e.f[2] * e.f[2]) - 9.8f) < 1); printf("off %d\n", off(l, 1)); unload(&l);
}

int main(int c, char **v) { if (c < 2) return 2; dir = v[1]; setbuf(stdout, NULL); plugin(); marker(); sensors(); return 0; }
