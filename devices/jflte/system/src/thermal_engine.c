/*
 * thermal_engine.c - FLOSS thermal mitigation daemon for jflte (APQ8064).
 *
 * Reads the device's own /vendor/etc/thermal-engine-8064ab.conf (a plain-text
 * config, monitor algorithm only) and applies it:
 *   - per section: level rises when temp >= thresholds[l], falls when
 *     temp < thresholds_clr[l] (hysteresis);
 *   - "cpu" actions: CPU max-frequency cap = min over all active sections;
 *     with no active section the cap is lifted to cpuinfo_max_freq;
 *   - "shutdown": if a section stays at a shutdown level for action_info ms,
 *     sync() + reboot(POWER_OFF) (SELinux grants thermal-engine sys_boot);
 *   - "battery" (charge-current mitigation) is NOT implemented: logged once.
 * Sensors: "cpuN" -> max of all tsens_tz_sensor* zones (the per-core tsens
 * mapping is not established; max is the conservative choice; the kernel's
 * msm_thermal uses tsens 7 for its own 70/80 degC limits). Any other name is
 * matched against /sys/class/thermal/thermal_zone<N>/type.
 * Cores are not forced online (hotplug is not this daemon's job).
 *
 * Test mode: thermal-engine -t <file> [-n]
 *   -t: read the temperature (mC or degC) for every sensor from <file>
 *   -n: never power off (log "would shut down" instead)
 *
 * Replaces an earlier version, which logged "loaded config" without parsing it,
 * never lifted a cap once applied, and only logged at 110 degC.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "wp2_min.h"

extern int __android_log_print(int prio, const char *tag, const char *fmt, ...);
extern int nanosleep(const void *req, void *rem);
extern void sync(void);
extern int reboot(int cmd);
extern long strtol(const char *nptr, char **endptr, int base);
extern int getopt(int argc, char * const argv[], const char *optstring);
extern char *optarg;
extern char *strstr(const char *h, const char *n);

#define TAG "thermal-engine"
#define LOGI(...) __android_log_print(4, TAG, __VA_ARGS__)
#define LOGW(...) __android_log_print(5, TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(6, TAG, __VA_ARGS__)

#define CONF_PATH     "/vendor/etc/thermal-engine-8064ab.conf"
#define CONF_FALLBACK "/vendor/etc/thermal-engine.conf"
#define MAX_SEC   16
#define MAX_LVL   12
#define MAX_ZONES 32
#define NCPU      4
#define LINUX_REBOOT_CMD_POWER_OFF 0x4321FEDC

enum { ACT_NONE = 0, ACT_CPU = 1, ACT_SHUTDOWN = 2 };

struct section {
    char name[32];
    char sensor[32];
    int nthr, nclr, nact, ninfo;
    long thr[MAX_LVL], clr[MAX_LVL];
    int act[MAX_LVL];
    int battery[MAX_LVL];
    long info[MAX_LVL];
    int level;            /* -1 = clear */
    long at_level_ms;     /* time spent at a shutdown level */
};

static struct section g_sec[MAX_SEC];
static int g_nsec;
static int g_tsens_zone[MAX_ZONES], g_ntsens;
static const char *g_test_file;
static int g_no_poweroff;

struct ts { int64_t s, ns; };
static void msleep(int ms) { struct ts t = { ms / 1000, (int64_t)(ms % 1000) * 1000000LL }; nanosleep(&t, NULL); }

static int is_space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

static long read_long(const char *path)
{
    char buf[32];
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) return -1;
    buf[n] = 0;
    return strtol(buf, NULL, 10);
}

static int read_str(const char *path, char *out, int cap)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    ssize_t n = read(fd, out, (size_t)cap - 1);
    close(fd);
    if (n <= 0) return -1;
    while (n > 0 && is_space(out[n - 1])) n--;
    out[n] = 0;
    return 0;
}

static long to_mc(long v) { return (v >= 0 && v < 1000) ? v * 1000 : v; }

/* ---- config ------------------------------------------------------------- */

static int split_tokens(char *s, char *tok[], int max)
{
    int n = 0;
    while (*s && n < max) {
        while (*s && is_space(*s)) s++;
        if (!*s) break;
        tok[n++] = s;
        while (*s && !is_space(*s)) s++;
        if (*s) *s++ = 0;
    }
    return n;
}

