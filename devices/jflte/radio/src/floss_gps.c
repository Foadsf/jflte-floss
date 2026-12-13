/*
 * floss_gps.c - FLOSS GPS HAL (gps.msm8960.so, legacy GpsInterface) for the
 * GT-I9505. Talks QMI LOC 2.0 on the MDM9215 through the FLOSS fqmuxd socket
 * /dev/socket/qmux_gps/qmux_connect_socket (the hal_gnss SELinux domain may
 * connect to qmuxd sockets). Replaces the LineageOS loc_eng HAL and the
 * proprietary libloc_api_v02 / libloc_ds_api / QCCI libraries.
 *
 * Wire formats: message ids and TLVs from location_service_v02.{h,c}
 * (Code Aurora Forum, BSD-3-Clause; CM11 hardware/qcom/gps, loc_api/loc_api_v02) and
 * libqmi data/qmi-service-loc.json. QMI LOC answers every request with a
 * plain response and then an indication carrying the outcome.
 * Supported: standalone fixes with XTRA (predicted orbits) assistance, time and
 * coarse location injection, SV status, NMEA. No SUPL/MS-assisted mode.
 * SPDX-License-Identifier: GPL-2.0-only
 */
#include "fqmi.h"
#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <android/log.h>
#include <hardware/gps.h>

#define TAG "floss_gps"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, TAG, __VA_ARGS__)
#define LOGW(...) __android_log_print(ANDROID_LOG_WARN, TAG, __VA_ARGS__)
#define SOCK "/dev/socket/qmux_gps/qmux_connect_socket"

enum {
    LOC_REG_EVENTS = 0x0021, LOC_START = 0x0022, LOC_STOP = 0x0023,
    LOC_IND_POSITION = 0x0024, LOC_IND_SV = 0x0025, LOC_IND_NMEA = 0x0026,
    LOC_IND_INJECT_TIME_REQ = 0x0028, LOC_IND_XTRA_REQ = 0x0029, LOC_IND_ENGINE = 0x002B,
    LOC_IND_FIX_SESSION = 0x002C, LOC_INJECT_XTRA = 0x0035, LOC_INJECT_UTC = 0x0038,
    LOC_INJECT_POS = 0x0039, LOC_DELETE_ASSIST = 0x0044, LOC_SET_OPMODE = 0x004A,
};
#define EV_MASK (0x1 | 0x2 | 0x4 | 0x10 | 0x20 | 0x80 | 0x100)   /* pos, sv, nmea, time req, xtra req, engine, session */

static void qlog(const char *fmt, ...) { va_list ap; va_start(ap, fmt); __android_log_vprint(ANDROID_LOG_WARN, TAG, fmt, ap); va_end(ap); }

static struct {
    pthread_mutex_t lock;
    pthread_cond_t ind_cond;
    GpsCallbacks cb;
    GpsXtraCallbacks xcb;
    struct fqmi q;
    int up, cid, inited, running, link_lost, opened;
    uint32_t min_interval;
    pthread_t keeper;
    /* last indication waited for (inject xtra / utc) */
    uint16_t want_ind; int ind_status, ind_seen; uint16_t ind_part;
    int64_t last_validity_start; int last_validity_hours;
} g = { .lock = PTHREAD_MUTEX_INITIALIZER, .ind_cond = PTHREAD_COND_INITIALIZER, .min_interval = 1000 };

static int64_t utc_ms(void) { struct timespec t; clock_gettime(CLOCK_REALTIME, &t); return t.tv_sec * 1000LL + t.tv_nsec / 1000000; }
static int64_t elapsed_ms(void) { struct timespec t; clock_gettime(CLOCK_BOOTTIME, &t); return t.tv_sec * 1000LL + t.tv_nsec / 1000000; }
static double get_d(const struct fqmi_msg *m, uint8_t t, int *ok)
{ uint16_t l; const uint8_t *p = fqmi_get(m, t, &l); double d = 0; *ok = p && l == 8; if (*ok) memcpy(&d, p, 8); return d; }
static float get_f(const struct fqmi_msg *m, uint8_t t, int *ok)
{ uint16_t l; const uint8_t *p = fqmi_get(m, t, &l); float f = 0; *ok = p && l == 4; if (*ok) memcpy(&f, p, 4); return f; }

