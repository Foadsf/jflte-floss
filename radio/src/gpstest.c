/*
 * gpstest.c - drive the FLOSS GPS HAL directly for N seconds. Prints counts,
 * C/N0 and fix accuracy only: never coordinates (the phone is at home).
 * Usage: gpstest /path/gps.msm8960.so SECONDS
 * SPDX-License-Identifier: GPL-2.0-only
 */
#include <dlfcn.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <hardware/gps.h>

static int fixes, sv_reports, nmea_n, utc_req, xtra_req, max_used, max_vis;
static float best_acc = 1e9, max_cn0;
static time_t t0, first_fix;
static void loc_cb(GpsLocation *l) { fixes++; if (!first_fix) first_fix = time(NULL); if (l->accuracy < best_acc) best_acc = l->accuracy;
    if (fixes <= 3 || fixes % 10 == 0) printf("fix %d at +%lds: acc %.1f m flags 0x%x alt %s speed %s\n", fixes, (long)(time(NULL) - t0), l->accuracy, l->flags,
        l->flags & GPS_LOCATION_HAS_ALTITUDE ? "yes" : "no", l->flags & GPS_LOCATION_HAS_SPEED ? "yes" : "no"); }
static void status_cb(GpsStatus *s) { printf("status %d\n", s->status); }
static void sv_cb(GpsSvStatus *s) {}
static void gsv_cb(GnssSvStatus *s) {
    sv_reports++; int used = 0, vis = s->num_svs, gps = 0, glo = 0; float best = 0;
    for (int i = 0; i < s->num_svs; i++) { GnssSvInfo *v = &s->gnss_sv_list[i]; if (v->flags & GNSS_SV_FLAGS_USED_IN_FIX) used++; if (v->c_n0_dbhz > best) best = v->c_n0_dbhz;
        if (v->constellation == GNSS_CONSTELLATION_GPS) gps++; if (v->constellation == GNSS_CONSTELLATION_GLONASS) glo++; }
    if (used > max_used) max_used = used; if (vis > max_vis) max_vis = vis; if (best > max_cn0) max_cn0 = best;
    if (sv_reports % 10 == 1) printf("sv +%lds: %d visible (gps %d glonass %d), %d tracked, best C/N0 %.1f dB-Hz\n", (long)(time(NULL) - t0), vis, gps, glo, used, best);
}
static void nmea_cb(GpsUtcTime t, const char *s, int n) { nmea_n++; }
static void cap_cb(uint32_t c) { printf("capabilities 0x%x\n", c); }
static void wl(void) {}
static pthread_t ct(const char *name, void (*start)(void *), void *arg) { pthread_t t; pthread_create(&t, NULL, (void *(*)(void *))start, arg); return t; }
static void utc_cb(void) { utc_req++; }
static void sysinfo_cb(const GnssSystemInfo *i) {}
static void xtra_cb(void) { xtra_req++; printf("XTRA download requested\n"); }

int main(int argc, char **argv)
{
    void *h = dlopen(argv[1], RTLD_NOW);
    if (!h) { printf("dlopen: %s\n", dlerror()); return 1; }
    struct hw_module_t *m = dlsym(h, HAL_MODULE_INFO_SYM_AS_STR);
    struct hw_device_t *d; m->methods->open(m, GPS_HARDWARE_MODULE_ID, &d);
    const GpsInterface *gi = ((struct gps_device_t *)d)->get_gps_interface((struct gps_device_t *)d);
    static GpsCallbacks cb = { sizeof cb, loc_cb, status_cb, sv_cb, nmea_cb, cap_cb, wl, wl, ct, utc_cb, sysinfo_cb, gsv_cb };
    t0 = time(NULL);
    printf("init %d\n", gi->init(&cb));
    const GpsXtraInterface *x = gi->get_extension(GPS_XTRA_INTERFACE);
    static GpsXtraCallbacks xc = { xtra_cb, ct };
    if (x) x->init(&xc);
    if (argc > 3 && x) {
        FILE *f = fopen(argv[3], "rb"); static char xb[400000]; int n = f ? (int)fread(xb, 1, sizeof xb, f) : 0; if (f) fclose(f);
        struct timespec a, b; clock_gettime(CLOCK_MONOTONIC, &a);
        int r = x->inject_xtra_data(xb, n);
        clock_gettime(CLOCK_MONOTONIC, &b);
        printf("inject xtra %d bytes: %d in %ld ms\n", n, r, (long)((b.tv_sec - a.tv_sec) * 1000 + (b.tv_nsec - a.tv_nsec) / 1000000));
    }
    struct timespec rt, bt; clock_gettime(CLOCK_REALTIME, &rt); clock_gettime(CLOCK_BOOTTIME, &bt);
    printf("inject time %d\n", gi->inject_time(rt.tv_sec * 1000LL + rt.tv_nsec / 1000000, bt.tv_sec * 1000LL + bt.tv_nsec / 1000000, 500));
    gi->set_position_mode(GPS_POSITION_MODE_STANDALONE, GPS_POSITION_RECURRENCE_PERIODIC, 1000, 0, 0);
    printf("start %d\n", gi->start());
    int secs = argc > 2 ? atoi(argv[2]) : 60;
    sleep(secs);
    gi->stop(); gi->cleanup();
    printf("summary %ds: fixes %d (first at +%lds) best acc %.1f m; sv reports %d, max visible %d, max tracked %d, best C/N0 %.1f; nmea %d; utc requests %d; xtra requests %d\n",
        secs, fixes, first_fix ? (long)(first_fix - t0) : -1L, fixes ? best_acc : -1, sv_reports, max_vis, max_used, max_cn0, nmea_n, utc_req, xtra_req);
    return 0;
}
