/*
 * rawstat: capture SECS seconds from ALSA card 0 device 0 (MultiMedia1 <- SLIM_0_TX)
 * through the system libtinyalsa (dlopen) and print level statistics only; no
 * audio is kept. Sets "MultiMedia1 Mixer SLIM_0_TX" for the capture and restores it.
 * Usage (root): rawstat SECS
 * SPDX-License-Identifier: GPL-2.0-only
 */
#include <dlfcn.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct pcm_config { unsigned channels, rate, period_size, period_count; int format;
                    unsigned start_threshold, stop_threshold, silence_threshold, silence_size; int avail_min; };
int main(int argc, char **argv)
{
    int secs = argc > 1 ? atoi(argv[1]) : 4;
    void *h = dlopen("libtinyalsa.so", RTLD_NOW);
    if (!h) { printf("dlopen: %s\n", dlerror()); return 1; }
    void *(*mixer_open)(unsigned) = dlsym(h, "mixer_open");
    void (*mixer_close)(void *) = dlsym(h, "mixer_close");
    void *(*get_ctl)(void *, const char *) = dlsym(h, "mixer_get_ctl_by_name");
    int (*ctl_get)(void *, unsigned) = dlsym(h, "mixer_ctl_get_value");
    int (*ctl_set)(void *, unsigned, int) = dlsym(h, "mixer_ctl_set_value");
    void *(*pcm_open)(unsigned, unsigned, unsigned, struct pcm_config *) = dlsym(h, "pcm_open");
    int (*pcm_is_ready)(void *) = dlsym(h, "pcm_is_ready");
    const char *(*pcm_get_error)(void *) = dlsym(h, "pcm_get_error");
    int (*pcm_read)(void *, void *, unsigned) = dlsym(h, "pcm_read");
    int (*pcm_close)(void *) = dlsym(h, "pcm_close");
    void *mx = mixer_open(0), *ctl = mx ? get_ctl(mx, "MultiMedia1 Mixer SLIM_0_TX") : NULL;
    if (!ctl) { printf("no mixer ctl\n"); return 1; }
    int old = ctl_get(ctl, 0); ctl_set(ctl, 0, 1);
    struct pcm_config c = { 2, 48000, 960, 4, 0, 0, 0, 0, 0, 0 };
    void *p = pcm_open(0, 0, 0x10000000 /* PCM_IN */, &c);
    if (!p || !pcm_is_ready(p)) { printf("pcm_open: %s\n", p ? pcm_get_error(p) : "?"); ctl_set(ctl, 0, old); return 1; }
    int n = 48000 * secs, chunk = 960, got = 0, win = 24000;
    short *x = malloc(sizeof *x * 2 * n);
    while (got < n) { if (pcm_read(p, x + 2 * got, chunk * 4)) { printf("read: %s\n", pcm_get_error(p)); break; } got += chunk; }
    pcm_close(p); ctl_set(ctl, 0, old); mixer_close(mx);
    for (int ch = 0; ch < 2; ch++) {
        double tot = 0; printf("ch%d rms dBFS per 500 ms:", ch);
        for (int w = 0; w + win <= got; w += win) {
            double e = 0; for (int i = 0; i < win; i++) { double v = x[2 * (w + i) + ch]; e += v * v; }
            tot += e; printf(" %.1f", 10 * log10(e / win / 1073741824.0 + 1e-12));
        }
        printf(" | overall %.1f\n", 10 * log10(tot / (got ? got : 1) / 1073741824.0 + 1e-12));
    }
    free(x);
    return 0;
}