static int loc_req(uint16_t id, const struct fqmi_msg *req)
{
    struct fqmi_msg rsp;
    if (!g.up) return -ENOTCONN;
    int rc = fqmi_request(&g.q, QMI_LOC, g.cid, id, req, &rsp, 5000);
    if (rc) LOGW("LOC 0x%04x: %d", id, rc);
    if (rc == 7) {                                      /* invalid client id: the modem lost our client */
        pthread_mutex_lock(&g.lock); g.up = 0; g.link_lost = 1; pthread_cond_broadcast(&g.ind_cond); pthread_mutex_unlock(&g.lock);
    }
    return rc;
}

/* send a request whose outcome arrives as an indication with the same id */
static int loc_req_wait_ind(uint16_t id, const struct fqmi_msg *req, int timeout_ms, uint16_t *part)
{
    pthread_mutex_lock(&g.lock); g.want_ind = id; g.ind_seen = 0; pthread_mutex_unlock(&g.lock);
    int rc = loc_req(id, req);
    if (rc) return rc;
    struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += timeout_ms / 1000; ts.tv_nsec += (timeout_ms % 1000) * 1000000L;
    if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }
    pthread_mutex_lock(&g.lock);
    while (!g.ind_seen && rc == 0) if (pthread_cond_timedwait(&g.ind_cond, &g.lock, &ts) == ETIMEDOUT) rc = -ETIMEDOUT;
    if (!rc) { rc = g.ind_status; if (part) *part = g.ind_part; }
    g.want_ind = 0;
    pthread_mutex_unlock(&g.lock);
    return rc;
}

static unsigned pos_status_count[8];
static void report_position(const struct fqmi_msg *m)
{
    uint32_t st = 0xff; fqmi_get_u32(m, 0x01, &st);
    pos_status_count[st < 7 ? st : 7]++;
    int oklat, oklon, ok;
    GpsLocation loc; memset(&loc, 0, sizeof loc); loc.size = sizeof loc;
    loc.latitude = get_d(m, 0x10, &oklat); loc.longitude = get_d(m, 0x11, &oklon);
    if (st == 1 && oklat && oklon) { pos_status_count[7]++; float a = get_f(m, 0x12, &ok); if (ok && a < 50) pos_status_count[6]++; }
    if (st != 0 || !oklat || !oklon) return;          /* only final, successful fixes */
    loc.flags = GPS_LOCATION_HAS_LAT_LONG;
    float acc = get_f(m, 0x12, &ok); if (ok) { loc.accuracy = acc; loc.flags |= GPS_LOCATION_HAS_ACCURACY; }
    float alt = get_f(m, 0x1A, &ok); if (ok) { loc.altitude = alt; loc.flags |= GPS_LOCATION_HAS_ALTITUDE; }
    float spd = get_f(m, 0x18, &ok); if (ok) { loc.speed = spd; loc.flags |= GPS_LOCATION_HAS_SPEED; }
    float hdg = get_f(m, 0x20, &ok); if (ok) { loc.bearing = hdg; loc.flags |= GPS_LOCATION_HAS_BEARING; }
    uint16_t l; const uint8_t *t = fqmi_get(m, 0x25, &l);
    if (t && l == 8) { uint64_t ms; memcpy(&ms, t, 8); loc.timestamp = (GpsUtcTime)ms; } else loc.timestamp = utc_ms();
    if (g.cb.acquire_wakelock_cb) g.cb.acquire_wakelock_cb();
    if (g.cb.location_cb) g.cb.location_cb(&loc);
    if (g.cb.release_wakelock_cb) g.cb.release_wakelock_cb();
}

