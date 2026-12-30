// SPDX-License-Identifier: Apache-2.0
// sbdump LIB PARAMS OUT BITS: runs a fixed test signal through the library: noise and tones in level steps, one turn of the phone, odd block sizes
#include <dlfcn.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <vector>
int main(int c, char **v) {
    void *L = dlopen(v[1], RTLD_NOW); if (!L || c < 5) { printf("%s\n", dlerror()); return 1; } int bits = atoi(v[4]);
#define S(r, n, a) auto n = (r(*) a)dlsym(L, N); 
    const char *N = "_ZN30SoundBooster_Interface_Factory6CreateEi"; S(void *, create, (int)) N = "_ZN22SoundBooster_Interface4InitE13SB_BitDepth_T"; S(int, init, (void *, int)) N = "_ZN22SoundBooster_Interface18SamplingRateConfigEi"; S(int, rate, (void *, int)) N = "_ZN22SoundBooster_Interface13LoadParameterEPKcbPf"; S(int, load, (void *, const char *, bool, float *))
    N = "_ZN22SoundBooster_Interface9SetMotionEi"; S(int, motion, (void *, int)) N = "_ZN22SoundBooster_Interface14SetOrientationE23SB_Device_Orientation_T"; S(int, orient, (void *, int)) N = "_ZN22SoundBooster_Interface3ExeEPvPKvif"; S(int, exe, (void *, void *, const void *, int, float))
    float t[17] = {0, 54, 58, 62, 65, 69, 73, 76, 79, 82, 85, 87, 90, 93, 96, 100, 1}; void *o = create(2); if (init(o, bits == 16 ? 0 : 3) || rate(o, 48000) || load(o, v[2], false, t)) { puts("setup failed"); return 1; } motion(o, 1); orient(o, 3);
    FILE *f = fopen(v[3], "wb"); uint32_t s = 7; float p[2] = {}; int blocks[] = {480, 480, 192, 37, 1024, 480, 1, 256}, n = 0, total = 48000 * 16; bool turned = false, up = false; std::vector<float> in(2 * 1024); std::vector<int16_t> i16(2 * 1024);
    float levels[] = {.02f, .3f, .02f, .9f, .1f, .003f, .5f, .02f};
    for (int k = 0; n < total; k++) { int m = blocks[k % 8];
        if (!turned && n > 48000 * 9) { orient(o, 1); turned = true; } if (!up && n > 48000 * 12) { motion(o, 0); up = true; }
        for (int i = 0; i < m; i++) { double T = (n + i) / 48000.0; float a = levels[int(T) % 8]; for (int h = 0; h < 2; h++) { s = s * 1664525u + 1013904223u; float w = (s >> 8) / 8388608.f - 1; p[h] += .15f * (w - p[h]); in[2 * i + h] = a * (.35f * w + 1.2f * p[h] + .3f * sinf(2 * M_PI * (h ? 262 : 330) * T)) * .7f; if (in[2 * i + h] > 1) in[2 * i + h] = 1; if (in[2 * i + h] < -1) in[2 * i + h] = -1; } }
        if (bits == 16) { for (int i = 0; i < 2 * m; i++) i16[i] = lrintf(in[i] * 32767); exe(o, i16.data(), i16.data(), m, -10); for (int i = 0; i < 2 * m; i++) in[i] = i16[i] / 32768.f; } else exe(o, in.data(), in.data(), m, -10);
        fwrite(in.data(), 8, m, f); n += m; }
    fclose(f); puts("ok");
}