static int load_config(const char *path)
{
    void *fp = fopen(path, "r");
    char line[512];
    struct section *cur = NULL;
    if (!fp) return -1;
    while (fgets(line, sizeof(line), fp)) {
        char *tok[MAX_LVL + 2];
        char *h = strchr(line, '#');
        if (h) *h = 0;
        if (line[0] == '[') {
            char *e = strchr(line, ']');
            if (!e || g_nsec >= MAX_SEC) { cur = NULL; continue; }
            *e = 0;
            cur = &g_sec[g_nsec++];
            memset(cur, 0, sizeof(*cur));
            strncpy(cur->name, line + 1, sizeof(cur->name) - 1);
            cur->level = -1;
            continue;
        }
        int nt = split_tokens(line, tok, MAX_LVL + 2);
        if (!cur || nt < 2) continue;
        int nv = nt - 1;
        if (nv > MAX_LVL) nv = MAX_LVL;
        if (!strcmp(tok[0], "sensor")) {
            strncpy(cur->sensor, tok[1], sizeof(cur->sensor) - 1);
        } else if (!strcmp(tok[0], "algo_type")) {
            if (strcmp(tok[1], "monitor")) { LOGW("[%s] algo %s unsupported; section ignored", cur->name, tok[1]); g_nsec--; cur = NULL; }
        } else if (!strcmp(tok[0], "thresholds")) {
            for (int i = 0; i < nv; i++) cur->thr[i] = to_mc(strtol(tok[i + 1], NULL, 10));
            cur->nthr = nv;
        } else if (!strcmp(tok[0], "thresholds_clr")) {
            for (int i = 0; i < nv; i++) cur->clr[i] = to_mc(strtol(tok[i + 1], NULL, 10));
            cur->nclr = nv;
        } else if (!strcmp(tok[0], "actions")) {
            for (int i = 0; i < nv; i++) {
                const char *a = tok[i + 1];
                cur->act[i] = !strcmp(a, "shutdown") ? ACT_SHUTDOWN : !strncmp(a, "cpu", 3) ? ACT_CPU : ACT_NONE;
                cur->battery[i] = strstr(a, "battery") != NULL;
                if (cur->act[i] == ACT_NONE) LOGW("[%s] action '%s' unsupported", cur->name, a);
            }
            cur->nact = nv;
        } else if (!strcmp(tok[0], "action_info")) {
            for (int i = 0; i < nv; i++) cur->info[i] = strtol(tok[i + 1], NULL, 10); /* "1890000+0" -> 1890000 */
            cur->ninfo = nv;
        }
    }
    fclose(fp);
    /* drop malformed sections */
    int k = 0;
    for (int i = 0; i < g_nsec; i++) {
        struct section *s = &g_sec[i];
        if (s->nthr == 0 || s->nthr != s->nclr || s->nthr != s->nact || s->nthr != s->ninfo || !s->sensor[0]) {
            LOGE("[%s] malformed (thr %d clr %d act %d info %d); ignored", s->name, s->nthr, s->nclr, s->nact, s->ninfo);
            continue;
        }
        if (k != i) g_sec[k] = *s;
        k++;
    }
    g_nsec = k;
    return 0;
}

/* ---- sensors ------------------------------------------------------------ */

static void find_tsens(void)
{
    char p[96], type[64];
    for (int z = 0; z < 64 && g_ntsens < MAX_ZONES; z++) {
        snprintf(p, sizeof(p), "/sys/class/thermal/thermal_zone%d/type", z);
        if (read_str(p, type, sizeof(type)) < 0) continue;
        if (!strncmp(type, "tsens_tz_sensor", 15)) g_tsens_zone[g_ntsens++] = z;
    }
}

static long zone_temp(int z)
{
    char p[96];
    snprintf(p, sizeof(p), "/sys/class/thermal/thermal_zone%d/temp", z);
    long v = read_long(p);
    return v < 0 ? -1 : to_mc(v);
}

static long sensor_temp(const char *name)
{
    if (g_test_file) { long v = read_long(g_test_file); return v < 0 ? -1 : to_mc(v); }
    if (!strncmp(name, "cpu", 3)) {
        long m = -1;
        for (int i = 0; i < g_ntsens; i++) { long t = zone_temp(g_tsens_zone[i]); if (t > m) m = t; }
        return m;
    }
    char p[96], type[64];
    for (int z = 0; z < 64; z++) {
        snprintf(p, sizeof(p), "/sys/class/thermal/thermal_zone%d/type", z);
        if (read_str(p, type, sizeof(type)) < 0) continue;
        if (!strcmp(type, name)) return zone_temp(z);
    }
    return -1;
}

/* ---- cpu cap ------------------------------------------------------------ */