static void report_sv(const struct fqmi_msg *m)
{
    uint16_t l; const uint8_t *p = fqmi_get(m, 0x10, &l);
    GnssSvStatus s; memset(&s, 0, sizeof s); s.size = sizeof s;
    if (p && l >= 1) {
        int n = p[0]; const uint8_t *e = p + 1;
        for (int i = 0; i < n && e + 28 <= p + l && s.num_svs < GNSS_MAX_SVS; i++, e += 28) {
            uint32_t valid = fqmi_le32(e), sys = fqmi_le32(e + 4), svst = fqmi_le32(e + 11);
            uint16_t id = fqmi_le16(e + 8); uint8_t info = e[15];
            float el, az, snr; memcpy(&el, e + 16, 4); memcpy(&az, e + 20, 4); memcpy(&snr, e + 24, 4);
            if (!(valid & 1) || !(valid & 2) || !id) continue;
            GnssSvInfo *v = &s.gnss_sv_list[s.num_svs];
            v->size = sizeof *v; v->svid = id;
            switch (sys) {
            case 1: v->constellation = GNSS_CONSTELLATION_GPS; break;
            case 3: v->constellation = GNSS_CONSTELLATION_SBAS; break;
            case 5: v->constellation = GNSS_CONSTELLATION_GLONASS; if (id > 64) v->svid = id - 64; break;
            case 2: v->constellation = GNSS_CONSTELLATION_GALILEO; if (id > 300) v->svid = id - 300; break;
            case 4: v->constellation = GNSS_CONSTELLATION_BEIDOU; if (id > 200) v->svid = id - 200; break;
            default: continue;
            }
            v->c_n0_dbhz = (valid & 0x80) ? snr : 0;
            v->elevation = (valid & 0x20) ? el : 0;
            v->azimuth = (valid & 0x40) ? az : 0;
            v->flags = 0;
            if (valid & 0x10) { if (info & 1) v->flags |= GNSS_SV_FLAGS_HAS_EPHEMERIS_DATA; if (info & 2) v->flags |= GNSS_SV_FLAGS_HAS_ALMANAC_DATA; }
            if ((valid & 0x08) && svst == 3) v->flags |= GNSS_SV_FLAGS_USED_IN_FIX;   /* TRACK, as the CAF adapter */
            s.num_svs++;
        }
    }
    if (g.cb.gnss_sv_status_cb) g.cb.gnss_sv_status_cb(&s);
}

static void report_nmea(const struct fqmi_msg *m)
{
    /* the HIDL wrapper (Gnss::nmeaCb -> hidl_string::setToExternal) requires
     * data[length] == '\0': hand over a terminated copy of each sentence */
    uint16_t l; const uint8_t *p = fqmi_get(m, 0x01, &l);
    if (!p || !g.cb.nmea_cb) return;
    const char *s = memchr(p, '$', l), *end = (const char *)p + l;
    while (s && s < end) {
        const char *e = s + 1;
        while (e < end && *e != '$' && *e != '\r' && *e != '\n' && *e) e++;
        int n = e - s;
        if (n > 1 && n < 256) {
            char buf[256]; memcpy(buf, s, n); buf[n] = 0;
            g.cb.nmea_cb(utc_ms(), buf, n);
        }
        s = memchr(e, '$', end - e);
    }
}

static void on_ind(void *ctx, const struct fqmi_msg *m)
{
    if (!m) { pthread_mutex_lock(&g.lock); g.up = 0; g.link_lost = 1; pthread_cond_broadcast(&g.ind_cond); pthread_mutex_unlock(&g.lock); return; }
    if (m->svc != QMI_LOC) return;
    switch (m->id) {
    case LOC_IND_POSITION: report_position(m); break;
    case LOC_IND_SV: report_sv(m); break;
    case LOC_IND_NMEA: report_nmea(m); break;
    case LOC_IND_INJECT_TIME_REQ: if (g.cb.request_utc_time_cb) g.cb.request_utc_time_cb(); break;
    case LOC_IND_XTRA_REQ: {
        uint16_t l; const uint8_t *a = fqmi_get(m, 0x01, &l);
        if (a && l >= 6) LOGI("modem requests XTRA data: max file %u bytes, max part %u", fqmi_le32(a), fqmi_le16(a + 4));
        const uint8_t *sv = fqmi_get(m, 0x10, &l);
        if (sv && l) { char t[300]; int k = 0; for (int i = 0; i < l && k < 299; i++) t[k++] = sv[i] >= 32 && sv[i] < 127 ? sv[i] : ' '; t[k] = 0; LOGI("modem XTRA servers: %s", t); }
    }
        if (g.xcb.download_request_cb) g.xcb.download_request_cb(); break;
    case LOC_IND_ENGINE: { uint32_t e = 0; fqmi_get_u32(m, 0x01, &e);
        if (g.cb.status_cb) { GpsStatus s = { sizeof s, e == 1 ? GPS_STATUS_ENGINE_ON : GPS_STATUS_ENGINE_OFF }; g.cb.status_cb(&s); } break; }
    case LOC_IND_FIX_SESSION: break;
    default: {
        pthread_mutex_lock(&g.lock);
        if (g.want_ind == m->id) {
            uint32_t st = 0xffffffff; fqmi_get_u32(m, 0x01, &st);
            g.ind_status = st; g.ind_part = 0;
            if (m->id == 0x0037) { uint16_t l; const uint8_t *v = fqmi_get(m, 0x10, &l); g.last_validity_hours = -1;
                if (v && l >= 10) { uint64_t t; memcpy(&t, v, 8); g.last_validity_start = (int64_t)t; g.last_validity_hours = fqmi_le16(v + 8); } }
            else fqmi_get_u16(m, 0x10, &g.ind_part);
            g.ind_seen = 1; pthread_cond_broadcast(&g.ind_cond);
        }
        pthread_mutex_unlock(&g.lock);
    } }
}

