/*
 * aptxbtenc.c - FLOSS libaptX_encoder.so for Android's Bluetooth stack.
 *
 * Exposes the three symbols system/bt (stack/a2dp/a2dp_vendor_aptx_encoder.cc,
 * LineageOS 18.1) resolves with dlsym():
 *   int SizeofAptxbtenc(void);
 *   int aptxbtenc_init(void *state, short endian);
 *   int aptxbtenc_encodestereo(void *state, void *pcmL, void *pcmR, void *buffer);
 * Caller contract (from that file): state is a caller-allocated buffer of
 * SizeofAptxbtenc() bytes, released with osi_free() and never finalised;
 * pcmL/pcmR point to uint32_t[4], each holding a 16-bit PCM sample
 * zero-extended ("(uint16_t)*data16_in"); buffer is uint16_t[2] receiving the
 * left and right aptX codewords, which the caller serialises big-endian.
 *
 * The codec is libopenaptx (openaptx.c, GPL-3.0-or-later, Aurelien Jacobs and
 * Pali Rohar), compiled into this file so the codec context can live inside the
 * caller's state buffer (no allocation the caller would leak).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include <stdint.h>
#include <string.h>

#include "openaptx.c"

#define EXPORT __attribute__((visibility("default")))

EXPORT int SizeofAptxbtenc(void)
{
    return (int)sizeof(struct aptx_context);
}

EXPORT int aptxbtenc_init(void *state, short endian)
{
    struct aptx_context *ctx = (struct aptx_context *)state;

    (void)endian; /* system/bt always passes 0; byte order is set by the caller */
    if (!ctx)
        return 1;
    memset(ctx, 0, sizeof(*ctx));
    ctx->hd = 0; /* aptX classic */
    aptx_reset(ctx);
    return 0;
}

EXPORT int aptxbtenc_encodestereo(void *state, void *pcmL, void *pcmR, void *buffer)
{
    struct aptx_context *ctx = (struct aptx_context *)state;
    const uint32_t *l = (const uint32_t *)pcmL;
    const uint32_t *r = (const uint32_t *)pcmR;
    uint16_t *out = (uint16_t *)buffer;
    int32_t samples[NB_CHANNELS][4];
    uint8_t enc[4];
    int i;

    if (!ctx || !l || !r || !out)
        return 1;
    for (i = 0; i < 4; i++) {
        /* 16-bit signed PCM -> 24-bit signed, the codec's native width */
        samples[0][i] = (int32_t)(int16_t)(l[i] & 0xffff) * 256;
        samples[1][i] = (int32_t)(int16_t)(r[i] & 0xffff) * 256;
    }
    aptx_encode_samples(ctx, samples, enc);
    out[0] = (uint16_t)((enc[0] << 8) | enc[1]);
    out[1] = (uint16_t)((enc[2] << 8) | enc[3]);
    return 0;
}
