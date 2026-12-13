/*
 * qmiprobe.c - R0: prove the FLOSS QMI client reaches the MDM9215 services
 * over /dev/hsicctlN without qmuxd. Prints facts only (no identifiers: the
 * IMEI is reported by length and Luhn check).
 * Usage (root, stock qmuxd/rild/netmgrd stopped): qmiprobe [/dev/hsicctlN] [-t]
 * SPDX-License-Identifier: GPL-2.0-only
 */
#include "fqmi.h"
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <stdlib.h>
#include <unistd.h>

static const char *svcname(int s)
{
    switch (s) { case 0: return "CTL"; case 1: return "WDS"; case 2: return "DMS"; case 3: return "NAS"; case 4: return "QOS";
    case 5: return "WMS"; case 6: return "PDS"; case 7: return "AUTH"; case 9: return "VOICE"; case 0x0a: return "CAT2";
    case 0x0b: return "UIM"; case 0x0c: return "PBM"; case 0x10: return "LOC"; case 0x11: return "SAR"; case 0x1a: return "WDA";
    case 0xe0: return "CAT"; case 0xe1: return "RMS"; case 0xe2: return "OMA"; default: return "?"; }
}

static int luhn_ok(const char *s, int n)
{
    int sum = 0;
    for (int i = 0; i < n; i++) { int d = s[n - 1 - i] - '0'; if (d < 0 || d > 9) return 0; if (i & 1) { d *= 2; if (d > 9) d -= 9; } sum += d; }
    return sum % 10 == 0;
}

static void ind(void *ctx, const struct fqmi_msg *m)
{
    if (m && m->svc == QMI_LOC && m->id == 0x0036) {
        printf("  LOC predicted-orbits source indication:");
        for (int i = 0; i < m->len; i++) printf(i % 32 ? " %02x" : "\n   %02x", m->tlv[i]);
        printf("\n   text:");
        for (int i = 0; i < m->len; i++) putchar(m->tlv[i] >= 32 && m->tlv[i] < 127 ? m->tlv[i] : '.');
        printf("\n");
        return;
    }
    if (!m) return;
    printf("  indication svc %s cid %u id 0x%04x (%u TLV bytes)\n", svcname(m->svc), m->cid, m->id, m->len);
}