static int start_session(void)
{
    struct fqmi_msg r; fqmi_init_msg(&r);
    fqmi_put_u8(&r, 0x01, 1);                 /* session id */
    fqmi_put_u32(&r, 0x10, 1);                /* periodic */
    fqmi_put_u32(&r, 0x11, 3);                /* high accuracy */
    fqmi_put_u32(&r, 0x12, 1);                /* intermediate reports on */
    fqmi_put_u32(&r, 0x13, g.min_interval ? g.min_interval : 1000);
    return loc_req(LOC_START, &r);
}

static int link_up(void)
{
    int rc = fqmi_open(&g.q, SOCK, on_ind, NULL);
    if (rc) return rc;
    g.opened = 1;
    int cid = fqmi_alloc_cid(&g.q, QMI_LOC);
    if (cid < 0) { fqmi_close(&g.q); g.opened = 0; return cid; }
    g.cid = cid; g.up = 1; g.link_lost = 0;
    struct fqmi_msg r; fqmi_init_msg(&r);
    uint8_t mask[8] = { EV_MASK & 0xff, (EV_MASK >> 8) & 0xff };
    fqmi_put(&r, 0x01, mask, 8);
    if ((rc = loc_req(LOC_REG_EVENTS, &r))) return rc;
    fqmi_init_msg(&r); fqmi_put_u32(&r, 0x01, 4);   /* standalone */
    loc_req_wait_ind(LOC_SET_OPMODE, &r, 3000, NULL);
    LOGI("LOC client %d ready", cid);
    return 0;
}

static void link_down(void)
{
    if (g.up) fqmi_release_cid(&g.q, QMI_LOC, g.cid);
    if (g.opened) fqmi_close(&g.q);
    g.up = 0; g.opened = 0;
}

/* reconnects after the daemon or the modem restarted */
static void keeper(void *arg)
{
    for (;;) {
        sleep(2);
        pthread_mutex_lock(&g.lock); int lost = g.link_lost, inited = g.inited; pthread_mutex_unlock(&g.lock);
        if (!inited) return;
        if (!lost) continue;
        if (g.opened) { fqmi_close(&g.q); g.opened = 0; }
        if (link_up()) continue;
        LOGI("LOC link restored");
        if (g.running) start_session();
        if (g.cb.request_utc_time_cb) g.cb.request_utc_time_cb();
    }
}
static void *keeper_pt(void *a) { keeper(a); return NULL; }

static int gps_init(GpsCallbacks *cb)
{
    if (g.inited) return 0;
    memset(&g.cb, 0, sizeof g.cb);
    memcpy(&g.cb, cb, cb->size < sizeof g.cb ? cb->size : sizeof g.cb);
    fqmi_log = qlog;
    int rc = -1;
    for (int i = 0; i < 20 && (rc = link_up()); i++) usleep(250000);
    if (rc) { LOGW("init: LOC link: %d (retrying in background)", rc); g.link_lost = 1; }
    g.inited = 1;
    if (g.cb.set_capabilities_cb) g.cb.set_capabilities_cb(GPS_CAPABILITY_SCHEDULING | GPS_CAPABILITY_ON_DEMAND_TIME);
    if (g.cb.create_thread_cb) g.keeper = g.cb.create_thread_cb("floss_gps_keeper", keeper, NULL);
    else pthread_create(&g.keeper, NULL, keeper_pt, NULL);
    return 0;
}

