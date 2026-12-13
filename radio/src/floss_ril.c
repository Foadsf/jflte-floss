/*
 * floss_ril.c - FLOSS vendor RIL for the GT-I9505 (APQ8064 + MDM9215 over HSIC).
 *
 * Replaces the proprietary libril-qc-qmi-1.so. Loaded by the LineageOS rild
 * (rild.libpath) through RIL_Init; talks QMI to the modem through the FLOSS
 * qmuxd (fqmuxd) socket /dev/socket/qmux_radio, using fqmi.c.
 *
 * Sources: QMI message layouts from libqmi's data JSON files (LGPL data files,
 * used as protocol documentation), RIL interface from LineageOS
 * hardware/ril include/telephony/ril.h (Apache-2.0), SIM file formats from
 * 3GPP TS 31.102 / 51.011, SMS PDUs from 3GPP TS 23.040. No vendor code.
 *
 * Control services (DMS, NAS, UIM, VOICE, WMS) use modem port 0 (hsicctl0);
 * data call N uses port N (hsicctlN) and its network interface rmnet_usbN.
 * SPDX-License-Identifier: GPL-2.0-only
 */
#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <android/log.h>
#include <sys/system_properties.h>
#define RIL_SHLIB 1
#include <telephony/ril.h>
#include "fqmi.h"

#define TAG "floss_ril"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, TAG, __VA_ARGS__)
#define LOGW(...) __android_log_print(ANDROID_LOG_WARN, TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, TAG, __VA_ARGS__)

#define SOCK "/dev/socket/qmux_radio/qmux_connect_socket"
#define NDATA 3                         /* rmnet_usb0..2 / hsicctl0..2 */
#define T_SHORT 5000
#define T_LONG 30000

static const struct RIL_Env *env;
#define COMPLETE(t, e, r, l) env->OnRequestComplete(t, e, r, l)
#define UNSOL(id, d, l) env->OnUnsolicitedResponse(id, d, l)

/* ------------------------------------------------------------------ state */
static struct {
    pthread_mutex_t lock;
    struct fqmi q;                      /* port 0: control services */
    int up, relink;
    int dms, nas, uim, voice, wms;      /* client ids */
    int mode;                           /* DMS operating mode, -1 unknown */
    /* NAS serving system */
    int reg, cs, ps, roaming, radio_if, lac, cellid, psc, tac, mcc, mnc, mnc3, data_cap;
    char plmn_desc[64];
    int reject_cause;
    /* signal */
    int gw_rssi, lte_rssi, lte_rsrq, lte_rsrp, lte_snr;
    /* SMS */
    uint32_t sms_txn; int sms_txn_valid;
    /* calls */
    int last_fail_cause;
    int clir;
    /* SIM */
    int pin1_state, sim_ready;
    /* network scan RAT memory: plmn -> radio interface */
    int scan_mcc[32], scan_mnc[32], scan_rat[32], nscan;
} s = { .lock = PTHREAD_MUTEX_INITIALIZER, .mode = -1 };

struct dcall {
    int active, port, handle, cid;
    struct fqmi q; int q_open, wds;
    char ifname[16], type[8], addr[64], dns[96], gw[48];
    int mtu;
};
static struct dcall dc[NDATA];
static pthread_mutex_t dc_lock = PTHREAD_MUTEX_INITIALIZER;

static void on_ind(void *ctx, const struct fqmi_msg *m);

/* ---------------------------------------------------------------- helpers */
static int req(int svc, int cid, uint16_t id, const struct fqmi_msg *in, struct fqmi_msg *out, int tmo)
{
    if (out) fqmi_init_msg(out);
    if (!s.up || cid <= 0) return -ENOTCONN;
    int rc = fqmi_request(&s.q, svc, cid, id, in, out, tmo);
    if (rc && rc != 80) LOGW("QMI svc %d msg 0x%04x: %d", svc, id, rc);   /* 80: SIM file not found, routine */
    if (rc == 7) { LOGW("modem dropped our client ids: re-linking"); s.relink = 1; }   /* invalid client id */
    return rc;
}

static int req0(int svc, int cid, uint16_t id, struct fqmi_msg *out, int tmo)
{
    struct fqmi_msg in; fqmi_init_msg(&in);
    return req(svc, cid, id, &in, out, tmo);
}

static RIL_Errno qerr(int rc)
{
    if (!rc) return RIL_E_SUCCESS;
    if (rc < 0) return rc == -ENOTCONN ? RIL_E_RADIO_NOT_AVAILABLE : RIL_E_MODEM_ERR;
    switch (rc) {
    case 0x0C: return RIL_E_PASSWORD_INCORRECT;      /* incorrect PIN */
    case 0x0D: return RIL_E_SIM_PUK2;                /* PIN blocked */
    case 0x0E: return RIL_E_SIM_PUK2;                /* PIN permanently blocked */
    case 0x10: return RIL_E_SIM_ABSENT;              /* SIM not initialized */
    case 0x24: return RIL_E_NO_NETWORK_FOUND;
    case 0x47: return RIL_E_REQUEST_NOT_SUPPORTED;   /* not supported */
    case 0x5E: return RIL_E_REQUEST_NOT_SUPPORTED;   /* invalid message id */
    default: return RIL_E_GENERIC_FAILURE;
    }
}