static void apply_cap(long khz)
{
    char p[96], v[24];
    for (int c = 0; c < NCPU; c++) {
        snprintf(p, sizeof(p), "/sys/devices/system/cpu/cpu%d/online", c);
        if (c && read_long(p) != 1) continue;
        long hw = khz;
        if (hw <= 0) {
            snprintf(p, sizeof(p), "/sys/devices/system/cpu/cpu%d/cpufreq/cpuinfo_max_freq", c);
            hw = read_long(p);
            if (hw <= 0) continue;
        }
        snprintf(p, sizeof(p), "/sys/devices/system/cpu/cpu%d/cpufreq/scaling_max_freq", c);
        if (read_long(p) == hw) continue;
        int fd = open(p, O_WRONLY);
        if (fd < 0) continue;
        int n = snprintf(v, sizeof(v), "%ld", hw);
        (void)write(fd, v, (size_t)n);
        close(fd);
    }
}

int main(int argc, char **argv)
{
    int ch;
    while ((ch = getopt(argc, argv, "t:n")) != -1) {
        if (ch == 't') g_test_file = optarg;
        else if (ch == 'n') g_no_poweroff = 1;
    }
    const char *conf = CONF_PATH;
    if (load_config(conf) < 0) { conf = CONF_FALLBACK; if (load_config(conf) < 0) conf = NULL; }
    if (!conf || g_nsec == 0) {
        /* No usable config: fall back to the jflte ladder from the shipped conf. */
        static const long thr[8] = {70000, 75000, 80000, 85000, 90000, 95000, 100000, 110000};
        static const long clr[8] = {67000, 70000, 75000, 80000, 85000, 90000, 95000, 105000};
        static const long inf[8] = {1890000, 1674000, 1350000, 1026000, 810000, 594000, 384000, 5000};
        struct section *s = &g_sec[0];
        memset(s, 0, sizeof(*s));
        strncpy(s->name, "BUILTIN", sizeof(s->name) - 1);
        strncpy(s->sensor, "cpu0", sizeof(s->sensor) - 1);
        for (int i = 0; i < 8; i++) { s->thr[i] = thr[i]; s->clr[i] = clr[i]; s->info[i] = inf[i]; s->act[i] = i == 7 ? ACT_SHUTDOWN : ACT_CPU; }
        s->nthr = s->nclr = s->nact = s->ninfo = 8;
        s->level = -1;
        g_nsec = 1;
        LOGW("no usable config; using built-in jflte ladder");
    } else {
        LOGI("parsed %s: %d monitor sections", conf, g_nsec);
    }
    find_tsens();
    LOGI("%d tsens zones%s%s", g_ntsens, g_test_file ? "; TEST temperature file " : "", g_test_file ? g_test_file : "");

    int battery_warned = 0;
    long last_cap = -2;
    int tick = 0;
    const int period = 1000;
    for (;;) {
        long cap = 0; /* 0 = no cap */
        for (int i = 0; i < g_nsec; i++) {
            struct section *s = &g_sec[i];
            long t = sensor_temp(s->sensor);
            if (t < 0) continue;
            int old = s->level;
            while (s->level + 1 < s->nthr && t >= s->thr[s->level + 1]) s->level++;
            while (s->level >= 0 && t < s->clr[s->level]) s->level--;
            if (s->level != old) {
                LOGI("[%s] %s %ld mC: level %d -> %d", s->name, s->sensor, t, old, s->level);
                s->at_level_ms = 0;
            }
            if (s->level < 0) continue;
            if (s->battery[s->level] && !battery_warned) { LOGW("battery mitigation requested but not implemented"); battery_warned = 1; }
            if (s->act[s->level] == ACT_CPU) {
                if (cap == 0 || s->info[s->level] < cap) cap = s->info[s->level];
            } else if (s->act[s->level] == ACT_SHUTDOWN) {
                cap = 384000;  /* lowest ladder step while waiting */
                s->at_level_ms += period;
                if (s->at_level_ms >= s->info[s->level]) {
                    LOGE("[%s] %ld mC for %ld ms: thermal shutdown", s->name, t, s->at_level_ms);
                    if (g_no_poweroff) { LOGE("test mode (-n): would power off now"); s->at_level_ms = 0; }
                    else { sync(); reboot(LINUX_REBOOT_CMD_POWER_OFF); }
                }
            }
        }
        if (cap != last_cap || (++tick % 5) == 0) {   /* re-apply: hotplugged cores reset */
            if (cap != last_cap) LOGI("cpu cap %s%ld kHz", cap ? "" : "lifted (hw max) ", cap);
            apply_cap(cap);
            last_cap = cap;
        }
        msleep(period);
    }
}