static int gps_start(void)
{
    g.running = 1;
    int rc = start_session();
    if (g.cb.status_cb) { GpsStatus s = { sizeof s, GPS_STATUS_SESSION_BEGIN }; g.cb.status_cb(&s); }
    LOGI("start (interval %u ms): %d", g.min_interval, rc);
    return 0;
}

static int gps_stop(void)
{
    g.running = 0;
    struct fqmi_msg r; fqmi_init_msg(&r); fqmi_put_u8(&r, 0x01, 1);
    int rc = loc_req(LOC_STOP, &r);
    if (g.cb.status_cb) { GpsStatus s = { sizeof s, GPS_STATUS_SESSION_END }; g.cb.status_cb(&s); }
    LOGI("stop: %d (position reports: success %u, in progress %u, other %u)", rc, pos_status_count[0], pos_status_count[1],
         pos_status_count[2] + pos_status_count[3] + pos_status_count[4] + pos_status_count[5]);
    LOGI("in-progress reports with position: %u, of those accuracy < 50 m: %u", pos_status_count[7], pos_status_count[6]);
    return 0;
}

static void gps_cleanup(void)
{
    if (g.running) gps_stop();
    pthread_mutex_lock(&g.lock); g.inited = 0; pthread_mutex_unlock(&g.lock);
    link_down();
}

static int gps_inject_time(GpsUtcTime time, int64_t ref, int unc)
{
    struct fqmi_msg r; fqmi_init_msg(&r);
    uint64_t t = (uint64_t)(time + (elapsed_ms() - ref));
    fqmi_put(&r, 0x01, &t, 8);
    fqmi_put_u32(&r, 0x02, unc > 0 ? (uint32_t)unc : 1000);
    int rc = loc_req_wait_ind(LOC_INJECT_UTC, &r, 3000, NULL);
    LOGI("inject time (unc %d ms): %d", unc, rc);
    return rc ? -1 : 0;
}

static int gps_inject_location(double lat, double lon, float acc)
{
    struct fqmi_msg r; fqmi_init_msg(&r);
    fqmi_put(&r, 0x10, &lat, 8); fqmi_put(&r, 0x11, &lon, 8); fqmi_put(&r, 0x12, &acc, 4);
    fqmi_put_u8(&r, 0x13, 68);                         /* 1-sigma circular confidence */
    uint64_t now = utc_ms(); fqmi_put(&r, 0x1B, &now, 8);
    int rc = loc_req_wait_ind(LOC_INJECT_POS, &r, 3000, NULL);
    LOGI("inject location (acc %.0f m): %d", acc, rc);
    return rc ? -1 : 0;
}

static void gps_delete_aiding_data(GpsAidingData flags)
{
    /* qmiLocDeleteGnssDataMaskT (location_service_v02.h). Ephemeris and almanac
     * are deleted per SV in QMI LOC; for those the whole database is deleted. */
    struct fqmi_msg r; fqmi_init_msg(&r);
    int all = flags == GPS_DELETE_ALL || (flags & (GPS_DELETE_EPHEMERIS | GPS_DELETE_ALMANAC));
    fqmi_put_u8(&r, 0x01, all);
    if (!all) {
        uint64_t mask = 0;
        if (flags & GPS_DELETE_POSITION) mask |= 0x400;
        if (flags & GPS_DELETE_TIME) mask |= 0x800 | 0x4 | 0x40;
        if (flags & GPS_DELETE_IONO) mask |= 0x1000;
        if (flags & GPS_DELETE_UTC) mask |= 0x2000;
        if (flags & GPS_DELETE_SVDIR) mask |= 0x1 | 0x10;
        if (flags & GPS_DELETE_SVSTEER) mask |= 0x2 | 0x20;
        if (flags & GPS_DELETE_SADATA) mask |= 0x8000;
        if (flags & GPS_DELETE_RTI) mask |= 0x10000;
        fqmi_put(&r, 0x11, &mask, 8);
    }
    LOGI("delete aiding data 0x%x: %d", flags, loc_req_wait_ind(LOC_DELETE_ASSIST, &r, 3000, NULL));
}

