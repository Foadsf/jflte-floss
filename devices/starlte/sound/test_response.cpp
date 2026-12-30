// SPDX-License-Identifier: Apache-2.0
// sbprobe LIB PARAMS: gain of a speaker-tuning library against frequency, level and volume, in its own process
#include <dlfcn.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>
#include <time.h>
static void *L; template <class T> static T sym(const char *n) { void *p = dlsym(L, n); if (!p) { printf("missing %s\n", n); exit(1); } return (T)p; }
static void *(*create)(int); static int (*init)(void *, int), (*rate)(void *, int), (*load)(void *, const char *, bool, float *), (*motion)(void *, int), (*orient)(void *, int), (*clear_)(void *), (*exe)(void *, void *, const void *, int, float); static void (*destroy)(void *);
static float table[17] = {        0, 54, 58, 62, 65, 69, 73, 76, 79, 82, 85, 87, 90, 93, 96, 100, 1};
struct Gain { double l, r; };
// both channels get a sine; returns out/in in dB over the last third
static Gain run(void *o, double f, double dbfs, float vol, bool only_left = false, int n = 24000) {
    clear_(o); double A = pow(10, dbfs / 20), cl = 0, sl = 0, cr = 0, sr = 0; int m = 0; float b[960];
    for (int k = 0; k < n; k += 480) { for (int i = 0; i < 480; i++) { float x = A * sin(2 * M_PI * f * (k + i) / 48000); b[2 * i] = x; b[2 * i + 1] = only_left ? 0 : x; }
        int r = exe(o, b, b, 480, vol); if (r != 480) { printf("exe %d\n", r); exit(1); }
        if (k >= n * 2 / 3) for (int i = 0; i < 480; i++, m++) { double p = 2 * M_PI * f * (k + i) / 48000; cl += b[2 * i] * cos(p); sl += b[2 * i] * sin(p); cr += b[2 * i + 1] * cos(p); sr += b[2 * i + 1] * sin(p); } }
    auto g = [&](double c, double s) { return 20 * log10(2 * sqrt(c * c + s * s) / m / A + 1e-9); }; return {g(cl, sl), g(cr, sr)};
}
int main(int c, char **v) {
    L = dlopen(v[1], RTLD_NOW); if (!L) { printf("%s\n", dlerror()); return 1; }
    create = sym<void *(*)(int)>("_ZN30SoundBooster_Interface_Factory6CreateEi"); destroy = sym<void (*)(void *)>("_ZN30SoundBooster_Interface_Factory7DestroyEP25SoundBooster_Interface_IF"); init = sym<int (*)(void *, int)>("_ZN22SoundBooster_Interface4InitE13SB_BitDepth_T"); rate = sym<int (*)(void *, int)>("_ZN22SoundBooster_Interface18SamplingRateConfigEi");
    load = sym<int (*)(void *, const char *, bool, float *)>("_ZN22SoundBooster_Interface13LoadParameterEPKcbPf"); motion = sym<int (*)(void *, int)>("_ZN22SoundBooster_Interface9SetMotionEi"); orient = sym<int (*)(void *, int)>("_ZN22SoundBooster_Interface14SetOrientationE23SB_Device_Orientation_T"); clear_ = sym<int (*)(void *)>("_ZN22SoundBooster_Interface9BuffClearEv"); exe = sym<int (*)(void *, void *, const void *, int, float)>("_ZN22SoundBooster_Interface3ExeEPvPKvif");
    void *o = create(2); printf("init %d rate %d load %d\n", init(o, 3), rate(o, 48000), load(o, v[2], false, table));
    double F[] = {60, 100, 150, 200, 300, 400, 550, 750, 1000, 1500, 2000, 3000, 4500, 6500, 9000, 12000, 16000, 19000};
    printf("%-22s", "Hz"); for (double f : F) printf("%7.0f", f); puts("");
    for (float vol : {-10.f, -100.f}) for (double d : {-70., -50., -40., -30., -20., -12., -6., 0.}) { printf("vol %6.1f in %5.0f dB ", vol, d); for (double f : F) printf("%7.1f", run(o, f, d, vol, false, 9600).l); puts(""); }
    for (int m = 0; m < 2; m++) for (int q = 0; q < 4; q++) { motion(o, m); orient(o, q); printf("flat %d orient %d  L-only ", m, q); for (double f : {100., 300., 1000., 3000., 9000.}) { Gain g = run(o, f, -20, -10.f, true, 9600); printf(" %6.1f/%6.1f", g.l, g.r); } puts(""); }
    motion(o, 1); orient(o, 0); clear_(o); float b[960]; std::vector<float> imp; for (int k = 0; k < 20; k++) { memset(b, 0, sizeof b); if (!k) b[0] = b[1] = 0.01f; exe(o, b, b, 480, -10.f); for (int i = 0; i < 480; i++) imp.push_back(b[2 * i]); } int first = -1, peak = 0; for (int i = 0; i < 9600; i++) { if (first < 0 && fabs(imp[i]) > 1e-6) first = i; if (fabs(imp[i]) > fabs(imp[peak])) peak = i; } printf("impulse: first %d peak %d (%.5f)\n", first, peak, imp[peak]);
    timespec a, z; clock_gettime(CLOCK_MONOTONIC, &a); for (int k = 0; k < 500; k++) { for (int i = 0; i < 960; i++) b[i] = 0.1f * ((rand() % 2001) / 1000.f - 1); exe(o, b, b, 480, -10.f); } clock_gettime(CLOCK_MONOTONIC, &z); printf("5 s of sound take %.0f ms\n", (z.tv_sec - a.tv_sec) * 1e3 + (z.tv_nsec - a.tv_nsec) / 1e6); destroy(o);
}
