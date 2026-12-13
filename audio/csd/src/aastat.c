/*
 * aastat: record SECS seconds from the main mic through AAudio and print level
 * statistics only (no audio is kept): RMS dBFS per 500 ms, overall RMS, and the
 * dominant frequency of the loudest window.
 * Usage: aastat SECS
 * SPDX-License-Identifier: GPL-2.0-only
 */
#include <aaudio/AAudio.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

int main(int argc, char **argv)
{
    int secs = argc > 1 ? atoi(argv[1]) : 4, rate = 48000;
    AAudioStreamBuilder *b; AAudioStream *s;
    AAudio_createStreamBuilder(&b);
    AAudioStreamBuilder_setDirection(b, AAUDIO_DIRECTION_INPUT);
    AAudioStreamBuilder_setSampleRate(b, rate);
    AAudioStreamBuilder_setChannelCount(b, 1);
    AAudioStreamBuilder_setFormat(b, AAUDIO_FORMAT_PCM_I16);
    AAudioStreamBuilder_setInputPreset(b, AAUDIO_INPUT_PRESET_UNPROCESSED);
    int r = AAudioStreamBuilder_openStream(b, &s);
    if (r) { printf("open: %s\n", AAudio_convertResultToText(r)); return 1; }
    rate = AAudioStream_getSampleRate(s);
    int n = rate * secs, win = rate / 2, got = 0;
    short *x = malloc(sizeof *x * n);
    AAudioStream_requestStart(s);
    for (int idle = 0; got < n && idle < 5; ) {
        r = AAudioStream_read(s, x + got, n - got > 4800 ? 4800 : n - got, 1000000000LL);
        if (r < 0) { printf("read: %s\n", AAudio_convertResultToText(r)); return 1; }
        if (!r) idle++; else idle = 0;
        got += r;
    }
    if (got < n) { printf("stream stalled after %d samples\n", got); return 1; }
    AAudioStream_requestStop(s); AAudioStream_close(s);
    double tot = 0, best = -1; int bw = 0;
    printf("rms dBFS per 500 ms:");
    for (int w = 0; w + win <= n; w += win) {
        double e = 0; for (int i = 0; i < win; i++) e += (double)x[w + i] * x[w + i];
        tot += e; double db = 10 * log10(e / win / 32768.0 / 32768.0 + 1e-12);
        printf(" %.1f", db); if (e > best) { best = e; bw = w; }
    }
    printf("\noverall %.1f dBFS\n", 10 * log10(tot / n / 32768.0 / 32768.0 + 1e-12));
    int N = 2048; double pk = 0; int kb = 0;          /* DFT of the loudest window */
    for (int k = 4; k < N / 2; k++) {
        double re = 0, im = 0;
        for (int i = 0; i < N; i++) { double w = 0.5 - 0.5 * cos(2 * M_PI * i / N), a = 2 * M_PI * k * i / N; re += w * x[bw + i] * cos(a); im -= w * x[bw + i] * sin(a); }
        double p = re * re + im * im; if (p > pk) { pk = p; kb = k; }
    }
    printf("loudest window dominant %.0f Hz\n", (double)kb * rate / N);
    free(x);                                            /* samples discarded */
    return 0;
}