static int gps_set_position_mode(GpsPositionMode mode, GpsPositionRecurrence rec, uint32_t min_interval,
                                 uint32_t acc, uint32_t t)
{
    g.min_interval = min_interval ? min_interval : 1000;
    LOGI("position mode %d recurrence %d interval %u", mode, rec, min_interval);
    if (g.running) start_session();
    return 0;
}

static void log_xtra_validity(void);
static int xtra_init(GpsXtraCallbacks *cb) { g.xcb = *cb; return 0; }

static int xtra_inject(char *data, int len)
{
    if (len <= 0) return -1;
    int parts = (len - 1) / 1024 + 1;
    for (int part = 1; part <= parts; part++) {
        int off = (part - 1) * 1024, n = len - off < 1024 ? len - off : 1024;
        struct fqmi_msg r; fqmi_init_msg(&r);
        fqmi_put_u32(&r, 0x01, len);
        fqmi_put_u16(&r, 0x02, parts);
        fqmi_put_u16(&r, 0x03, part);
        uint8_t buf[2 + 1024]; buf[0] = n & 0xff; buf[1] = n >> 8; memcpy(buf + 2, data + off, n);
        fqmi_put(&r, 0x04, buf, 2 + n);                /* 16-bit length-prefixed byte array */
        fqmi_put_u32(&r, 0x10, 0);                     /* XTRA format */
        uint16_t got = 0;
        int rc = loc_req_wait_ind(LOC_INJECT_XTRA, &r, 5000, &got);
        if (rc) { LOGW("XTRA part %d/%d: %d", part, parts, rc); log_xtra_validity(); return -1; }
    }
    LOGI("XTRA injected: %d bytes in %d parts", len, parts);
    log_xtra_validity();
    return 0;
}

/* log how long the modem considers its predicted orbits valid */
static void log_xtra_validity(void)
{
    struct fqmi_msg r; fqmi_init_msg(&r);
    pthread_mutex_lock(&g.lock); g.want_ind = 0x0037; g.ind_seen = 0; pthread_mutex_unlock(&g.lock);
    int rc = loc_req(0x0037, &r);
    struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts); ts.tv_sec += 3;
    pthread_mutex_lock(&g.lock);
    while (!rc && !g.ind_seen) if (pthread_cond_timedwait(&g.ind_cond, &g.lock, &ts) == ETIMEDOUT) rc = -ETIMEDOUT;
    pthread_mutex_unlock(&g.lock);
    if (rc) { LOGW("XTRA validity query: %d", rc); return; }
    if (g.last_validity_hours >= 0)
        LOGI("XTRA validity: status %d, start %lld (modem time base), %d hours", g.ind_status,
             (long long)g.last_validity_start, g.last_validity_hours);
    else LOGI("XTRA validity: status %d, no validity info", g.ind_status);
}

static const GpsXtraInterface xtra_if = { sizeof(GpsXtraInterface), xtra_init, xtra_inject };

static const void *gps_get_extension(const char *name)
{
    if (!strcmp(name, GPS_XTRA_INTERFACE)) return &xtra_if;
    return NULL;
}

static const GpsInterface gps_if = {
    sizeof(GpsInterface), gps_init, gps_start, gps_stop, gps_cleanup, gps_inject_time,
    gps_inject_location, gps_delete_aiding_data, gps_set_position_mode, gps_get_extension,
};

static const GpsInterface *get_gps_interface(struct gps_device_t *dev) { return &gps_if; }

static int open_gps(const struct hw_module_t *module, const char *id, struct hw_device_t **dev)
{
    struct gps_device_t *d = calloc(1, sizeof *d);
    if (!d) return -ENOMEM;
    d->common.tag = HARDWARE_DEVICE_TAG;
    d->common.version = 0;
    d->common.module = (struct hw_module_t *)module;
    d->get_gps_interface = get_gps_interface;
    *dev = (struct hw_device_t *)d;
    return 0;
}

static struct hw_module_methods_t gps_methods = { .open = open_gps };

__attribute__((visibility("default"))) struct hw_module_t HAL_MODULE_INFO_SYM = {
    .tag = HARDWARE_MODULE_TAG,
    .module_api_version = 1,
    .hal_api_version = 0,
    .id = GPS_HARDWARE_MODULE_ID,
    .name = "FLOSS QMI LOC GPS (GT-I9505)",
    .author = "FLOSS jflte",
    .methods = &gps_methods,
};
