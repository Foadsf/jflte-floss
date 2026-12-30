// SPDX-License-Identifier: Apache-2.0
// playrec OUT.raw: plays 4 s of quiet pink-like noise plus tones through the media path and records the microphone
#include <aaudio/AAudio.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
static AAudioStream *open_(aaudio_direction_t d, int ch) { AAudioStreamBuilder *b; AAudio_createStreamBuilder(&b); AAudioStreamBuilder_setDirection(b, d); AAudioStreamBuilder_setSampleRate(b, 48000); AAudioStreamBuilder_setChannelCount(b, ch); AAudioStreamBuilder_setFormat(b, AAUDIO_FORMAT_PCM_I16); if (d == AAUDIO_DIRECTION_INPUT) AAudioStreamBuilder_setInputPreset(b, AAUDIO_INPUT_PRESET_UNPROCESSED); else AAudioStreamBuilder_setUsage(b, AAUDIO_USAGE_MEDIA); AAudioStream *s = 0; aaudio_result_t r = AAudioStreamBuilder_openStream(b, &s); if (r) { printf("open %d: %s\n", d, AAudio_convertResultToText(r)); return 0; } return s; }
int main(int c, char **v) {
    AAudioStream *o = open_(AAUDIO_DIRECTION_OUTPUT, 2), *i = open_(AAUDIO_DIRECTION_INPUT, 1); if (!o) return 1; AAudioStream_requestStart(o); if (i) AAudioStream_requestStart(i);
    FILE *f = fopen(v[1], "wb"); static int16_t b[960], r[480]; uint32_t s = 5; float p = 0; long got = 0;
    for (int k = 0; k < 450; k++) { for (int n = 0; n < 480; n++) { s = s * 1664525u + 1013904223u; float w = (s >> 8) / 8388608.f - 1; p += .1f * (w - p); b[2 * n] = b[2 * n + 1] = k < 400 ? 32767 * .25f * (.3f * w + 1.5f * p) : 0; } AAudioStream_write(o, b, 480, 1000000000); if (i) { int m; while ((m = AAudioStream_read(i, r, 480, 0)) > 0) { fwrite(r, 2, m, f); got += m; } } }
    printf("played, session %d device %d, recorded %ld samples, underruns %d\n", AAudioStream_getSessionId(o), AAudioStream_getDeviceId(o), got, AAudioStream_getXRunCount(o)); fclose(f); AAudioStream_close(o); if (i) AAudioStream_close(i); return 0;
}
