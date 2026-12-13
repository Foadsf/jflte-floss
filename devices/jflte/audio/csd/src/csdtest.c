/*
 * csdtest: load libcsd-client.so the way the audio HAL does (dlopen/dlsym) and
 * exercise it. Usage (root):
 *   csdtest [lib] probe                 init, wait for the CSD handles, deinit
 *   csdtest [lib] loopback RX TX SECS   modem AFE loopback (mic -> earpiece)
 *   csdtest [lib] voice RX TX SECS      full call sequence without a network call
 * SPDX-License-Identifier: GPL-2.0-only
 */
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    const char *lib = "libcsd-client.so";
    if (argc > 1 && strchr(argv[1], '/')) { lib = argv[1]; argv++; argc--; }
    if (argc < 2) { fprintf(stderr, "usage: csdtest [lib] probe|loopback RX TX SECS|voice RX TX SECS\n"); return 2; }
    void *h = dlopen(lib, RTLD_NOW);
    if (!h) { printf("dlopen: %s\n", dlerror()); return 1; }
#define SYM(t, n) __typeof__(t) n = (__typeof__(t))dlsym(h, #n); if (!n) { printf("missing %s\n", #n); return 1; }
    SYM(int (*)(void), csd_client_init) SYM(int (*)(void), csd_client_deinit)
    SYM(int (*)(void), csd_client_floss_state)
    SYM(int (*)(int, int, unsigned), csd_client_enable_device) SYM(int (*)(void), csd_client_disable_device)
    SYM(int (*)(void), csd_client_start_voice_og) SYM(int (*)(void), csd_client_stop_voice_og)
    SYM(int (*)(int), csd_client_volume) SYM(int (*)(int), csd_client_mic_mute)
    SYM(int (*)(int, int), csd_client_pcm_loopback_start) SYM(int (*)(void), csd_client_pcm_loopback_stop)
    int r = csd_client_init(), s = 0;
    printf("init %d\n", r);
    for (int i = 0; i < 100 && (s = csd_client_floss_state()) != 1; i++) usleep(100000);
    printf("state %d (%s)\n", s, s == 1 ? "CSD handles open" : "not ready");
    int rc = s == 1 ? 0 : 1;
    if (s == 1 && argc >= 5) {
        int rx = atoi(argv[2]), tx = atoi(argv[3]), secs = atoi(argv[4]);
        if (!strcmp(argv[1], "loopback")) {
            r = csd_client_pcm_loopback_start(rx, tx); printf("loopback_start %d\n", r);
            if (!r) { sleep(secs); r = csd_client_pcm_loopback_stop(); printf("loopback_stop %d\n", r); }
            rc = r != 0;
        } else if (!strcmp(argv[1], "voice")) {
            printf("enable_device %d\n", csd_client_enable_device(rx, tx, 0x10));
            printf("volume %d\n", csd_client_volume(80));
            r = csd_client_start_voice_og(); printf("start_voice %d state %d\n", r, csd_client_floss_state());
            if (!r) {
                sleep(secs / 2);
                printf("mic_mute 1: %d, 0: %d\n", csd_client_mic_mute(1), csd_client_mic_mute(0));
                printf("disable_device %d state %d\n", csd_client_disable_device(), csd_client_floss_state());
                printf("enable_device %d state %d\n", csd_client_enable_device(rx, tx, 0x10), csd_client_floss_state());
                sleep(secs - secs / 2);
                r = csd_client_stop_voice_og(); printf("stop_voice %d state %d\n", r, csd_client_floss_state());
            }
            rc = r != 0;
        }
    }
    printf("deinit %d\n", csd_client_deinit());
    printf("RESULT %s\n", rc ? "FAIL" : "PASS");
    return rc;
}