int main(int argc, char **argv)
{
    const char *port = argc > 1 && argv[1][0] == '/' ? argv[1] : "/dev/hsicctl0";
    int pn = 0;
    for (int i = 1; i + 1 < argc; i++) if (!strcmp(argv[i], "-p")) pn = atoi(argv[i + 1]);
    struct fqmi q; struct fqmi_msg req, rsp;
    int rc = fqmi_open_port(&q, port, pn, ind, NULL);
    if (rc) { printf("open %s: %s\n", port, strerror(-rc)); return 1; }
    for (int i = 1; i < argc; i++) if (!strcmp(argv[i], "-t")) q.trace = 1;
    printf("port %s (modem port %d)\n", port, pn);
    fqmi_init_msg(&req);
    rc = fqmi_request(&q, QMI_CTL, 0, 0x0027, &req, &rsp, 3000);
    printf("CTL sync: %d\n", rc);
    rc = fqmi_request(&q, QMI_CTL, 0, 0x0021, &req, &rsp, 3000);
    uint16_t l; const uint8_t *p = fqmi_get(&rsp, 0x01, &l);
    if (rc || !p) { printf("CTL get version info: rc %d\n", rc); fqmi_close(&q); return 1; }
    printf("services (%u):", p[0]);
    for (int i = 0; i < p[0] && 1 + i * 5 + 5 <= l; i++) { const uint8_t *s = p + 1 + i * 5; printf(" %s(%u)=%u.%u", svcname(s[0]), s[0], fqmi_le16(s + 1), fqmi_le16(s + 3)); }
    printf("\n");

    int dms = fqmi_alloc_cid(&q, QMI_DMS);
    printf("DMS cid %d\n", dms);
    if (dms > 0) {
        rc = fqmi_request(&q, QMI_DMS, dms, 0x0023, &req, &rsp, 3000);
        p = fqmi_get(&rsp, 0x01, &l); printf("DMS revision: rc %d %.*s\n", rc, p ? l : 0, p ? (const char *)p : "");
        rc = fqmi_request(&q, QMI_DMS, dms, 0x002D, &req, &rsp, 3000);
        uint8_t mode = 0xff; fqmi_get_u8(&rsp, 0x01, &mode); printf("DMS operating mode: rc %d mode %u (0 online, 1 low power, 5 offline)\n", rc, mode);
        rc = fqmi_request(&q, QMI_DMS, dms, 0x0025, &req, &rsp, 3000);
        p = fqmi_get(&rsp, 0x11, &l); printf("DMS IMEI: rc %d length %u luhn %s\n", rc, p ? l : 0, p && luhn_ok((const char *)p, l) ? "ok" : "bad");
        fqmi_release_cid(&q, QMI_DMS, dms);
    }
    int nas = fqmi_alloc_cid(&q, QMI_NAS);
    printf("NAS cid %d\n", nas);
    if (nas > 0) {
        rc = fqmi_request(&q, QMI_NAS, nas, 0x0024, &req, &rsp, 3000);
        p = fqmi_get(&rsp, 0x01, &l);
        if (p && l >= 5) printf("NAS serving system: rc %d reg %u (0 not, 1 reg, 2 searching, 3 denied) cs %u ps %u ran %u radio-ifs %u\n", rc, p[0], p[1], p[2], p[3], p[4]);
        else printf("NAS serving system: rc %d\n", rc);
        p = fqmi_get(&rsp, 0x12, &l);
        if (p && l >= 5) printf("NAS current PLMN: %u-%02u\n", fqmi_le16(p), fqmi_le16(p + 2));
        rc = fqmi_request(&q, QMI_NAS, nas, 0x0020, &req, &rsp, 3000);
        p = fqmi_get(&rsp, 0x01, &l); printf("NAS signal: rc %d %d dBm radio %u\n", rc, p && l >= 2 ? (int8_t)p[0] : 0, p && l >= 2 ? p[1] : 0);
        fqmi_release_cid(&q, QMI_NAS, nas);
    }
    int uim = fqmi_alloc_cid(&q, QMI_UIM);
    printf("UIM cid %d\n", uim);
    if (uim > 0) {
        rc = fqmi_request(&q, QMI_UIM, uim, 0x002F, &req, &rsp, 3000);
        p = fqmi_get(&rsp, 0x10, &l);
        /* TLV 0x10: 4 x u16 session indices, u8 cards, per card: state, upin state,
         * upin retries, upuk retries, error, app count, per app: type, state, perso
         * state, perso feature, perso retries, perso unblock retries, aid len, aid,
         * upin-replaces-pin1, pin1 state, pin1 retries, puk1 retries, pin2 x3 */
        if (p && l >= 15) {
            printf("UIM card status: rc %d cards %u card0 state %u (0 absent, 1 present, 2 error) upin %u error %u apps %u\n",
                   rc, p[8], p[9], p[10], p[13], p[14]);
            int o = 15;
            for (int a = 0; a < p[14] && o + 7 <= l; a++) {
                int al = p[o + 6];
                if (o + 7 + al + 7 > l) break;
                const uint8_t *z = p + o + 7 + al;
                printf("  app %d: type %u (1 SIM, 2 USIM) state %u (7 ready, 2 pin, 3 puk, 4 perso) perso %u pin1 %u retries %u\n",
                       a, p[o], p[o + 1], p[o + 2], z[1], z[2]);
                o += 7 + al + 7;
            }
        }
        else printf("UIM card status: rc %d (len %u)\n", rc, p ? l : 0);
        fqmi_release_cid(&q, QMI_UIM, uim);
    }
    for (int i = 1; i + 1 < argc; i++) if (!strcmp(argv[i], "-o")) {
        int dms = fqmi_alloc_cid(&q, QMI_DMS);
        fqmi_init_msg(&req); fqmi_put_u8(&req, 0x01, (uint8_t)atoi(argv[i + 1]));
        rc = fqmi_request(&q, QMI_DMS, dms, 0x002E, &req, &rsp, 10000);
        printf("DMS set operating mode %s: rc %d\n", argv[i + 1], rc);
        sleep(3);
        fqmi_init_msg(&req);
        rc = fqmi_request(&q, QMI_DMS, dms, 0x002D, &req, &rsp, 3000);
        uint8_t m = 255; fqmi_get_u8(&rsp, 0x01, &m);
        printf("DMS operating mode now: rc %d mode %u\n", rc, m);
        fqmi_release_cid(&q, QMI_DMS, dms);
    }
    for (int i = 1; i < argc; i++) if (!strcmp(argv[i], "-x")) {
        int loc = fqmi_alloc_cid(&q, QMI_LOC);
        rc = fqmi_request(&q, QMI_LOC, loc, 0x0036, &req, &rsp, 3000);
        printf("LOC get predicted orbits source: rc %d\n", rc);
        sleep(2);
        fqmi_release_cid(&q, QMI_LOC, loc);
    }
    for (int s = QMI_WDS; s <= QMI_WDA; s++) {
        if (s == QMI_DMS || s == QMI_NAS || s == QMI_UIM) continue;
        if (s != QMI_WDS && s != QMI_WMS && s != QMI_PDS && s != QMI_VOICE && s != QMI_PBM && s != QMI_LOC && s != QMI_WDA) continue;
        int c = fqmi_alloc_cid(&q, s);
        printf("%s cid %d\n", svcname(s), c);
        if (c > 0) fqmi_release_cid(&q, s, c);
    }
    fqmi_close(&q);
    return 0;
}
