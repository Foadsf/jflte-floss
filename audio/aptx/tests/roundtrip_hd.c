/*
 * roundtrip_hd.c - exercise a libaptXHD_encoder.so through the system/bt ABI.
 * Packs PCM and serialises codewords exactly as
 * stack/a2dp/a2dp_vendor_aptx_hd_encoder.cc does, then decodes with the
 * libopenaptx HD decoder and reports per-channel SNR after lag alignment.
 * Usage: roundtrip_hd <libaptXHD_encoder.so>
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include <dlfcn.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include "openaptx.h"

typedef int (*init_fn)(void *, short);
typedef int (*enc_fn)(void *, void *, void *, void *);
typedef int (*sz_fn)(void);

#define N 48000

static int32_t in[N][2];
static unsigned char pcm_in[N * 6];
static unsigned char bits[N * 2];
static unsigned char pcm24[N * 6];

int main(int argc, char **argv)
{
    void *h = dlopen(argc > 1 ? argv[1] : "libaptXHD_encoder.so", RTLD_NOW);
    if (!h) { printf("dlopen: %s\n", dlerror()); return 2; }
    init_fn ini = (init_fn)dlsym(h, "aptxhdbtenc_init");
    enc_fn enc = (enc_fn)dlsym(h, "aptxhdbtenc_encodestereo");
    sz_fn sz = (sz_fn)dlsym(h, "SizeofAptxhdbtenc");
    if (!ini || !enc || !sz) { printf("dlsym missing\n"); return 2; }

    void *st = calloc(1, (size_t)sz());
    ini(st, 0);
    for (int i = 0; i < N; i++) {
        double t = i / 48000.0, T = N / 48000.0;
        in[i][0] = (int32_t)(3000000 * sin(2 * M_PI * 1000 * t));
        in[i][1] = (int32_t)(2000000 * sin(2 * M_PI * (200 * t + (15000 - 200) * t * t / (2 * T))));
        for (int ch = 0; ch < 2; ch++) {
            unsigned char *p = pcm_in + i * 6 + ch * 3; /* packed S24_LE, as system/bt reads it */
            p[0] = in[i][ch] & 0xff; p[1] = (in[i][ch] >> 8) & 0xff; p[2] = (in[i][ch] >> 16) & 0xff;
        }
    }
    size_t nb = 0;
    const uint8_t *p = pcm_in;
    for (int i = 0; i + 4 <= N; i += 4) {
        uint32_t pcmL[4], pcmR[4], encoded_sample[2];
        for (int k = 0; k < 4; k++) { /* same expressions as the caller */
            pcmL[k] = ((p[0] << 0) | (p[1] << 8) | (((int8_t)p[2]) << 16)); p += 3;
            pcmR[k] = ((p[0] << 0) | (p[1] << 8) | (((int8_t)p[2]) << 16)); p += 3;
        }
        enc(st, pcmL, pcmR, encoded_sample);
        uint8_t *e = (uint8_t *)&encoded_sample[0];
        bits[nb++] = e[2]; bits[nb++] = e[1]; bits[nb++] = e[0];
        bits[nb++] = e[6]; bits[nb++] = e[5]; bits[nb++] = e[4];
    }
    struct aptx_context *d = aptx_init(1);
    size_t w = 0;
    size_t consumed = aptx_decode(d, bits, nb, pcm24, sizeof pcm24, &w); /* stops early on a sync/parity error */
    size_t ns = w / 6;
    double best[2] = {-1e9, -1e9};
    int bestlag[2] = {0, 0};
    for (int ch = 0; ch < 2; ch++) {
        for (int lag = -200; lag <= 200; lag++) {
            double s = 0, e2 = 0;
            for (size_t i = 1000; i + 1000 < ns; i++) {
                long j = (long)i + lag;
                if (j < 0 || j >= N) continue;
                const unsigned char *q = pcm24 + i * 6 + ch * 3;
                int32_t v = (int32_t)(q[0] | q[1] << 8 | (uint32_t)(int8_t)q[2] << 16);
                double ref = in[j][ch];
                s += ref * ref;
                e2 += (ref - v) * (ref - v);
            }
            double snr = 10 * log10(s / (e2 + 1e-9));
            if (snr > best[ch]) { best[ch] = snr; bestlag[ch] = lag; }
        }
    }
    printf("state=%d bytes_out=%zu decoded=%zu consumed=%zu snrL=%.1fdB(lag %d) snrR=%.1fdB(lag %d)\n",
           sz(), nb, ns, consumed, best[0], bestlag[0], best[1], bestlag[1]);
    return 0;
}
