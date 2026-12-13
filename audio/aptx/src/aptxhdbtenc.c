/*
 * aptxhdbtenc.c - FLOSS libaptXHD_encoder.so for Android's Bluetooth stack.
 *
 * Exposes the symbols system/bt (stack/a2dp/a2dp_vendor_aptx_hd_encoder.cc,
 * LineageOS 18.1) resolves with dlsym():
 *   int SizeofAptxhdbtenc(void);
 *   int aptxhdbtenc_init(void *state, short endian);
 *   int aptxhdbtenc_encodestereo(void *state, void *pcmL, void *pcmR, void *buffer);
 * Caller contract (from that file): pcmL/pcmR point to uint32_t[4], each a
 * 24-bit sample sign-extended to 32 bits; buffer is uint32_t[2] receiving the
 * left and right 24-bit aptX HD codewords, of which the caller transmits bytes
 * 2,1,0 (most significant first on little-endian ARM).
 *
 * Codec: libopenaptx (openaptx.c, GPL-3.0-or-later), aptX HD mode.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include <stdint.h>
#include <string.h>

#include "openaptx.c"

#define EXPORT __attribute__((visibility("default")))

EXPORT int SizeofAptxhdbtenc(void)
{
    return (int)sizeof(struct aptx_context);
}

EXPORT int aptxhdbtenc_init(void *state, short endian)
{
    struct aptx_context *ctx = (struct aptx_context *)state;

    (void)endian; /* system/bt always passes 0 */
    if (!ctx)
        return 1;
    memset(ctx, 0, sizeof(*ctx));
    ctx->hd = 1; /* aptX HD */
    aptx_reset(ctx);
    return 0;
}

EXPORT int aptxhdbtenc_encodestereo(void *state, void *pcmL, void *pcmR, void *buffer)
{
    struct aptx_context *ctx = (struct aptx_context *)state;
    const uint32_t *l = (const uint32_t *)pcmL;
    const uint32_t *r = (const uint32_t *)pcmR;
    uint32_t *out = (uint32_t *)buffer;
    int32_t samples[NB_CHANNELS][4];
    uint8_t enc[6];
    int i;

    if (!ctx || !l || !r || !out)
        return 1;
    for (i = 0; i < 4; i++) {
        /* re-derive the 24-bit value so stray upper bits cannot leak in */
        samples[0][i] = (int32_t)(l[i] << 8) >> 8;
        samples[1][i] = (int32_t)(r[i] << 8) >> 8;
    }
    aptx_encode_samples(ctx, samples, enc);
    out[0] = ((uint32_t)enc[0] << 16) | ((uint32_t)enc[1] << 8) | enc[2];
    out[1] = ((uint32_t)enc[3] << 16) | ((uint32_t)enc[4] << 8) | enc[5];
    return 0;
}