static int hexval(int c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int hex2bin(const char *h, uint8_t *out, int max)
{
    int n = 0;
    if (!h) return 0;
    while (h[0] && h[1] && n < max) {
        int a = hexval(h[0]), b = hexval(h[1]);
        if (a < 0 || b < 0) return -1;
        out[n++] = (uint8_t)(a << 4 | b); h += 2;
    }
    return n;
}

static char *bin2hex(const uint8_t *p, int n)
{
    static const char d[] = "0123456789ABCDEF";
    char *r = malloc(n * 2 + 1);
    if (!r) return NULL;
    for (int i = 0; i < n; i++) { r[2 * i] = d[p[i] >> 4]; r[2 * i + 1] = d[p[i] & 15]; }
    r[n * 2] = 0;
    return r;
}

static int rssi_to_asu(int dbm)
{
    if (dbm >= 0 || dbm < -125) return 99;
    int a = (dbm + 113) / 2;
    return a < 0 ? 0 : a > 31 ? 31 : a;
}

/* ------------------------------------------------------- link management */
static int alloc(int svc)
{
    int c = fqmi_alloc_cid(&s.q, svc);
    if (c < 0) LOGW("alloc cid for service %d: %d", svc, c);
    return c;
}

static void register_indications(void)
{
    struct fqmi_msg in, out;
    /* DMS: operating mode changes */
    fqmi_init_msg(&in); fqmi_put_u8(&in, 0x14, 1);
    req(QMI_DMS, s.dms, 0x0001, &in, &out, T_SHORT);
    /* NAS: serving system (legacy 0x24 indication) + signal info */
    fqmi_init_msg(&in);
    fqmi_put_u8(&in, 0x13, 1);            /* serving system events */
    fqmi_put_u8(&in, 0x19, 1);            /* signal info */
    req(QMI_NAS, s.nas, 0x0003, &in, &out, T_SHORT);
    /* signal report thresholds (dBm) */
    fqmi_init_msg(&in);
    int8_t th[] = { -113, -105, -97, -89, -81, -73, -65 };
    uint8_t b[1 + sizeof th]; b[0] = sizeof th; memcpy(b + 1, th, sizeof th);
    fqmi_put(&in, 0x10, b, sizeof b);
    req(QMI_NAS, s.nas, 0x0050, &in, &out, T_SHORT);
    /* UIM card status events (bit 0) */
    fqmi_init_msg(&in); fqmi_put_u32(&in, 0x01, 1);
    req(QMI_UIM, s.uim, 0x002E, &in, &out, T_SHORT);
    /* VOICE: call notifications, USSD, supplementary service */
    fqmi_init_msg(&in);
    fqmi_put_u8(&in, 0x10, 1);            /* DTMF */
    fqmi_put_u8(&in, 0x12, 1);            /* sups notifications */
    fqmi_put_u8(&in, 0x13, 1);            /* call notifications */
    fqmi_put_u8(&in, 0x16, 1);            /* USSD */
    req(QMI_VOICE, s.voice, 0x0003, &in, &out, T_SHORT);
    /* WMS: new MT message indicator, and route all point-to-point classes to us (transfer only) */
    fqmi_init_msg(&in); fqmi_put_u8(&in, 0x10, 1);
    req(QMI_WMS, s.wms, 0x0001, &in, &out, T_SHORT);
    fqmi_init_msg(&in);
    uint8_t routes[2 + 5 * 4]; routes[0] = 5; routes[1] = 0;
    for (int c = 0; c < 5; c++) {          /* class 0..3 and none(4) */
        routes[2 + c * 4 + 0] = 0;          /* point-to-point */
        routes[2 + c * 4 + 1] = (uint8_t)c;
        routes[2 + c * 4 + 2] = 0xFF;       /* storage: none */
        routes[2 + c * 4 + 3] = 2;          /* transfer only: we ack */
    }
    fqmi_put(&in, 0x01, routes, sizeof routes);
    fqmi_put_u8(&in, 0x10, 1);            /* transfer status reports too */
    req(QMI_WMS, s.wms, 0x0032, &in, &out, T_SHORT);
}

static void query_mode(void)
{
    struct fqmi_msg out; uint8_t m;
    if (!req0(QMI_DMS, s.dms, 0x002D, &out, T_SHORT) && !fqmi_get_u8(&out, 0x01, &m)) s.mode = m;
}

static int link_up(void)
{
    int rc = fqmi_open_port(&s.q, SOCK, 0, on_ind, NULL);
    if (rc) return rc;
    s.dms = alloc(QMI_DMS); s.nas = alloc(QMI_NAS); s.uim = alloc(QMI_UIM);
    s.voice = alloc(QMI_VOICE); s.wms = alloc(QMI_WMS);
    if (s.dms <= 0 || s.nas <= 0 || s.uim <= 0) {
        LOGE("could not get DMS/NAS/UIM clients");
        fqmi_close(&s.q);
        return -EIO;
    }
    s.up = 1;                           /* only now: requests need the client ids */
    register_indications();
    query_mode();
    LOGI("QMI link up: dms %d nas %d uim %d voice %d wms %d, operating mode %d",
         s.dms, s.nas, s.uim, s.voice, s.wms, s.mode);
    return 0;
}

static void *link_thread(void *arg)
{
    (void)arg;
    for (;;) {
        if (!s.up) {
            if (!link_up()) {
                UNSOL(RIL_UNSOL_RESPONSE_RADIO_STATE_CHANGED, NULL, 0);
                UNSOL(RIL_UNSOL_RESPONSE_SIM_STATUS_CHANGED, NULL, 0);
                UNSOL(RIL_UNSOL_RESPONSE_VOICE_NETWORK_STATE_CHANGED, NULL, 0);
            }
        } else if (s.q.dead || s.relink) {
            LOGW("QMI link lost");
            s.up = 0; s.relink = 0;
            fqmi_close(&s.q);
            s.mode = -1;
            UNSOL(RIL_UNSOL_RESPONSE_RADIO_STATE_CHANGED, NULL, 0);
            continue;
        }
        sleep(2);
    }
    return NULL;
}

/* ------------------------------------------------------------ NAS state */
static void parse_serving(const struct fqmi_msg *m)
{
    uint16_t l; const uint8_t *p = fqmi_get(m, 0x01, &l);
    if (!p || l < 5) return;
    pthread_mutex_lock(&s.lock);
    s.reg = p[0]; s.cs = p[1]; s.ps = p[2];
    s.radio_if = p[4] ? (int8_t)p[5] : 0;
    for (int i = 0; i < p[4] && 5 + i < l; i++)    /* prefer LTE, then UMTS */
        if ((int8_t)p[5 + i] == 8 || ((int8_t)p[5 + i] == 5 && s.radio_if != 8)) s.radio_if = (int8_t)p[5 + i];
    uint8_t r;
    s.roaming = !fqmi_get_u8(m, 0x10, &r) ? r == 0 : 0;   /* 0 = roaming on */
    p = fqmi_get(m, 0x11, &l);
    s.data_cap = 0;
    for (int i = 0; p && i < p[0] && 1 + i < l; i++) if (p[1 + i] > s.data_cap) s.data_cap = p[1 + i];
    p = fqmi_get(m, 0x12, &l);
    if (p && l >= 5) {
        s.mcc = fqmi_le16(p); s.mnc = fqmi_le16(p + 2);
        int dl = p[4] < l - 5 ? p[4] : l - 5; if (dl > 63) dl = 63;
        memcpy(s.plmn_desc, p + 5, dl); s.plmn_desc[dl] = 0;
        for (int i = 0; i < dl; i++) if ((unsigned char)s.plmn_desc[i] < 32) s.plmn_desc[i] = ' ';
    } else { s.mcc = s.mnc = -1; s.plmn_desc[0] = 0; }
    s.mnc3 = s.mnc > 99;
    p = fqmi_get(m, 0x27, &l);
    if (p && l >= 5) s.mnc3 = p[4];
    uint16_t v16; uint32_t v32;
    s.lac = !fqmi_get_u16(m, 0x1C, &v16) ? v16 : -1;
    s.cellid = !fqmi_get_u32(m, 0x1D, &v32) ? (int)v32 : -1;
    s.psc = !fqmi_get_u16(m, 0x26, &v16) ? v16 : -1;
    s.tac = !fqmi_get_u16(m, 0x24, &v16) ? v16 : -1;
    pthread_mutex_unlock(&s.lock);
}

static int refresh_serving(void)
{
    struct fqmi_msg out;
    int rc = req0(QMI_NAS, s.nas, 0x0024, &out, T_SHORT);
    if (!rc) parse_serving(&out);
    return rc;
}

static void parse_signal(const struct fqmi_msg *m)
{
    uint16_t l; const uint8_t *p;
    pthread_mutex_lock(&s.lock);
    s.gw_rssi = 0; s.lte_rssi = 0; s.lte_rsrp = 0;
    if ((p = fqmi_get(m, 0x12, &l)) && l >= 1) s.gw_rssi = (int8_t)p[0];          /* GSM */
    if ((p = fqmi_get(m, 0x13, &l)) && l >= 1) s.gw_rssi = (int8_t)p[0];          /* WCDMA */
    if ((p = fqmi_get(m, 0x14, &l)) && l >= 6) {                                   /* LTE */
        s.lte_rssi = (int8_t)p[0]; s.lte_rsrq = (int8_t)p[1];
        s.lte_rsrp = (int16_t)fqmi_le16(p + 2); s.lte_snr = (int16_t)fqmi_le16(p + 4);
    }
    pthread_mutex_unlock(&s.lock);
}

static void fill_signal(RIL_SignalStrength_v10 *r)
{
    memset(r, 0, sizeof *r);
    pthread_mutex_lock(&s.lock);
    r->GW_SignalStrength.signalStrength = s.gw_rssi ? rssi_to_asu(s.gw_rssi) : 99;
    r->GW_SignalStrength.bitErrorRate = 99;
    r->CDMA_SignalStrength.dbm = -1; r->CDMA_SignalStrength.ecio = -1;
    r->EVDO_SignalStrength.dbm = -1; r->EVDO_SignalStrength.ecio = -1; r->EVDO_SignalStrength.signalNoiseRatio = -1;
    r->LTE_SignalStrength.signalStrength = s.lte_rsrp ? rssi_to_asu(s.lte_rssi) : 99;
    r->LTE_SignalStrength.rsrp = s.lte_rsrp ? -s.lte_rsrp : INT_MAX;
    r->LTE_SignalStrength.rsrq = s.lte_rsrp ? -s.lte_rsrq : INT_MAX;
    r->LTE_SignalStrength.rssnr = s.lte_rsrp ? s.lte_snr : INT_MAX;
    r->LTE_SignalStrength.cqi = INT_MAX;
    r->LTE_SignalStrength.timingAdvance = INT_MAX;
    r->TD_SCDMA_SignalStrength.rscp = INT_MAX;
    pthread_mutex_unlock(&s.lock);
}

/* RIL_RadioTechnology for the current serving system */
static int cur_rat(void)
{
    switch (s.radio_if) {
    case 8: return RADIO_TECH_LTE;
    case 4: return s.data_cap == 2 ? RADIO_TECH_EDGE : s.data_cap == 1 ? RADIO_TECH_GPRS : RADIO_TECH_GSM;
    case 5:
        switch (s.data_cap) {            /* QmiNasDataCapability */
        case 3: return RADIO_TECH_HSDPA;
        case 4: return RADIO_TECH_HSUPA;
        case 12: case 13: return RADIO_TECH_HSPAP;
        default: return s.data_cap > 5 ? RADIO_TECH_HSPA : RADIO_TECH_UMTS;
        }
    case 9: return RADIO_TECH_TD_SCDMA;
    default: return RADIO_TECH_UNKNOWN;
    }
}

/* RIL_RegState from the QMI registration state */
static int ril_reg(int qmi_reg, int attached)
{
    int camped = s.radio_if > 0;
    switch (qmi_reg) {
    case 1: return attached ? (s.roaming ? 5 : 1) : (camped ? 10 : 0);
    case 2: return camped ? 12 : 2;
    case 3: return camped ? 13 : 3;
    case 0: return camped ? 10 : 0;
    default: return 4;
    }
}

/* ------------------------------------------------------------- SIM / UIM */
struct card {
    int ok, state, upin, napps, gw_idx;
    struct { int type, state, perso, pin1_rep, pin1, pin1_retries, puk1_retries, pin2; uint8_t aid[32]; int aidlen; } app[8];
};

static int get_card(struct card *c)
{
    struct fqmi_msg out;
    memset(c, 0, sizeof *c);
    int rc = req0(QMI_UIM, s.uim, 0x002F, &out, T_SHORT);
    if (rc) return rc;
    uint16_t l; const uint8_t *p = fqmi_get(&out, 0x10, &l);
    if (!p || l < 9) return -EPROTO;
    int gw = fqmi_le16(p);
    c->gw_idx = gw == 0xFFFF ? -1 : (gw & 0xFF);
    if (p[8] < 1 || l < 15) { c->ok = 1; c->state = 0; return 0; }
    c->state = p[9]; c->upin = p[10]; c->napps = p[14];
    int o = 15;
    for (int a = 0; a < c->napps && a < 8; a++) {
        if (o + 7 > l) { c->napps = a; break; }
        int al = p[o + 6];
        if (o + 7 + al + 7 > l) { c->napps = a; break; }
        c->app[a].type = p[o]; c->app[a].state = p[o + 1]; c->app[a].perso = p[o + 2];
        c->app[a].aidlen = al > 32 ? 32 : al; memcpy(c->app[a].aid, p + o + 7, c->app[a].aidlen);
        const uint8_t *z = p + o + 7 + al;
        c->app[a].pin1_rep = z[0]; c->app[a].pin1 = z[1]; c->app[a].pin1_retries = z[2];
        c->app[a].puk1_retries = z[3]; c->app[a].pin2 = z[4];
        o += 7 + al + 7;
    }
    if (c->napps > 8) c->napps = 8;
    c->ok = 1;
    return 0;
}

static RIL_PinState pin_map(int q)
{
    switch (q) {
    case 1: return RIL_PINSTATE_ENABLED_NOT_VERIFIED;
    case 2: return RIL_PINSTATE_ENABLED_VERIFIED;
    case 3: return RIL_PINSTATE_DISABLED;
    case 4: return RIL_PINSTATE_ENABLED_BLOCKED;
    case 5: return RIL_PINSTATE_ENABLED_PERM_BLOCKED;
    default: return RIL_PINSTATE_UNKNOWN;
    }
}

static void r_sim_status(RIL_Token t)
{
    struct card c; RIL_CardStatus_v6 r; char *aids[8] = { 0 };
    int rc = get_card(&c);
    if (rc) { COMPLETE(t, qerr(rc), NULL, 0); return; }
    memset(&r, 0, sizeof r);
    r.card_state = c.state == 1 ? RIL_CARDSTATE_PRESENT : c.state == 2 ? RIL_CARDSTATE_ERROR : RIL_CARDSTATE_ABSENT;
    r.universal_pin_state = pin_map(c.upin);
    r.gsm_umts_subscription_app_index = c.gw_idx < c.napps ? c.gw_idx : -1;
    r.cdma_subscription_app_index = -1;
    r.ims_subscription_app_index = -1;
    r.num_applications = c.napps;
    for (int a = 0; a < c.napps; a++) {
        static const RIL_AppType types[] = { RIL_APPTYPE_UNKNOWN, RIL_APPTYPE_SIM, RIL_APPTYPE_USIM,
                                             RIL_APPTYPE_RUIM, RIL_APPTYPE_CSIM, RIL_APPTYPE_ISIM };
        RIL_AppStatus *x = &r.applications[a];
        x->app_type = c.app[a].type < 6 ? types[c.app[a].type] : RIL_APPTYPE_UNKNOWN;
        switch (c.app[a].state) {
        case 1: x->app_state = RIL_APPSTATE_DETECTED; break;
        case 2: x->app_state = RIL_APPSTATE_PIN; break;
        case 3: x->app_state = RIL_APPSTATE_PUK; break;
        case 4: x->app_state = RIL_APPSTATE_SUBSCRIPTION_PERSO; break;
        case 5: x->app_state = RIL_APPSTATE_PUK; break;
        case 7: x->app_state = RIL_APPSTATE_READY; break;
        default: x->app_state = RIL_APPSTATE_UNKNOWN;
        }
        x->perso_substate = c.app[a].state == 4 ? RIL_PERSOSUBSTATE_IN_PROGRESS : RIL_PERSOSUBSTATE_UNKNOWN;
        x->aid_ptr = aids[a] = bin2hex(c.app[a].aid, c.app[a].aidlen);
        x->app_label_ptr = NULL;
        x->pin1_replaced = c.app[a].pin1_rep;
        x->pin1 = pin_map(c.app[a].pin1);
        x->pin2 = pin_map(c.app[a].pin2);
    }
    if (c.gw_idx >= 0 && c.gw_idx < c.napps) {
        s.pin1_state = c.app[c.gw_idx].pin1;
        s.sim_ready = c.app[c.gw_idx].state == 7;
    } else s.sim_ready = 0;
    COMPLETE(t, RIL_E_SUCCESS, &r, sizeof r);
    for (int a = 0; a < 8; a++) free(aids[a]);
}

/* session TLV 0x01 + file TLV 0x02 for a 27.007 +CRSM style path */
static int put_file(struct fqmi_msg *in, int fileid, const char *path, int force_prov)
{
    uint8_t pb[16]; int pn = path ? hex2bin(path, pb, sizeof pb) : 0;
    if (pn < 0) return -EINVAL;
    int prov = force_prov || (pn >= 4 && pb[0] == 0x3F && pb[1] == 0x00 &&
               ((pb[2] == 0x7F && (pb[3] == 0xFF || pb[3] == 0x20 || pb[3] == 0x21))));
    uint8_t sess[2] = { prov ? 0 : 6, 0 };              /* primary GW provisioning / card slot 1 */
    fqmi_put(in, 0x01, sess, 2);
    uint8_t f[3 + 16];
    f[0] = fileid & 0xFF; f[1] = fileid >> 8; f[2] = pn & ~1;
    for (int i = 0; i + 1 < pn; i += 2) { f[3 + i] = pb[i + 1]; f[3 + i + 1] = pb[i]; }   /* u16 LE per level */
    return fqmi_put(in, 0x02, f, 3 + (pn & ~1));
}

static void sw_of(const struct fqmi_msg *m, int *sw1, int *sw2)
{
    uint16_t l; const uint8_t *p = fqmi_get(m, 0x10, &l);
    if (p && l >= 2) { *sw1 = p[0]; *sw2 = p[1]; }
}

static void r_sim_io(RIL_Token t, const RIL_SIM_IO_v6 *io)
{
    struct fqmi_msg in, out; RIL_SIM_IO_Response r = { 0x90, 0x00, NULL };
    uint8_t buf[512]; int rc, n = 0;
    fqmi_init_msg(&in);
    int prov = io->aidPtr && io->aidPtr[0];
    if (put_file(&in, io->fileid, io->path, prov)) { COMPLETE(t, RIL_E_INVALID_ARGUMENTS, NULL, 0); return; }
    switch (io->command) {
    case 176: {                                           /* READ BINARY */
        uint8_t ri[4] = { (uint8_t)io->p2, (uint8_t)io->p1, (uint8_t)io->p3, 0 };   /* offset, length (0 = all) */
        fqmi_put(&in, 0x03, ri, 4);
        rc = req(QMI_UIM, s.uim, 0x0020, &in, &out, T_SHORT);
        uint16_t l; const uint8_t *p = fqmi_get(&out, 0x11, &l);
        if (p && l >= 2) { n = fqmi_le16(p); if (n > l - 2) n = l - 2; r.simResponse = bin2hex(p + 2, n); }
        break; }
    case 178: {                                           /* READ RECORD */
        uint8_t ri[4] = { (uint8_t)io->p1, 0, (uint8_t)io->p3, 0 };
        fqmi_put(&in, 0x03, ri, 4);
        rc = req(QMI_UIM, s.uim, 0x0021, &in, &out, T_SHORT);
        uint16_t l; const uint8_t *p = fqmi_get(&out, 0x11, &l);
        if (p && l >= 2) { n = fqmi_le16(p); if (n > l - 2) n = l - 2; r.simResponse = bin2hex(p + 2, n); }
        break; }
    case 192: {                                           /* GET RESPONSE: synthesize the 51.011 EF/DF header */
        rc = req(QMI_UIM, s.uim, 0x0024, &in, &out, T_SHORT);
        uint16_t l; const uint8_t *p = fqmi_get(&out, 0x11, &l);
        if (!rc && p && l >= 9) {
            int size = fqmi_le16(p), id = fqmi_le16(p + 2), type = p[4], rsz = fqmi_le16(p + 5);
            uint8_t h[15] = { 0 };
            h[2] = size >> 8; h[3] = size & 0xFF; h[4] = id >> 8; h[5] = id & 0xFF;
            h[6] = type == 4 ? 0x01 : type == 3 ? 0x02 : 0x04;   /* MF / DF / EF */
            h[11] = 0x01; h[12] = 0x02;
            h[13] = type == 2 ? 0x01 : type == 1 ? 0x03 : 0x00;  /* linear fixed / cyclic / transparent */
            h[14] = rsz & 0xFF;
            r.simResponse = bin2hex(h, 15);
        }
        break; }
    case 214: {                                           /* UPDATE BINARY */
        n = hex2bin(io->data, buf + 4, sizeof buf - 4);
        if (n < 0) { COMPLETE(t, RIL_E_INVALID_ARGUMENTS, NULL, 0); return; }
        buf[0] = (uint8_t)io->p2; buf[1] = (uint8_t)io->p1; buf[2] = n & 0xFF; buf[3] = n >> 8;
        fqmi_put(&in, 0x03, buf, 4 + n);
        rc = req(QMI_UIM, s.uim, 0x0022, &in, &out, T_SHORT);
        break; }
    case 220: {                                           /* UPDATE RECORD */
        n = hex2bin(io->data, buf + 4, sizeof buf - 4);
        if (n < 0) { COMPLETE(t, RIL_E_INVALID_ARGUMENTS, NULL, 0); return; }
        buf[0] = (uint8_t)io->p1; buf[1] = 0; buf[2] = n & 0xFF; buf[3] = n >> 8;
        fqmi_put(&in, 0x03, buf, 4 + n);
        rc = req(QMI_UIM, s.uim, 0x0023, &in, &out, T_SHORT);
        break; }
    default:
        COMPLETE(t, RIL_E_REQUEST_NOT_SUPPORTED, NULL, 0);
        return;
    }
    sw_of(&out, &r.sw1, &r.sw2);
    if (rc == 80) { if (r.sw1 == 0x90) { r.sw1 = 0x6A; r.sw2 = 0x82; } rc = 0; }   /* SIM file not found: report the status word */
    if (rc) LOGW("SIM_IO cmd %d file %04x path %s: QMI %d sw %02x%02x", io->command, io->fileid, io->path ? io->path : "-", rc, r.sw1, r.sw2);
    if (rc && r.sw1 == 0x90) {                            /* QMI failure without a status word */
        free(r.simResponse);
        COMPLETE(t, rc < 0 ? qerr(rc) : RIL_E_SIM_ERR, NULL, 0);
        return;
    }
    COMPLETE(t, RIL_E_SUCCESS, &r, sizeof r);
    free(r.simResponse);
}

/* EF_IMSI (6F07) -> digits */
static void r_imsi(RIL_Token t)
{
    struct fqmi_msg in, out;
    fqmi_init_msg(&in);
    put_file(&in, 0x6F07, "3F007FFF", 1);
    uint8_t ri[4] = { 0, 0, 0, 0 }; fqmi_put(&in, 0x03, ri, 4);
    int rc = req(QMI_UIM, s.uim, 0x0020, &in, &out, T_SHORT);
    uint16_t l; const uint8_t *p = fqmi_get(&out, 0x11, &l);
    if (rc || !p || l < 4) { COMPLETE(t, rc ? qerr(rc) : RIL_E_SIM_ERR, NULL, 0); return; }
    int n = fqmi_le16(p); const uint8_t *e = p + 2;
    if (n > l - 2) n = l - 2;
    char imsi[20]; int k = 0;
    if (n < 2 || e[0] < 1) { COMPLETE(t, RIL_E_SIM_ERR, NULL, 0); return; }
    for (int i = 1; i <= e[0] && i < n && k < 16; i++) {
        int lo = e[i] & 15, hi = e[i] >> 4;
        if (i > 1 && lo < 10) imsi[k++] = '0' + lo;
        if (hi < 10) imsi[k++] = '0' + hi;
    }
    imsi[k] = 0;
    COMPLETE(t, RIL_E_SUCCESS, imsi, sizeof(char *));
}

static void r_pin(RIL_Token t, int msg, int pin_id, const char *a, const char *b)
{
    struct fqmi_msg in, out; uint8_t buf[64]; int n = 0;
    fqmi_init_msg(&in);
    uint8_t sess[2] = { 0, 0 }; fqmi_put(&in, 0x01, sess, 2);
    buf[n++] = (uint8_t)pin_id;
    if (msg == 0x0025) buf[n++] = a ? 1 : 0;              /* set protection: enable flag carried in a */
    const char *strs[2] = { msg == 0x0025 ? b : a, msg == 0x0025 ? NULL : b };
    for (int i = 0; i < 2; i++) {
        if (!strs[i]) { if (i == 0) { buf[n++] = 0; } continue; }
        int sl = strlen(strs[i]); if (sl > 16) sl = 16;
        buf[n++] = (uint8_t)sl; memcpy(buf + n, strs[i], sl); n += sl;
    }
    fqmi_put(&in, 0x02, buf, n);
    int rc = req(QMI_UIM, s.uim, (uint16_t)msg, &in, &out, T_SHORT);
    uint16_t l; const uint8_t *p = fqmi_get(&out, 0x10, &l);
    int retries = p && l >= 2 ? (msg == 0x0027 ? p[1] : p[0]) : -1;
    COMPLETE(t, qerr(rc), &retries, sizeof retries);
    UNSOL(RIL_UNSOL_RESPONSE_SIM_STATUS_CHANGED, NULL, 0);
}

/* ---------------------------------------------------------------- voice */
static void r_calls(RIL_Token t)
{
    struct fqmi_msg out;
    int rc = req0(QMI_VOICE, s.voice, 0x002F, &out, T_SHORT);
    if (rc) { COMPLETE(t, qerr(rc), NULL, 0); return; }
    uint16_t l, nl; const uint8_t *p = fqmi_get(&out, 0x10, &l), *num = fqmi_get(&out, 0x11, &nl);
    RIL_Call calls[8], *pc[8]; char nums[8][48]; int n = 0;
    for (int i = 0; p && i < p[0] && 1 + i * 7 + 7 <= l && n < 8; i++) {
        const uint8_t *c = p + 1 + i * 7;
        int st;
        switch (c[1]) {
        case 1: case 4: case 10: case 11: st = RIL_CALL_DIALING; break;
        case 5: st = RIL_CALL_ALERTING; break;
        case 3: st = RIL_CALL_ACTIVE; break;
        case 6: st = RIL_CALL_HOLDING; break;
        case 2: st = RIL_CALL_INCOMING; break;
        case 7: st = RIL_CALL_WAITING; break;
        default: continue;                                  /* disconnecting / ended */
        }
        RIL_Call *x = &calls[n]; memset(x, 0, sizeof *x);
        x->state = st; x->index = c[0]; x->isMpty = c[5]; x->isMT = c[3] == 2;
        x->als = c[6]; x->isVoice = 1; x->numberPresentation = 2; x->namePresentation = 2;
        nums[n][0] = 0;
        for (int j = 0, o = 1; num && j < num[0] && o + 3 <= nl; j++) {
            int sl = num[o + 2];
            if (num[o] == c[0]) {
                int cl = sl < 47 ? sl : 47; memcpy(nums[n], num + o + 3, cl); nums[n][cl] = 0;
                x->numberPresentation = num[o + 1] == 4 ? 3 : num[o + 1];
            }
            o += 3 + sl;
        }
        x->number = nums[n];
        x->toa = nums[n][0] == '+' ? 145 : 129;
        pc[n] = x; n++;
    }
    COMPLETE(t, RIL_E_SUCCESS, n ? pc : NULL, n * sizeof(RIL_Call *));
}

static void r_dial(RIL_Token t, const RIL_Dial *d)
{
    struct fqmi_msg in, out;
    if (!d || !d->address) { COMPLETE(t, RIL_E_INVALID_ARGUMENTS, NULL, 0); return; }
    fqmi_init_msg(&in);
    fqmi_put(&in, 0x01, d->address, strlen(d->address));
    int clir = d->clir ? d->clir : s.clir;
    if (clir == 1) fqmi_put_u8(&in, 0x11, 0x02);          /* invocation: restrict */
    else if (clir == 2) fqmi_put_u8(&in, 0x11, 0x01);     /* suppression: allow */
    int rc = req(QMI_VOICE, s.voice, 0x0020, &in, &out, T_LONG);
    COMPLETE(t, qerr(rc), NULL, 0);
}

static int first_call(int state)
{
    struct fqmi_msg out;
    if (req0(QMI_VOICE, s.voice, 0x002F, &out, T_SHORT)) return -1;
    uint16_t l; const uint8_t *p = fqmi_get(&out, 0x10, &l);
    for (int i = 0; p && i < p[0] && 1 + i * 7 + 7 <= l; i++)
        if (p[1 + i * 7 + 1] == state || (state == 2 && p[1 + i * 7 + 1] == 7)) return p[1 + i * 7];
    return -1;
}

static void r_call_id(RIL_Token t, uint16_t msg, int id)
{
    struct fqmi_msg in, out;
    if (id < 0) { COMPLETE(t, RIL_E_INVALID_STATE, NULL, 0); return; }
    fqmi_init_msg(&in); fqmi_put_u8(&in, 0x01, (uint8_t)id);
    COMPLETE(t, qerr(req(QMI_VOICE, s.voice, msg, &in, &out, T_LONG)), NULL, 0);
}

static void r_manage(RIL_Token t, int type, int id)
{
    struct fqmi_msg in, out;
    fqmi_init_msg(&in); fqmi_put_u8(&in, 0x01, (uint8_t)type);
    if (id >= 0) fqmi_put_u8(&in, 0x10, (uint8_t)id);
    COMPLETE(t, qerr(req(QMI_VOICE, s.voice, 0x0031, &in, &out, T_LONG)), NULL, 0);
}

static void r_dtmf(RIL_Token t, int req_id, const char *digit)
{
    struct fqmi_msg in, out; int rc;
    uint8_t b[2] = { 0xFF, digit ? (uint8_t)digit[0] : 0 };   /* 0xFF: current call */
    fqmi_init_msg(&in);
    if (req_id == RIL_REQUEST_DTMF_STOP) { fqmi_put(&in, 0x01, b, 1); rc = req(QMI_VOICE, s.voice, 0x002A, &in, &out, T_SHORT); }
    else if (req_id == RIL_REQUEST_DTMF_START) { fqmi_put(&in, 0x01, b, 2); rc = req(QMI_VOICE, s.voice, 0x0029, &in, &out, T_SHORT); }
    else {
        uint8_t bb[3] = { 0xFF, 1, b[1] };
        fqmi_put(&in, 0x01, bb, 3); rc = req(QMI_VOICE, s.voice, 0x0028, &in, &out, T_SHORT);
    }
    COMPLETE(t, qerr(rc), NULL, 0);
}

static void r_ussd(RIL_Token t, const char *str)
{
    struct fqmi_msg in, out;
    int n = str ? strlen(str) : 0; if (n > 182) n = 182;
    uint8_t b[2 + 182]; b[0] = 0x01; b[1] = (uint8_t)n; memcpy(b + 2, str, n);   /* ASCII */
    fqmi_init_msg(&in); fqmi_put(&in, 0x01, b, 2 + n);
    COMPLETE(t, RIL_E_SUCCESS, NULL, 0);                        /* the answer comes as an indication */
    int rc = req(QMI_VOICE, s.voice, 0x003A, &in, &out, 120000);
    uint16_t l; const uint8_t *p = fqmi_get(&out, 0x12, &l);
    char msg[200] = ""; const char *r[2] = { "0", msg };
    if (!rc && p && l >= 2 && (p[0] == 1 || p[0] == 2)) {
        int k = p[1] < l - 2 ? p[1] : l - 2; if (k > 199) k = 199;
        memcpy(msg, p + 2, k); msg[k] = 0;
    } else if (rc) r[0] = "4";                                  /* not supported / error */
    UNSOL(RIL_UNSOL_ON_USSD, r, sizeof r);
}

/* ------------------------------------------------------------------ SMS */
static void r_send_sms(RIL_Token t, char **a)
{
    struct fqmi_msg in, out; uint8_t b[4 + 200];
    int n = 0;
    if (a[0] && a[0][0]) { int k = hex2bin(a[0], b + 3, 12); if (k < 0) k = 0; n = k; }
    else b[3 + n++] = 0;                                          /* default SMSC */
    int k = hex2bin(a[1], b + 3 + n, sizeof b - 3 - n);
    if (k <= 0) { COMPLETE(t, RIL_E_INVALID_ARGUMENTS, NULL, 0); return; }
    n += k;
    b[0] = 6; b[1] = n & 0xFF; b[2] = n >> 8;                     /* GSM/WCDMA point-to-point */
    fqmi_init_msg(&in); fqmi_put(&in, 0x01, b, 3 + n);
    int rc = req(QMI_WMS, s.wms, 0x0020, &in, &out, 60000);
    RIL_SMS_Response r = { 0, NULL, -1 };
    uint16_t id; if (!fqmi_get_u16(&out, 0x01, &id)) r.messageRef = id;
    COMPLETE(t, rc ? (rc > 0 ? RIL_E_SMS_SEND_FAIL_RETRY : qerr(rc)) : RIL_E_SUCCESS, &r, sizeof r);
}

static void r_sms_ack(RIL_Token t, int ok, int cause)
{
    struct fqmi_msg in, out;
    if (!s.sms_txn_valid) { COMPLETE(t, RIL_E_SUCCESS, NULL, 0); return; }
    uint8_t b[6] = { s.sms_txn & 0xFF, (s.sms_txn >> 8) & 0xFF, (s.sms_txn >> 16) & 0xFF, s.sms_txn >> 24, 1, (uint8_t)(ok ? 1 : 0) };
    fqmi_init_msg(&in); fqmi_put(&in, 0x01, b, 6);
    if (!ok) { uint8_t f[2] = { 0x6F, (uint8_t)(cause == 0xD3 ? 0xD3 : 0xFF) }; fqmi_put(&in, 0x11, f, 2); }
    s.sms_txn_valid = 0;
    COMPLETE(t, qerr(req(QMI_WMS, s.wms, 0x0037, &in, &out, T_SHORT)), NULL, 0);
}

static void r_smsc(RIL_Token t)
{
    struct fqmi_msg out;
    int rc = req0(QMI_WMS, s.wms, 0x0034, &out, T_SHORT);
    uint16_t l; const uint8_t *p = fqmi_get(&out, 0x01, &l);
    if (rc || !p || l < 4) { COMPLETE(t, rc ? qerr(rc) : RIL_E_GENERIC_FAILURE, NULL, 0); return; }
    int dl = p[3] < l - 4 ? p[3] : l - 4; if (dl > 30) dl = 30;
    char digits[32], r[64]; memcpy(digits, p + 4, dl); digits[dl] = 0;
    char type[4]; memcpy(type, p, 3); type[3] = 0;
    snprintf(r, sizeof r, "\"%s%s\",%s", (!strcmp(type, "145") && digits[0] != '+') ? "+" : "", digits, type);
    COMPLETE(t, RIL_E_SUCCESS, r, strlen(r));
}

/* ----------------------------------------------------------------- data */
static int data_link(struct dcall *d)
{
    if (d->q_open && !d->q.dead) return 0;
    if (d->q_open) { fqmi_close(&d->q); d->q_open = 0; }
    int rc = fqmi_open_port(&d->q, SOCK, d->port, on_ind, d);
    if (rc) return rc;
    d->q_open = 1;
    d->wds = fqmi_alloc_cid(&d->q, QMI_WDS);
    if (d->wds <= 0) { fqmi_close(&d->q); d->q_open = 0; return -EIO; }
    struct fqmi_msg in, out;
    fqmi_init_msg(&in); fqmi_put_u8(&in, 0x10, 1);             /* channel rate / connection status events */
    fqmi_request(&d->q, QMI_WDS, d->wds, 0x0001, &in, &out, T_SHORT);
    return 0;
}

static void ip4(uint32_t v, char *o, int n)
{
    snprintf(o, n, "%u.%u.%u.%u", v >> 24, (v >> 16) & 255, (v >> 8) & 255, v & 255);
}

static void data_settings(struct dcall *d, int v6)
{
    struct fqmi_msg in, out; uint32_t v, m; char a[48], b[48];
    fqmi_init_msg(&in); fqmi_put_u32(&in, 0x10, 0x10 | 0x100 | 0x200 | 0x2000 | 0x8000);
    if (fqmi_request(&d->q, QMI_WDS, d->wds, 0x002D, &in, &out, T_SHORT)) return;
    d->addr[0] = d->dns[0] = d->gw[0] = 0; d->mtu = 0;
    if (!v6) {
        if (!fqmi_get_u32(&out, 0x1E, &v)) {
            int pl = 32;
            if (!fqmi_get_u32(&out, 0x21, &m)) { pl = 0; while (m & 0x80000000u) { pl++; m <<= 1; } }
            ip4(v, a, sizeof a); snprintf(d->addr, sizeof d->addr, "%s/%d", a, pl);
        }
        if (!fqmi_get_u32(&out, 0x20, &v)) ip4(v, d->gw, sizeof d->gw);
        a[0] = b[0] = 0;
        if (!fqmi_get_u32(&out, 0x15, &v)) ip4(v, a, sizeof a);
        if (!fqmi_get_u32(&out, 0x16, &v)) ip4(v, b, sizeof b);
        snprintf(d->dns, sizeof d->dns, "%s%s%s", a, a[0] && b[0] ? " " : "", b);
    } else {
        uint16_t l; const uint8_t *p;
        if ((p = fqmi_get(&out, 0x25, &l)) && l >= 17) { inet_ntop(AF_INET6, p, a, sizeof a); snprintf(d->addr, sizeof d->addr, "%s/%u", a, p[16]); }
        if ((p = fqmi_get(&out, 0x26, &l)) && l >= 16) inet_ntop(AF_INET6, p, d->gw, sizeof d->gw);
        a[0] = b[0] = 0;
        if ((p = fqmi_get(&out, 0x27, &l)) && l >= 16) inet_ntop(AF_INET6, p, a, sizeof a);
        if ((p = fqmi_get(&out, 0x28, &l)) && l >= 16) inet_ntop(AF_INET6, p, b, sizeof b);
        snprintf(d->dns, sizeof d->dns, "%s%s%s", a, a[0] && b[0] ? " " : "", b);
    }
    if (!fqmi_get_u32(&out, 0x29, &v)) d->mtu = (int)v;
}

static void fill_dcr(const struct dcall *d, RIL_Data_Call_Response_v11 *r)
{
    memset(r, 0, sizeof *r);
    r->status = 0; r->suggestedRetryTime = -1; r->cid = d->cid; r->active = 2;
    r->type = (char *)d->type; r->ifname = (char *)d->ifname; r->addresses = (char *)d->addr;
    r->dnses = (char *)d->dns; r->gateways = (char *)d->gw; r->pcscf = (char *)""; r->mtu = d->mtu;
}

struct setup_args { RIL_Token t; char apn[100], user[64], pass[64], proto[12]; int auth; };

static void *setup_thread(void *arg)
{
    struct setup_args *a = arg;
    RIL_Data_Call_Response_v11 r; memset(&r, 0, sizeof r);
    r.suggestedRetryTime = -1; r.type = (char *)""; r.ifname = (char *)""; r.addresses = (char *)"";
    r.dnses = (char *)""; r.gateways = (char *)""; r.pcscf = (char *)"";
    pthread_mutex_lock(&dc_lock);
    struct dcall *d = NULL;
    for (int i = 0; i < NDATA; i++) if (!dc[i].active) { d = &dc[i]; d->port = i; break; }
    if (!d) { r.status = PDP_FAIL_INSUFFICIENT_RESOURCES; goto done; }
    if (data_link(d)) { r.status = PDP_FAIL_ERROR_UNSPECIFIED; goto done; }
    int v6 = !strcmp(a->proto, "IPV6");
    struct fqmi_msg in, out;
    fqmi_init_msg(&in); fqmi_put_u8(&in, 0x01, v6 ? 6 : 4);
    fqmi_request(&d->q, QMI_WDS, d->wds, 0x004D, &in, &out, T_SHORT);
    fqmi_init_msg(&in);
    if (a->apn[0]) fqmi_put(&in, 0x14, a->apn, strlen(a->apn));
    fqmi_put_u8(&in, 0x16, (uint8_t)(a->auth & 3));
    if (a->user[0]) fqmi_put(&in, 0x17, a->user, strlen(a->user));
    if (a->pass[0]) fqmi_put(&in, 0x18, a->pass, strlen(a->pass));
    fqmi_put_u8(&in, 0x19, v6 ? 6 : 4);
    int rc = fqmi_request(&d->q, QMI_WDS, d->wds, 0x0020, &in, &out, 120000);
    uint32_t h;
    if (rc || fqmi_get_u32(&out, 0x01, &h)) {
        uint16_t l; const uint8_t *p = fqmi_get(&out, 0x11, &l);
        uint16_t reason = 0; fqmi_get_u16(&out, 0x10, &reason);
        r.status = (p && l >= 4 && fqmi_le16(p) == 6) ? (int16_t)fqmi_le16(p + 2) : PDP_FAIL_ERROR_UNSPECIFIED;  /* 6: 3GPP cause */
        LOGW("start network on port %d: rc %d, end reason %u, verbose %d/%d", d->port, rc, reason,
             p && l >= 4 ? fqmi_le16(p) : -1, p && l >= 4 ? (int16_t)fqmi_le16(p + 2) : 0);
        goto done;
    }
    d->handle = (int)h; d->active = 1; d->cid = d->port + 1;
    snprintf(d->ifname, sizeof d->ifname, "rmnet_usb%d", d->port);
    snprintf(d->type, sizeof d->type, "%s", v6 ? "IPV6" : "IP");
    data_settings(d, v6);
    LOGI("data call %d up on %s (mtu %d)", d->cid, d->ifname, d->mtu);
    fill_dcr(d, &r);
done:
    pthread_mutex_unlock(&dc_lock);
    COMPLETE(a->t, RIL_E_SUCCESS, &r, sizeof r);
    free(a);
    return NULL;
}

static void stop_call(struct dcall *d)
{
    struct fqmi_msg in, out;
    if (!d->active) return;
    fqmi_init_msg(&in); fqmi_put_u32(&in, 0x01, (uint32_t)d->handle);
    fqmi_request(&d->q, QMI_WDS, d->wds, 0x0021, &in, &out, T_LONG);
    d->active = 0;
}

static void r_deactivate(RIL_Token t, int cid)
{
    pthread_mutex_lock(&dc_lock);
    for (int i = 0; i < NDATA; i++) if (dc[i].active && dc[i].cid == cid) stop_call(&dc[i]);
    pthread_mutex_unlock(&dc_lock);
    COMPLETE(t, RIL_E_SUCCESS, NULL, 0);
}

static void data_list(RIL_Token t, int unsol)
{
    RIL_Data_Call_Response_v11 r[NDATA]; int n = 0;
    pthread_mutex_lock(&dc_lock);
    for (int i = 0; i < NDATA; i++) if (dc[i].active) fill_dcr(&dc[i], &r[n++]);
    if (unsol) UNSOL(RIL_UNSOL_DATA_CALL_LIST_CHANGED, n ? r : NULL, n * sizeof r[0]);
    else COMPLETE(t, RIL_E_SUCCESS, n ? r : NULL, n * sizeof r[0]);
    pthread_mutex_unlock(&dc_lock);
}

/* --------------------------------------------------------- network scan */
static void *scan_thread(void *arg)
{
    RIL_Token t = arg;
    struct fqmi_msg in, out;
    fqmi_init_msg(&in); fqmi_put_u8(&in, 0x10, 1 | 2 | 4);
    int rc = req(QMI_NAS, s.nas, 0x0021, &in, &out, 300000);
    if (rc) { COMPLETE(t, qerr(rc), NULL, 0); return NULL; }
    uint16_t l, rl; const uint8_t *p = fqmi_get(&out, 0x10, &l), *rat = fqmi_get(&out, 0x11, &rl);
    char *strs[32 * 4]; char buf[32][3][40]; int n = 0;
    s.nscan = 0;
    for (int i = 0, o = 2; p && l >= 2 && i < fqmi_le16(p) && o + 6 <= l && n < 32; i++) {
        int mcc = fqmi_le16(p + o), mnc = fqmi_le16(p + o + 2), st = p[o + 4], dl = p[o + 5];
        if (o + 6 + dl > l) break;
        int dd = dl < 39 ? dl : 39;
        memcpy(buf[n][0], p + o + 6, dd); buf[n][0][dd] = 0;
        o += 6 + dl;
        int dup = 0;
        snprintf(buf[n][2], 40, mnc > 99 ? "%03d%03d" : "%03d%02d", mcc, mnc);
        for (int j = 0; j < n; j++) if (!strcmp(strs[j * 4 + 2], buf[n][2])) dup = 1;
        if (dup) continue;
        strs[n * 4 + 0] = buf[n][0][0] ? buf[n][0] : buf[n][2];
        strs[n * 4 + 1] = strs[n * 4 + 0];
        strs[n * 4 + 2] = buf[n][2];
        strs[n * 4 + 3] = (char *)((st & 1) ? "current" : (st & 0x10) ? "forbidden" : (st & 2) ? "available" : "unknown");
        if (s.nscan < 32) {
            s.scan_mcc[s.nscan] = mcc; s.scan_mnc[s.nscan] = mnc; s.scan_rat[s.nscan] = 5;
            for (int j = 0; rat && j < rat[0] && 1 + j * 5 + 5 <= rl; j++)
                if (fqmi_le16(rat + 1 + j * 5) == mcc && fqmi_le16(rat + 3 + j * 5) == mnc) s.scan_rat[s.nscan] = (int8_t)rat[5 + j * 5];
            s.nscan++;
        }
        n++;
    }
    LOGI("network scan: %d networks", n);
    COMPLETE(t, RIL_E_SUCCESS, n ? strs : NULL, n * 4 * sizeof(char *));
    return NULL;
}

/* ------------------------------------------------------------ indications */
static void cb_data_list(void *p) { (void)p; data_list(NULL, 1); }

static void on_ind(void *ctx, const struct fqmi_msg *m)
{
    if (ctx) {                                                  /* a data port */
        struct dcall *d = ctx;
        if (!m) return;
        if (m->svc == QMI_WDS && m->id == 0x0022) {
            uint16_t l; const uint8_t *p = fqmi_get(m, 0x01, &l);
            if (p && l >= 1 && p[0] == 1 && d->active) {
                LOGI("data call %d disconnected by the network", d->cid);
                d->active = 0;
                env->RequestTimedCallback(cb_data_list, NULL, NULL);
            }
        }
        return;
    }
    if (!m) return;                                             /* link loss: link_thread notices */
    if (m->svc == QMI_NAS && m->id == 0x0024) {
        parse_serving(m);
        UNSOL(RIL_UNSOL_RESPONSE_VOICE_NETWORK_STATE_CHANGED, NULL, 0);
    } else if (m->svc == QMI_NAS && m->id == 0x0051) {
        RIL_SignalStrength_v10 r;
        parse_signal(m); fill_signal(&r);
        UNSOL(RIL_UNSOL_SIGNAL_STRENGTH, &r, sizeof r);
    } else if (m->svc == QMI_UIM && m->id == 0x0032) {
        UNSOL(RIL_UNSOL_RESPONSE_SIM_STATUS_CHANGED, NULL, 0);
    } else if (m->svc == QMI_VOICE && m->id == 0x002E) {
        uint16_t l; const uint8_t *p = fqmi_get(m, 0x01, &l);
        for (int i = 0; p && i < p[0] && 1 + i * 7 + 7 <= l; i++)
            if (p[1 + i * 7 + 1] == 2) UNSOL(RIL_UNSOL_CALL_RING, NULL, 0);
        UNSOL(RIL_UNSOL_RESPONSE_CALL_STATE_CHANGED, NULL, 0);
    } else if (m->svc == QMI_VOICE && m->id == 0x003E) {
        uint16_t l; const uint8_t *p = fqmi_get(m, 0x10, &l); uint8_t act = 1;
        fqmi_get_u8(m, 0x01, &act);
        char msg[200] = ""; const char *r[2] = { act == 2 ? "1" : "0", msg };
        if (p && l >= 2) { int k = p[1] < l - 2 ? p[1] : l - 2; if (k > 199) k = 199; memcpy(msg, p + 2, k); msg[k] = 0; }
        UNSOL(RIL_UNSOL_ON_USSD, r, sizeof r);
    } else if (m->svc == QMI_WMS && m->id == 0x0001) {
        uint16_t l; const uint8_t *p = fqmi_get(m, 0x11, &l);
        if (p && l >= 8) {
            int n = fqmi_le16(p + 6); if (n > l - 8) n = l - 8;
            s.sms_txn = fqmi_le32(p + 1); s.sms_txn_valid = p[0] == 0;   /* 0: ack required */
            char *hex = bin2hex(p + 8, n);
            if (p[5] == 6 && hex) UNSOL(RIL_UNSOL_RESPONSE_NEW_SMS, hex, strlen(hex));
            else if (p[5] == 8 && hex) UNSOL(RIL_UNSOL_RESPONSE_NEW_SMS_STATUS_REPORT, hex, strlen(hex));
            free(hex);
        }
    } else if (m->svc == QMI_DMS && m->id == 0x0001) {
        uint8_t md;
        if (!fqmi_get_u8(m, 0x14, &md) && md != s.mode) {
            int was_on = s.mode == 0;
            s.mode = md;
            LOGI("operating mode now %d", md);
            if (was_on != (md == 0)) UNSOL(RIL_UNSOL_RESPONSE_RADIO_STATE_CHANGED, NULL, 0);
        }
    }
}

/* ---------------------------------------------------------- RIL entries */
static void set_power(RIL_Token t, int on)
{
    struct fqmi_msg in, out;
    for (int i = 0; i < 200 && !s.up; i++) usleep(100000);   /* the framework sends its initial power request at once */
    fqmi_init_msg(&in); fqmi_put_u8(&in, 0x01, on ? 0 : 1);     /* online / low power */
    int rc = req(QMI_DMS, s.dms, 0x002E, &in, &out, T_LONG);
    /* the mode changes some time after the response: report the state only once it is there */
    for (int i = 0; i < 50; i++) {
        query_mode();
        if (rc || (on ? s.mode == 0 : s.mode != 0)) break;
        usleep(100000);
    }
    LOGI("radio power %s: rc %d, mode %d", on ? "on" : "off", rc, s.mode);
    COMPLETE(t, qerr(rc), NULL, 0);
    UNSOL(RIL_UNSOL_RESPONSE_RADIO_STATE_CHANGED, NULL, 0);
}

static void reg_state(RIL_Token t, int data)
{
    refresh_serving();
    char st[8], lac[12], cid[12], rat[8], psc[12], rej[8];
    pthread_mutex_lock(&s.lock);
    snprintf(st, sizeof st, "%d", ril_reg(s.reg, data ? s.ps == 1 : s.cs == 1 || s.reg == 1));
    int tl = cur_rat() == RADIO_TECH_LTE ? s.tac : s.lac;
    if (tl >= 0) snprintf(lac, sizeof lac, "%04x", tl); else lac[0] = 0;
    if (s.cellid >= 0) snprintf(cid, sizeof cid, "%08x", s.cellid); else cid[0] = 0;
    snprintf(rat, sizeof rat, "%d", cur_rat());
    if (s.psc >= 0) snprintf(psc, sizeof psc, "%d", s.psc); else psc[0] = 0;
    snprintf(rej, sizeof rej, "%d", s.reject_cause);
    pthread_mutex_unlock(&s.lock);
    char *v[15] = { st, lac[0] ? lac : NULL, cid[0] ? cid : NULL, rat };
    if (data) {
        v[4] = (char *)"0"; v[5] = (char *)"3";       /* reason, max data calls */
        COMPLETE(t, RIL_E_SUCCESS, v, 6 * sizeof(char *));
        return;
    }
    v[13] = rej; v[14] = psc[0] ? psc : NULL;
    COMPLETE(t, RIL_E_SUCCESS, v, 15 * sizeof(char *));
}

static void r_operator(RIL_Token t)
{
    refresh_serving();
    char num[8], name[64]; char *v[3] = { NULL, NULL, NULL };
    pthread_mutex_lock(&s.lock);
    if (s.reg == 1 && s.mcc > 0) {
        snprintf(num, sizeof num, s.mnc3 ? "%03d%03d" : "%03d%02d", s.mcc, s.mnc);
        snprintf(name, sizeof name, "%s", s.plmn_desc[0] ? s.plmn_desc : num);
        v[0] = name; v[1] = name; v[2] = num;
    }
    pthread_mutex_unlock(&s.lock);
    COMPLETE(t, RIL_E_SUCCESS, v, sizeof v);
}

/* RIL preferred network type <-> QMI RAT mode preference (GSM 4, UMTS 8, LTE 16) */
static const struct { int ril, qmi; } nettypes[] = {
    { PREF_NET_TYPE_GSM_WCDMA, 4 | 8 }, { PREF_NET_TYPE_GSM_ONLY, 4 }, { PREF_NET_TYPE_WCDMA, 8 },
    { PREF_NET_TYPE_GSM_WCDMA_AUTO, 4 | 8 }, { PREF_NET_TYPE_LTE_GSM_WCDMA, 4 | 8 | 16 },
    { PREF_NET_TYPE_LTE_ONLY, 16 }, { PREF_NET_TYPE_LTE_WCDMA, 8 | 16 },
};

static void r_get_pref(RIL_Token t)
{
    struct fqmi_msg out; uint16_t m;
    int rc = req0(QMI_NAS, s.nas, 0x0034, &out, T_SHORT);
    if (rc || fqmi_get_u16(&out, 0x11, &m)) { COMPLETE(t, rc ? qerr(rc) : RIL_E_MODEM_ERR, NULL, 0); return; }
    int r = PREF_NET_TYPE_LTE_GSM_WCDMA;
    m &= 4 | 8 | 16;
    for (unsigned i = 0; i < sizeof nettypes / sizeof nettypes[0]; i++) if (nettypes[i].qmi == m) { r = nettypes[i].ril; break; }
    COMPLETE(t, RIL_E_SUCCESS, &r, sizeof r);
}

static void r_set_pref(RIL_Token t, int type)
{
    struct fqmi_msg in, out; int q = -1;
    for (unsigned i = 0; i < sizeof nettypes / sizeof nettypes[0]; i++) if (nettypes[i].ril == type) { q = nettypes[i].qmi; break; }
    if (q < 0) { COMPLETE(t, RIL_E_MODE_NOT_SUPPORTED, NULL, 0); return; }
    fqmi_init_msg(&in); fqmi_put_u16(&in, 0x11, (uint16_t)q); fqmi_put_u8(&in, 0x17, 1);   /* permanent */
    COMPLETE(t, qerr(req(QMI_NAS, s.nas, 0x0033, &in, &out, T_SHORT)), NULL, 0);
}

static void r_sel_mode(RIL_Token t)
{
    struct fqmi_msg out;
    int rc = req0(QMI_NAS, s.nas, 0x0034, &out, T_SHORT);
    uint16_t l; const uint8_t *p = fqmi_get(&out, 0x16, &l);
    int r = p && l >= 1 && p[0] == 1;
    COMPLETE(t, rc ? qerr(rc) : RIL_E_SUCCESS, &r, sizeof r);
}

static void r_select(RIL_Token t, const char *plmn)
{
    struct fqmi_msg in, out;
    fqmi_init_msg(&in);
    if (!plmn) {
        fqmi_put_u8(&in, 0x01, 1);                                /* automatic */
    } else {
        int n = strlen(plmn);
        if (n < 5 || n > 6) { COMPLETE(t, RIL_E_INVALID_ARGUMENTS, NULL, 0); return; }
        char c[4] = { plmn[0], plmn[1], plmn[2], 0 };
        int mcc = atoi(c), mnc = atoi(plmn + 3), rat = 5;
        for (int i = 0; i < s.nscan; i++) if (s.scan_mcc[i] == mcc && s.scan_mnc[i] == mnc) rat = s.scan_rat[i];
        uint8_t b[5] = { mcc & 255, mcc >> 8, mnc & 255, mnc >> 8, (uint8_t)rat };
        fqmi_put_u8(&in, 0x01, 2);                                /* manual */
        fqmi_put(&in, 0x10, b, 5);
        fqmi_put_u8(&in, 0x12, n == 6);
    }
    COMPLETE(t, qerr(req(QMI_NAS, s.nas, 0x0022, &in, &out, T_LONG)), NULL, 0);
}

static void r_identity(RIL_Token t, int what)
{
    struct fqmi_msg out; char imei[20] = "", sv[8] = "", rev[128] = "";
    int rc = req0(QMI_DMS, s.dms, what == 2 ? 0x0023 : 0x0025, &out, T_SHORT);
    if (rc) { COMPLETE(t, qerr(rc), NULL, 0); return; }
    uint16_t l; const uint8_t *p;
    if (what == 2) {
        p = fqmi_get(&out, 0x01, &l);
        int k = p ? (l < 127 ? l : 127) : 0; if (p) memcpy(rev, p, k); rev[k] = 0;
        COMPLETE(t, RIL_E_SUCCESS, rev, strlen(rev));
        return;
    }
    if ((p = fqmi_get(&out, 0x11, &l))) { int k = l < 19 ? l : 19; memcpy(imei, p, k); imei[k] = 0; }
    if ((p = fqmi_get(&out, 0x13, &l))) { int k = l < 7 ? l : 7; memcpy(sv, p, k); sv[k] = 0; }
    if (what == 0) COMPLETE(t, RIL_E_SUCCESS, imei, strlen(imei));
    else if (what == 1) COMPLETE(t, RIL_E_SUCCESS, sv, strlen(sv));
    else { char *v[4] = { imei, sv, (char *)"", (char *)"" }; COMPLETE(t, RIL_E_SUCCESS, v, sizeof v); }
}

static void r_cell_info(RIL_Token t, int unsol)
{
    refresh_serving();
    RIL_CellInfo_v12 c; memset(&c, 0, sizeof c);
    int n = 0, rat = cur_rat();
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    pthread_mutex_lock(&s.lock);
    if (s.radio_if > 0 && s.cellid >= 0) {
        RIL_SignalStrength_v10 sg; pthread_mutex_unlock(&s.lock); fill_signal(&sg); pthread_mutex_lock(&s.lock);
        c.registered = s.reg == 1; c.timeStampType = RIL_TIMESTAMP_TYPE_OEM_RIL;
        c.timeStamp = (uint64_t)ts.tv_sec * 1000000000ull + ts.tv_nsec;
        int mcc = s.mcc > 0 ? s.mcc : INT_MAX, mnc = s.mcc > 0 ? s.mnc : INT_MAX;
        if (rat == RADIO_TECH_LTE) {
            c.cellInfoType = RIL_CELL_INFO_TYPE_LTE;
            c.CellInfo.lte.cellIdentityLte = (RIL_CellIdentityLte_v12){ mcc, mnc, s.cellid, INT_MAX, s.tac >= 0 ? s.tac : INT_MAX, INT_MAX };
            c.CellInfo.lte.signalStrengthLte = sg.LTE_SignalStrength;
        } else if (s.radio_if == 4) {
            c.cellInfoType = RIL_CELL_INFO_TYPE_GSM;
            c.CellInfo.gsm.cellIdentityGsm = (RIL_CellIdentityGsm_v12){ mcc, mnc, s.lac >= 0 ? s.lac : INT_MAX, s.cellid, INT_MAX, 0xFF };
            c.CellInfo.gsm.signalStrengthGsm = (RIL_GSM_SignalStrength_v12){ sg.GW_SignalStrength.signalStrength, 99, INT_MAX };
        } else {
            c.cellInfoType = RIL_CELL_INFO_TYPE_WCDMA;
            c.CellInfo.wcdma.cellIdentityWcdma = (RIL_CellIdentityWcdma_v12){ mcc, mnc, s.lac >= 0 ? s.lac : INT_MAX, s.cellid, s.psc >= 0 ? s.psc : 0, 0 };
            c.CellInfo.wcdma.signalStrengthWcdma = (RIL_SignalStrengthWcdma){ sg.GW_SignalStrength.signalStrength, 99 };
        }
        n = 1;
    }
    pthread_mutex_unlock(&s.lock);
    if (unsol) { if (n) UNSOL(RIL_UNSOL_CELL_INFO_LIST, &c, sizeof c); }
    else COMPLETE(t, RIL_E_SUCCESS, n ? &c : NULL, n * sizeof c);
}

/* libril serves requests on a single binder thread: anything that can wait on the
 * network runs in its own thread with copied arguments */
struct job { int request; RIL_Token t; int i[2]; char *a[2]; RIL_Dial dial; };

static void *job_thread(void *arg)
{
    struct job *j = arg;
    switch (j->request) {
    case RIL_REQUEST_RADIO_POWER: set_power(j->t, j->i[0]); break;
    case RIL_REQUEST_SHUTDOWN: set_power(j->t, 0); break;
    case RIL_REQUEST_DIAL: j->dial.address = j->a[0]; j->dial.clir = j->i[0]; r_dial(j->t, &j->dial); break;
    case RIL_REQUEST_HANGUP: r_call_id(j->t, 0x0021, j->i[0]); break;
    case RIL_REQUEST_ANSWER: r_call_id(j->t, 0x0022, first_call(2)); break;
    case RIL_REQUEST_UDUB: r_call_id(j->t, 0x0021, first_call(2)); break;
    case RIL_REQUEST_HANGUP_WAITING_OR_BACKGROUND: r_manage(j->t, 0x01, -1); break;
    case RIL_REQUEST_HANGUP_FOREGROUND_RESUME_BACKGROUND: r_manage(j->t, 0x02, -1); break;
    case RIL_REQUEST_SWITCH_WAITING_OR_HOLDING_AND_ACTIVE: r_manage(j->t, 0x03, -1); break;
    case RIL_REQUEST_CONFERENCE: r_manage(j->t, 0x05, -1); break;
    case RIL_REQUEST_EXPLICIT_CALL_TRANSFER: r_manage(j->t, 0x06, -1); break;
    case RIL_REQUEST_SEPARATE_CONNECTION: r_manage(j->t, 0x04, j->i[0]); break;
    case RIL_REQUEST_SEND_USSD: r_ussd(j->t, j->a[0]); break;
    case RIL_REQUEST_SEND_SMS: case RIL_REQUEST_SEND_SMS_EXPECT_MORE: r_send_sms(j->t, j->a); break;
    case RIL_REQUEST_SET_NETWORK_SELECTION_AUTOMATIC: r_select(j->t, NULL); break;
    case RIL_REQUEST_SET_NETWORK_SELECTION_MANUAL: r_select(j->t, j->a[0]); break;
    case RIL_REQUEST_DEACTIVATE_DATA_CALL: r_deactivate(j->t, j->i[0]); break;
    case RIL_REQUEST_QUERY_AVAILABLE_NETWORKS: scan_thread(j->t); break;
    }
    free(j->a[0]); free(j->a[1]); free(j);
    return NULL;
}

static void run_async(int request, RIL_Token t, int i0, const char *a0, const char *a1)
{
    struct job *j = calloc(1, sizeof *j);
    if (!j) { COMPLETE(t, RIL_E_NO_MEMORY, NULL, 0); return; }
    j->request = request; j->t = t; j->i[0] = i0;
    j->a[0] = a0 ? strdup(a0) : NULL; j->a[1] = a1 ? strdup(a1) : NULL;
    pthread_t th; pthread_attr_t at; pthread_attr_init(&at); pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&th, &at, job_thread, j)) { free(j->a[0]); free(j->a[1]); free(j); COMPLETE(t, RIL_E_NO_MEMORY, NULL, 0); }
}

