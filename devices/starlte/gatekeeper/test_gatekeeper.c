// SPDX-License-Identifier: Apache-2.0
/* Cross-check two gatekeeper modules: test_gatekeeper A.so B.so
 * Uses a made-up user id and removes its records afterwards. */
#include <dlfcn.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <hardware/gatekeeper.h>
#include <hardware/hw_auth_token.h>

#define UID 0x7e57u
static int bad;
#define CHECK(c, ...) do { bool ok_ = (c); bad += !ok_; printf("%s  ", ok_ ? "ok  " : "FAIL"); printf(__VA_ARGS__); puts(""); } while (0)

static gatekeeper_device_t *load(const char *p) {
    void *h = dlopen(p, RTLD_NOW | RTLD_LOCAL);
    if (!h) { printf("%s\n", dlerror()); exit(2); }
    struct gatekeeper_module *m = dlsym(h, "HMI");
    gatekeeper_device_t *d = NULL;
    if (!m || m->common.methods->open(&m->common, "gatekeeper", (hw_device_t **)&d) || !d) exit(3);
    return d;
}
static int ver(gatekeeper_device_t *d, uint64_t ch, uint8_t *h, uint32_t n, const char *pw, hw_auth_token_t *tok) {
    uint8_t *t = NULL; uint32_t tl = 0; bool re = false;
    int r = d->verify(d, UID, ch, h, n, (const uint8_t *)pw, strlen(pw), &t, &tl, &re);
    if (tok) { memset(tok, 0, sizeof *tok); if (r == 0 && t && tl == sizeof *tok) memcpy(tok, t, tl); }
    return r;
}
int main(int c, char **v) {
    if (c != 3) return 1;
    gatekeeper_device_t *d[2] = {load(v[1]), load(v[2])};
    const char *n[2] = {"A", "B"};
    for (int i = 0; i < 2; i++) {
        uint8_t *h = NULL, *h2 = NULL; uint32_t l = 0, l2 = 0;
        int r = d[i]->enroll(d[i], UID, NULL, 0, NULL, 0, (const uint8_t *)"correct-1", 9, &h, &l);
        CHECK(r == 0 && h && l == 58, "%s enrolls (ret %d, handle %u bytes)", n[i], r, l);
        if (r) continue;
        uint64_t sid = 0, aid[2] = {0};
        for (int j = 0; j < 2; j++) {
            hw_auth_token_t t;
            uint64_t ch = 0x1122334455667700ull + j;
            r = ver(d[j], ch, h, l, "correct-1", &t);
            uint8_t z[32] = {0};
            CHECK(r == 0 && t.version == 0 && t.challenge == ch && memcmp(t.hmac, z, 32), "%s handle, %s verifies: ret %d, token carries the challenge and a MAC", n[i], n[j], r);
            if (j == 0) sid = t.user_id;
            CHECK(t.user_id == sid && sid, "same secure user id %016llx", (unsigned long long)t.user_id);
            aid[j] = t.authenticator_id;
            r = ver(d[j], ch, h, l, "wrong-pass", &t);
            CHECK(r != 0, "%s handle, %s refuses a wrong password (ret %d)", n[i], n[j], r);
        }
        CHECK(aid[0] == aid[1], "same authenticator id");
        uint8_t save = h[20]; h[20] ^= 1;
        CHECK(ver(d[1 - i], 1, h, l, "correct-1", NULL) != 0, "%s refuses a damaged handle", n[1 - i]);
        h[20] = save;
        /* trusted re-enrolment by the other module keeps the user id */
        r = d[1 - i]->enroll(d[1 - i], UID, h, l, (const uint8_t *)"correct-1", 9, (const uint8_t *)"second-22", 9, &h2, &l2);
        CHECK(r == 0 && h2, "%s re-enrolls from %s's handle (ret %d)", n[1 - i], n[i], r);
        if (r == 0) {
            hw_auth_token_t t;
            r = ver(d[i], 7, h2, l2, "second-22", &t);
            CHECK(r == 0 && t.user_id == sid, "%s verifies the new password, user id kept (ret %d)", n[i], r);
        }
        r = d[i]->enroll(d[i], UID, h2, l2, (const uint8_t *)"not-this", 8, (const uint8_t *)"third-333", 9, &h2, &l2);
        CHECK(r != 0, "%s refuses re-enrolment with a wrong old password (ret %d)", n[i], r);
    }
    /* Throttling. The TA counts failures and reports the wait; it does not
     * enforce it (Android's framework does), so a right password is accepted
     * during the wait. Both modules must give the same answers. This does not
     * test the EFS record: see test_reboot.c. */
    static const char *const seq[] = {"wrong-pass", "wrong-pass", "wrong-pass", "wrong-pass", "wrong-pass",
                                      "wrong-pass", "correct-1", "wrong-pass", "correct-1"};
    enum { N = sizeof seq / sizeof *seq };
    int got[4][N]; /* A alone, B alone, A then B, B then A */
    for (int i = 0; i < 4; i++) {
        uint8_t *h = NULL; uint32_t l = 0;
        int e = d[i & 1]->enroll(d[i & 1], UID, NULL, 0, NULL, 0, (const uint8_t *)"correct-1", 9, &h, &l);
        CHECK(e == 0, "enrolment for failure run %d", i);
        for (int k = 0; k < N; k++)
            got[i][k] = e ? -99 : ver(d[i < 2 ? i : ((k >= 3) ^ (i & 1))], 1, h, l, seq[k], NULL);
        printf("      run %d:", i);
        for (int k = 0; k < N; k++) printf(" %d", got[i][k]);
        puts("");
    }
    CHECK(got[0][4] > 0 && got[0][3] == -1, "A asks for a wait of %d ms at the 5th failure", got[0][4]);
    for (int i = 1; i < 4; i++) CHECK(!memcmp(got[0], got[i], sizeof got[0]), "failure run %d answers as A alone", i);
    char p[80];
    const char *k[2] = {"", "sub_"};
    for (int i = 0; i < 2; i++) { snprintf(p, sizeof p, "/efs/TEE/gk_context_%s%x", k[i], UID); unlink(p); }
    printf("%d failed\n", bad);
    return bad != 0;
}
