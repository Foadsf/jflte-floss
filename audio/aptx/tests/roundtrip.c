/*
 * roundtrip.c - exercise a libaptX_encoder.so through the system/bt ABI.
 * Encodes a 2-channel test signal, decodes it with libopenaptx's decoder and
 * reports per-channel SNR after lag alignment, plus a checksum of the encoded
 * stream so two encoders can be compared bit for bit.
 * Usage: roundtrip <libaptX_encoder.so> [t|n (tone/chirp or noise)] [dump-file]
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include <dlfcn.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "openaptx.h"

typedef int (*init_fn)(void *, short);
typedef int (*enc_fn)(void *, void *, void *, void *);
typedef int (*sz_fn)(void);

#define N 48000

static int16_t in[N][2];
static unsigned char bits[N];
static unsigned char pcm24[N * 6];

int main(int argc, char **argv)
{
    void *h = dlopen(argc > 1 ? argv[1] : "libaptX_encoder.so", RTLD_NOW);
    if (!h) { printf("dlopen: %s\n", dlerror()); return 2; }
    init_fn ini = (init_fn)dlsym(h, "aptxbtenc_init");
    enc_fn enc = (enc_fn)dlsym(h, "aptxbtenc_encodestereo");
    sz_fn sz = (sz_fn)dlsym(h, "SizeofAptxbtenc");
    if (!ini || !enc || !sz) { printf("dlsym missing\n"); return 2; }

    void *st = calloc(1, (size_t)sz());
    ini(st, 0);
    int noise = argc > 2 && argv[2][0] == 'n';
    unsigned rng = 12345;
    for (int i = 0; i < N && noise; i++) {
        rng = rng * 1103515245u + 12345u; in[i][0] = (int16_t)(rng >> 16);
        rng = rng * 1103515245u + 12345u; in[i][1] = (int16_t)(rng >> 16);
        if (i % 997 == 0) { in[i][0] = -32768; in[i][1] = 32767; }
    }
    for (int i = 0; i < N && !noise; i++) {
        in[i][0] = (int16_t)(12000 * sin(2 * M_PI * 1000 * i / 44100.0));
        /* linear chirp 200 Hz -> 15 kHz: aperiodic, so the lag search is unambiguous */
        double t = i / 44100.0, T = N / 44100.0;
        in[i][1] = (int16_t)(8000 * sin(2 * M_PI * (200 * t + (15000 - 200) * t * t / (2 * T))));
    }
    size_t nb = 0;
    for (int i = 0; i + 4 <= N; i += 4) {
        uint32_t L[4], R[4];
        uint16_t o[2];
        for (int k = 0; k < 4; k++) {
            L[k] = (uint16_t)in[i + k][0];
            R[k] = (uint16_t)in[i + k][1];
        }
        enc(st, L, R, o);
        bits[nb++] = o[0] >> 8; bits[nb++] = o[0] & 0xff;
        bits[nb++] = o[1] >> 8; bits[nb++] = o[1] & 0xff;
    }
    unsigned long csum = 0;
    for (size_t i = 0; i < nb; i++) csum = (csum * 31 + bits[i]) & 0xffffffffUL;

    if (argc > 3) { FILE *f = fopen(argv[3], "wb"); if (f) { fwrite(bits, 1, nb, f); fclose(f); } }
    struct aptx_context *d = aptx_init(0);
    size_t w = 0;
    aptx_decode(d, bits, nb, pcm24, sizeof pcm24, &w);
    size_t ns = w / 6;
    double best[2] = {-1e9, -1e9};
    int bestlag[2] = {0, 0};
    for (int ch = 0; ch < 2; ch++) {
        for (int lag = -200; lag <= 200; lag++) {
            double s = 0, e = 0;
            for (size_t i = 1000; i + 1000 < ns; i++) {
                long j = (long)i + lag;
                if (j < 0 || j >= N) continue;
                const unsigned char *p = pcm24 + i * 6 + ch * 3;
                int32_t v = (int32_t)(p[0] | p[1] << 8 | (uint32_t)(int8_t)p[2] << 16);
                double ref = in[j][ch], got = v / 256.0;
                s += ref * ref;
                e += (ref - got) * (ref - got);
            }
            double snr = 10 * log10(s / (e + 1e-9));
            if (snr > best[ch]) { best[ch] = snr; bestlag[ch] = lag; }
        }
    }
    printf("state=%d bytes_out=%zu decoded=%zu csum=%08lx snrL=%.1fdB(lag %d) snrR=%.1fdB(lag %d)\n",
           sz(), nb, ns, csum, best[0], bestlag[0], best[1], bestlag[1]);
    /* Pass/fail is a byte comparison of the dump against the stock encoder
       (see README); SNR is informational because aptX itself limits it. */
    return 0;
}
