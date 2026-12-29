// SPDX-License-Identifier: Apache-2.0
/* Does the failure count survive a reboot?
 *   test_reboot before LIB UID FILE   enrol, fail 4 times, keep the handle
 *   (reboot)
 *   test_reboot after LIB UID FILE    fail once more: a wait must be asked for
 * While the phone is up the TA counts in its own memory, so only a reboot
 * shows whether the module stored the TA's record in EFS. */
#include <dlfcn.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <hardware/gatekeeper.h>

static int fail_once(gatekeeper_device_t *d, uint32_t uid, const uint8_t *h, uint32_t n) {
    uint8_t *t = NULL; uint32_t tl = 0; bool re = false;
    return d->verify(d, uid, 1, h, n, (const uint8_t *)"wrong-pass", 10, &t, &tl, &re);
}
int main(int c, char **v) {
    if (c != 5) return 1;
    void *so = dlopen(v[2], RTLD_NOW);
    struct gatekeeper_module *m = so ? dlsym(so, "HMI") : NULL;
    gatekeeper_device_t *d = NULL;
    if (!m || m->common.methods->open(&m->common, "gatekeeper", (hw_device_t **)&d)) return 2;
    uint32_t uid = strtoul(v[3], NULL, 16), n = 0;
    uint8_t buf[64], *h = NULL;
    if (!strcmp(v[1], "before")) {
        int r = d->enroll(d, uid, NULL, 0, NULL, 0, (const uint8_t *)"correct-1", 9, &h, &n);
        FILE *f = fopen(v[4], "wb");
        if (r || !f || n > sizeof buf || fwrite(h, 1, n, f) != n) return 3;
        fclose(f);
        printf("%x:", uid);
        for (int i = 0; i < 4; i++) printf(" %d", fail_once(d, uid, h, n));
        puts("");
        return 0;
    }
    FILE *f = fopen(v[4], "rb");
    if (!f || (n = fread(buf, 1, sizeof buf, f)) == 0) return 3;
    fclose(f);
    int r = fail_once(d, uid, buf, n);
    printf("%x: 5th failure after reboot returns %d\n", uid, r);
    unlink(v[4]);
    for (int i = 0; i < 2; i++) {
        char p[80];
        snprintf(p, sizeof p, "/efs/TEE/gk_context_%s%x", i ? "sub_" : "", uid);
        unlink(p);
    }
    return r > 0 ? 0 : 4;
}