static void on_request(int request, void *data, size_t datalen, RIL_Token t)
{
    char **strs = data; int *ints = data;
    if (!s.up && request != RIL_REQUEST_GET_SIM_STATUS && request != RIL_REQUEST_RADIO_POWER &&
        request != RIL_REQUEST_SHUTDOWN) {
        COMPLETE(t, RIL_E_RADIO_NOT_AVAILABLE, NULL, 0); return;
    }
    switch (request) {
    /* radio and identity */
    case RIL_REQUEST_RADIO_POWER:
        run_async(request, t, datalen >= sizeof(int) && ints[0], NULL, NULL); break;
    case RIL_REQUEST_SHUTDOWN: run_async(request, t, 0, NULL, NULL); break;
    case RIL_REQUEST_GET_IMEI: r_identity(t, 0); break;
    case RIL_REQUEST_GET_IMEISV: r_identity(t, 1); break;
    case RIL_REQUEST_BASEBAND_VERSION: r_identity(t, 2); break;
    case RIL_REQUEST_DEVICE_IDENTITY: r_identity(t, 3); break;
    case RIL_REQUEST_GET_RADIO_CAPABILITY: {
        RIL_RadioCapability rc; memset(&rc, 0, sizeof rc);
        rc.version = RIL_RADIO_CAPABILITY_VERSION; rc.phase = RC_PHASE_CONFIGURED;
        rc.rat = RAF_GSM | RAF_GPRS | RAF_EDGE | RAF_UMTS | RAF_HSDPA | RAF_HSUPA | RAF_HSPA | RAF_HSPAP | RAF_LTE;
        snprintf(rc.logicalModemUuid, sizeof rc.logicalModemUuid, "org.floss.lm0");
        rc.status = RC_STATUS_NONE;
        COMPLETE(t, RIL_E_SUCCESS, &rc, sizeof rc); break; }
    /* SIM */
    case RIL_REQUEST_GET_SIM_STATUS:
        if (!s.up) { RIL_CardStatus_v6 r; memset(&r, 0, sizeof r); r.card_state = RIL_CARDSTATE_ABSENT;
            r.gsm_umts_subscription_app_index = r.cdma_subscription_app_index = r.ims_subscription_app_index = -1;
            COMPLETE(t, RIL_E_SUCCESS, &r, sizeof r); break; }
        r_sim_status(t); break;
    case RIL_REQUEST_SIM_IO: r_sim_io(t, data); break;
    case RIL_REQUEST_GET_IMSI: r_imsi(t); break;
    case RIL_REQUEST_ENTER_SIM_PIN: r_pin(t, 0x0026, 1, strs[0], NULL); break;
    case RIL_REQUEST_ENTER_SIM_PIN2: r_pin(t, 0x0026, 2, strs[0], NULL); break;
    case RIL_REQUEST_ENTER_SIM_PUK: r_pin(t, 0x0027, 1, strs[0], strs[1]); break;
    case RIL_REQUEST_ENTER_SIM_PUK2: r_pin(t, 0x0027, 2, strs[0], strs[1]); break;
    case RIL_REQUEST_CHANGE_SIM_PIN: r_pin(t, 0x0028, 1, strs[0], strs[1]); break;
    case RIL_REQUEST_CHANGE_SIM_PIN2: r_pin(t, 0x0028, 2, strs[0], strs[1]); break;
    case RIL_REQUEST_QUERY_FACILITY_LOCK: {
        int r = 0;
        if (strs[0] && !strcmp(strs[0], "SC")) {
            struct card c;
            if (!get_card(&c) && c.gw_idx >= 0 && c.gw_idx < c.napps) r = c.app[c.gw_idx].pin1 == 1 || c.app[c.gw_idx].pin1 == 2;
        }
        COMPLETE(t, RIL_E_SUCCESS, &r, sizeof r); break; }
    case RIL_REQUEST_SET_FACILITY_LOCK:
        if (strs[0] && !strcmp(strs[0], "SC")) r_pin(t, 0x0025, 1, strs[1] && strs[1][0] == '1' ? "1" : NULL, strs[2]);
        else COMPLETE(t, RIL_E_REQUEST_NOT_SUPPORTED, NULL, 0);
        break;
    /* network */
    case RIL_REQUEST_SIGNAL_STRENGTH: {
        struct fqmi_msg out; RIL_SignalStrength_v10 r;
        if (!req0(QMI_NAS, s.nas, 0x004F, &out, T_SHORT)) parse_signal(&out);
        fill_signal(&r); COMPLETE(t, RIL_E_SUCCESS, &r, sizeof r); break; }
    case RIL_REQUEST_VOICE_REGISTRATION_STATE: reg_state(t, 0); break;
    case RIL_REQUEST_DATA_REGISTRATION_STATE: reg_state(t, 1); break;
    case RIL_REQUEST_OPERATOR: r_operator(t); break;
    case RIL_REQUEST_VOICE_RADIO_TECH: { refresh_serving(); int r = cur_rat(); if (r == RADIO_TECH_UNKNOWN) r = RADIO_TECH_UMTS;
        COMPLETE(t, RIL_E_SUCCESS, &r, sizeof r); break; }
    case RIL_REQUEST_QUERY_NETWORK_SELECTION_MODE: r_sel_mode(t); break;
    case RIL_REQUEST_SET_NETWORK_SELECTION_AUTOMATIC:
    case RIL_REQUEST_QUERY_AVAILABLE_NETWORKS: run_async(request, t, 0, NULL, NULL); break;
    case RIL_REQUEST_SET_NETWORK_SELECTION_MANUAL: run_async(request, t, 0, data, NULL); break;
    case RIL_REQUEST_GET_PREFERRED_NETWORK_TYPE: r_get_pref(t); break;
    case RIL_REQUEST_SET_PREFERRED_NETWORK_TYPE: r_set_pref(t, ints[0]); break;
    case RIL_REQUEST_GET_CELL_INFO_LIST: r_cell_info(t, 0); break;
    case RIL_REQUEST_GET_NEIGHBORING_CELL_IDS: COMPLETE(t, RIL_E_SUCCESS, NULL, 0); break;
    case RIL_REQUEST_IMS_REGISTRATION_STATE: { int r[2] = { 0, RADIO_TECH_3GPP }; COMPLETE(t, RIL_E_SUCCESS, r, sizeof r); break; }
    /* calls */
    case RIL_REQUEST_GET_CURRENT_CALLS: r_calls(t); break;
    case RIL_REQUEST_DIAL: {
        const RIL_Dial *d = data;
        if (!d || !d->address) { COMPLETE(t, RIL_E_INVALID_ARGUMENTS, NULL, 0); break; }
        run_async(request, t, d->clir, d->address, NULL); break; }
    case RIL_REQUEST_HANGUP:
    case RIL_REQUEST_SEPARATE_CONNECTION: run_async(request, t, ints[0], NULL, NULL); break;
    case RIL_REQUEST_ANSWER:
    case RIL_REQUEST_UDUB:
    case RIL_REQUEST_HANGUP_WAITING_OR_BACKGROUND:
    case RIL_REQUEST_HANGUP_FOREGROUND_RESUME_BACKGROUND:
    case RIL_REQUEST_SWITCH_WAITING_OR_HOLDING_AND_ACTIVE:
    case RIL_REQUEST_CONFERENCE:
    case RIL_REQUEST_EXPLICIT_CALL_TRANSFER: run_async(request, t, 0, NULL, NULL); break;
    case RIL_REQUEST_LAST_CALL_FAIL_CAUSE: {
        RIL_LastCallFailCauseInfo r = { CALL_FAIL_NORMAL, NULL };
        COMPLETE(t, RIL_E_SUCCESS, &r, sizeof r); break; }
    case RIL_REQUEST_DTMF: case RIL_REQUEST_DTMF_START: r_dtmf(t, request, data); break;
    case RIL_REQUEST_DTMF_STOP: r_dtmf(t, request, NULL); break;
    case RIL_REQUEST_SET_MUTE: COMPLETE(t, RIL_E_SUCCESS, NULL, 0); break;
    case RIL_REQUEST_GET_MUTE: { int r = 0; COMPLETE(t, RIL_E_SUCCESS, &r, sizeof r); break; }
    case RIL_REQUEST_GET_CLIR: { int r[2] = { s.clir, 4 }; COMPLETE(t, RIL_E_SUCCESS, r, sizeof r); break; }
    case RIL_REQUEST_SET_CLIR: s.clir = ints[0]; COMPLETE(t, RIL_E_SUCCESS, NULL, 0); break;
    case RIL_REQUEST_QUERY_TTY_MODE: { int r = 0; COMPLETE(t, RIL_E_SUCCESS, &r, sizeof r); break; }
    case RIL_REQUEST_SEND_USSD: run_async(request, t, 0, data, NULL); break;
    case RIL_REQUEST_CANCEL_USSD: {
        struct fqmi_msg out; COMPLETE(t, qerr(req0(QMI_VOICE, s.voice, 0x003C, &out, T_SHORT)), NULL, 0); break; }
    /* SMS */
    case RIL_REQUEST_SEND_SMS: case RIL_REQUEST_SEND_SMS_EXPECT_MORE:
        run_async(request, t, 0, strs[0], strs[1]); break;
    case RIL_REQUEST_SMS_ACKNOWLEDGE: r_sms_ack(t, ints[0], datalen >= 2 * sizeof(int) ? ints[1] : 0); break;
    case RIL_REQUEST_GET_SMSC_ADDRESS: r_smsc(t); break;
    case RIL_REQUEST_REPORT_SMS_MEMORY_STATUS: COMPLETE(t, RIL_E_SUCCESS, NULL, 0); break;
    /* data */
    case RIL_REQUEST_SETUP_DATA_CALL: {
        struct setup_args *a = calloc(1, sizeof *a);
        if (!a) { COMPLETE(t, RIL_E_NO_MEMORY, NULL, 0); break; }
        int n = datalen / sizeof(char *);
        a->t = t;
        if (n > 2 && strs[2]) snprintf(a->apn, sizeof a->apn, "%s", strs[2]);
        if (n > 3 && strs[3]) snprintf(a->user, sizeof a->user, "%s", strs[3]);
        if (n > 4 && strs[4]) snprintf(a->pass, sizeof a->pass, "%s", strs[4]);
        a->auth = n > 5 && strs[5] ? atoi(strs[5]) : 0;
        snprintf(a->proto, sizeof a->proto, "%s", n > 6 && strs[6] ? strs[6] : "IP");
        pthread_t th; pthread_attr_t at; pthread_attr_init(&at); pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
        if (pthread_create(&th, &at, setup_thread, a)) { free(a); COMPLETE(t, RIL_E_NO_MEMORY, NULL, 0); }
        break; }
    case RIL_REQUEST_DEACTIVATE_DATA_CALL: run_async(request, t, strs[0] ? atoi(strs[0]) : -1, NULL, NULL); break;
    case RIL_REQUEST_DATA_CALL_LIST: data_list(t, 0); break;
    case RIL_REQUEST_SET_INITIAL_ATTACH_APN:
    case RIL_REQUEST_SET_DATA_PROFILE:
    case RIL_REQUEST_ALLOW_DATA:
    /* settings with nothing to do on this modem */
    case RIL_REQUEST_SCREEN_STATE:
    case RIL_REQUEST_SEND_DEVICE_STATE:
    case RIL_REQUEST_SET_UNSOLICITED_RESPONSE_FILTER:
    case RIL_REQUEST_SET_UNSOL_CELL_INFO_LIST_RATE:
    case RIL_REQUEST_SET_LOCATION_UPDATES:
    case RIL_REQUEST_SET_SUPP_SVC_NOTIFICATION:
    case RIL_REQUEST_SET_TTY_MODE:
    case RIL_REQUEST_REPORT_STK_SERVICE_IS_RUNNING:
    case RIL_REQUEST_SET_BAND_MODE:
    case RIL_REQUEST_GSM_SMS_BROADCAST_ACTIVATION:
    case RIL_REQUEST_GSM_SET_BROADCAST_SMS_CONFIG:
        COMPLETE(t, RIL_E_SUCCESS, NULL, 0); break;
    default:
        COMPLETE(t, RIL_E_REQUEST_NOT_SUPPORTED, NULL, 0);
    }
}

static RIL_RadioState on_state(void)
{
    if (!s.up || s.mode < 0) return RADIO_STATE_UNAVAILABLE;
    return s.mode == 0 ? RADIO_STATE_ON : RADIO_STATE_OFF;
}

static int on_supports(int code) { (void)code; return 1; }
static void on_cancel(RIL_Token t) { (void)t; }
static const char *get_version(void) { return "floss-ril 1.0 (QMI over fqmuxd)"; }

static const RIL_RadioFunctions funcs = {
    RIL_VERSION, on_request, on_state, on_supports, on_cancel, get_version
};

static void logfn(const char *fmt, ...)
{
    va_list ap; va_start(ap, fmt);
    __android_log_vprint(ANDROID_LOG_DEBUG, "floss_ril_qmi", fmt, ap);
    va_end(ap);
}

__attribute__((visibility("default"))) const RIL_RadioFunctions *RIL_Init(const struct RIL_Env *e, int argc, char **argv)
{
    (void)argc; (void)argv;
    env = e;
    fqmi_log = logfn;
    pthread_t th; pthread_attr_t at; pthread_attr_init(&at); pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    pthread_create(&th, &at, link_thread, NULL);
    LOGI("%s", get_version());
    return &funcs;
}
