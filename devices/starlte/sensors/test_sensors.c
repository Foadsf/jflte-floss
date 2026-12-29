// SPDX-License-Identifier: Apache-2.0
/*
 * Host test for sensors_starlte.c: test_sensors HAL.so
 *
 * Makes a directory tree that looks like the phone's sysfs and /dev, with named
 * pipes for the device nodes, and plays the kernel: test_write() and test_ioctl()
 * are called by the HAL (built with -DSENSORS_TEST) for every control access.
 * Exit code = number of failed checks.
 */
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <math.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "sensor_hal.h"

static int bad, checks;
#define CHECK(cond, ...) do { \
        bool ok_ = (cond); checks++; bad += !ok_; \
        if (!ok_ || getenv("V")) { printf("%s line %d: ", ok_ ? "ok  " : "FAIL", __LINE__); printf(__VA_ARGS__); puts(""); } \
    } while (0)

/* ---- the fake phone -------------------------------------------------- */

static char root[] = "/tmp/sensors-test-XXXXXX";
static const struct { const char *name; int hub, rec; } iio[] = {
    {"accelerometer_sensor", 0, 14}, {"gyro_sensor", 1, 20}, {"uncal_geomagnetic_sensor", 2, 21},
    {"geomagnetic_sensor", 4, 16}, {"pressure_sensor", 5, 20}, {"proximity_sensor", 7, 9},
    {"light_sensor", 9, 26}, {"step_det_sensor", 13, 9}, {"sig_motion_sensor", 14, 9},
    {"uncal_gyro_sensor", 15, 32}, {"game_rotation_vector", 16, 25}, {"rotation_vector_sensor", 17, 25},
    {"step_cnt_sensor", 18, 16}, {"light_ir_sensor", 24, 20}, {"interrupt_gyro_sensor", 25, 20},
    {"tilt_detector", 26, 9}, {"pickup_gesture", 27, 9}, {"proximity_alert_sensor", 30, 9},
    {"light_flicker_sensor", 31, 10}, {"light_cct_sensor", 32, 26}, {"uncal_accel_sensor", 33, 20},
    {"thermistor_sensor", 34, 11}, {"proximity_pocket", 35, 9}, {"scontext_iio", 201, 72}, {"meta_event", 200, 16},
    /* wake_up_motion is left out: a sensor in the list without a device */
};
#define N_IIO (int)(sizeof iio / sizeof iio[0])
static int pipes[256], grip_fd, bio_fd;

static char *in_root(const char *fmt, ...) {
    static _Thread_local char b[4][512];
    static _Thread_local int k;
    char *p = b[k++ & 3];
    int n = snprintf(p, 512, "%s", root);
    va_list a;
    va_start(a, fmt);
    vsnprintf(p + n, (size_t)(512 - n), fmt, a);
    va_end(a);
    return p;
}
static void file(const char *text, const char *fmt, ...) {
    char p[512];
    int n = snprintf(p, sizeof p, "%s", root);
    va_list a;
    va_start(a, fmt);
    vsnprintf(p + n, sizeof p - (size_t)n, fmt, a);
    va_end(a);
    for (char *s = p + strlen(root) + 1; (s = strchr(s, '/')); s++) {
        *s = 0;
        mkdir(p, 0755);
        *s = '/';
    }
    int fd = open(p, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0 || write(fd, text, strlen(text)) < 0) { perror(p); exit(99); }
    close(fd);
}
static int node(const char *fmt, int n) {
    char *p = in_root(fmt, n);
    file("", "/dev/input/x");
    if (mkfifo(p, 0644)) { perror(p); exit(99); }
    return open(p, O_RDWR | O_NONBLOCK); /* also keeps the pipe from hitting its end */
}

static pthread_mutex_t log_lock = PTHREAD_MUTEX_INITIALIZER;
static char oplog[16384]; /* "file=value;" for every control access */
static uint64_t mask;     /* the hub's enable mask */
static uint64_t absent;   /* hub sensors that the hub refuses */
static int flush_result, multi_bit_writes;
static bool no_led_rate; /* the optical sensor's poll_delay cannot be written */
static bool auto_flush = true;
static uint32_t flicker[200];
static int clock_ioctls;

static void note(const char *k, const char *v) {
    pthread_mutex_lock(&log_lock);
    size_t n = strlen(oplog);
    snprintf(oplog + n, sizeof oplog - n, "%s=%s;", k, v);
    pthread_mutex_unlock(&log_lock);
}
static bool log_is(const char *want) {
    pthread_mutex_lock(&log_lock);
    bool ok = !strcmp(oplog, want);
    if (!ok) printf("      control log: %s\n      expected:    %s\n", oplog, want);
    oplog[0] = 0;
    pthread_mutex_unlock(&log_lock);
    return ok;
}
static void log_clear(void) { oplog[0] = 0; }

static void put_rec(int hub, const void *p, size_t n) {
    if (write(pipes[hub], p, n) != (ssize_t)n) { perror("pipe"); exit(99); }
}
static int rec_of(int hub) {
    for (int i = 0; i < N_IIO; i++) if (iio[i].hub == hub) return iio[i].rec;
    exit(98);
}
/* What ssp_iio.c report_meta_data does. */
static void kernel_flush_done(int hub) {
    static const int inline_[] = {0, 1, 2, 4, 5, 13, 15, 16, 17};
    uint8_t z[40] = {0};
    for (unsigned i = 0; i < sizeof inline_ / sizeof inline_[0]; i++)
        if (hub == inline_[i]) { put_rec(hub, z, (size_t)rec_of(hub)); return; }
    int32_t m[4] = {0x5a5a5a5a, hub, 0, 0}; /* "what" is rubbish on purpose */
    put_rec(200, m, sizeof m);
}

__attribute__((visibility("default"))) int test_write(const char *path, const char *text);
int test_write(const char *path, const char *text) {
    if (!strcmp(path, "/sys/class/sensors/ssp_sensor/enable")) {
        uint64_t want = strtoull(text, NULL, 10), diff = want ^ mask;
        if (__builtin_popcountll(diff) != 1) multi_bit_writes++;
        if (diff & absent) { file("0", "%s", path); return -EINVAL; }
        mask = want;
        char t[32];
        snprintf(t, sizeof t, "%llu\n", (unsigned long long)mask);
        file(t, "%s", path);
    } else if (!strcmp(path, "/sys/class/sensors/ssp_sensor/ssp_flush")) {
        if (!(mask >> atoi(text) & 1) || flush_result) return -EINVAL;
        if (auto_flush) kernel_flush_done(atoi(text));
    } else if (no_led_rate && strstr(path, "hrm_sensor/poll_delay")) {
        return -EACCES;
    } else if (strstr(path, "poll_delay") || strstr(path, "/buffer/") || strstr(path, "/enable")) {
        file("", "%s", path);
    }
    const char *k = strstr(path, "iio:device");
    if (!k) k = strstr(path, "symlink/") ? strstr(path, "symlink/") + 8 : strrchr(path, '/') + 1;
    note(k, text);
    return 0;
}
__attribute__((visibility("default"))) int test_ioctl(int fd, unsigned long req, void *arg);
int test_ioctl(int fd, unsigned long req, void *arg) {
    (void)fd;
    char k[32], v[96];
    if (req == EVIOCSCLOCKID) {
        clock_ioctls += *(int *)arg == CLOCK_BOOTTIME;
        return 0;
    }
    if (req == 0x8008fd01) { memcpy(arg, flicker, sizeof flicker); return 0; }
    if ((req & ~0xfful) != 0x8008fc00) { errno = ENOTTY; return -1; }
    struct { int64_t latency, period; int32_t flags; } b;
    memcpy(&b, arg, sizeof b);
    snprintf(k, sizeof k, "batch%lu", req & 0xff);
    snprintf(v, sizeof v, "%lld,%lld,%d", (long long)b.period, (long long)b.latency, b.flags);
    note(k, v);
    return 0;
}

static void build_phone(void) {
    if (!mkdtemp(root)) exit(99);
    for (int i = 0; i < N_IIO; i++) {
        char t[64];
        snprintf(t, sizeof t, "%s\n", iio[i].name);
        file(t, "/sys/bus/iio/devices/iio:device%d/name", i);
        file("", "/sys/bus/iio/devices/iio:device%d/poll_delay", i);
        file("", "/sys/bus/iio/devices/iio:device%d/buffer/enable", i);
        file("", "/sys/bus/iio/devices/iio:device%d/buffer/length", i);
        pipes[iio[i].hub] = node("/dev/iio:device%d", i);
    }
    file("0\n", "/sys/class/sensors/ssp_sensor/enable");
    file("", "/sys/class/sensors/ssp_sensor/ssp_flush");
    file("AKM\n", "/sys/class/sensors/magnetic_sensor/vendor");
    file("", "/sys/class/sensors/hidden_hole/hh_check_coef");
    file("SX9320\n", "/sys/class/sensors/grip_sensor/name");
    file("MAX86915\n", "/sys/class/sensors/hrm_sensor/name");
    file("0\n", "/sys/class/sensors/hrm_sensor/prox_thd");
    file("", "/dev/batch_io");
    file("", "/dev/max_hrm");
    file("", "/sys/class/sensor_event/symlink/grip_sensor/enable");
    file("", "/sys/class/sensor_event/symlink/grip_sensor/event3/dev");
    file("", "/sys/class/sensor_event/symlink/hrm_sensor/enable");
    file("", "/sys/class/sensor_event/symlink/hrm_sensor/poll_delay");
    file("", "/sys/class/sensor_event/symlink/hrm_sensor/event5/dev");
    grip_fd = node("/dev/input/event%d", 3);
    bio_fd = node("/dev/input/event%d", 5);
}

/* ---- driving the HAL ------------------------------------------------- */

static struct sensors_poll_device_1 *dev;
static const struct sensor_t *list;
static int n_list;

static int64_t now(void) {
    struct timespec t;
    clock_gettime(CLOCK_BOOTTIME, &t);
    return t.tv_sec * 1000000000ll + t.tv_nsec;
}
/* poll() blocks by design; a helper thread notices when it does. */
static struct { sensors_event_t *ev; int cap, n; bool done; } job;
static void *poller(void *x) {
    (void)x;
    job.n = dev->poll(dev, job.ev, job.cap);
    __atomic_store_n(&job.done, true, __ATOMIC_RELEASE);
    return NULL;
}
/* Collect events until poll() blocks for 30 ms, but give the first "want" of them
 * 3 s, so that a busy computer does not fail the test and a lost wake-up does. The
 * call that is still blocked is picked up by the next pull(). cap = size of the
 * array given to each poll(). */
static sensors_event_t ev[512];
static int pull(int cap, int want) {
    static sensors_event_t part[64];
    static pthread_t th;
    static bool running;
    int total = 0;
    for (;;) {
        if (!running) {
            job.ev = part;
            job.cap = cap;
            job.done = false;
            memset(part, 0x5a, sizeof part);
            running = !pthread_create(&th, NULL, poller, NULL);
        }
        for (int i = 0; i < (total < want ? 6000 : 60) && !__atomic_load_n(&job.done, __ATOMIC_ACQUIRE); i++) usleep(500);
        if (!__atomic_load_n(&job.done, __ATOMIC_ACQUIRE)) return total;
        pthread_join(th, NULL);
        running = false;
        CHECK(job.n > 0 && job.n <= job.cap, "poll returned %d of %d", job.n, job.cap);
        if (job.n <= 0) return total;
        for (int i = 0; i < job.n && total < 512; i++) ev[total++] = part[i];
    }
}
static int handle_of(int type) {
    for (int i = 0; i < n_list; i++) if (list[i].type == type) return list[i].handle;
    return -1;
}
static int on(int type) { return dev->activate(dev, handle_of(type), 1); }
static int off(int type) { return dev->activate(dev, handle_of(type), 0); }
static bool near_(float a, double b) { return fabs(a - b) <= 1e-5 * (1e-6 + fabs(b)); }
static bool is_event(const sensors_event_t *e, int type, int64_t ts) {
    return e->version == 104 && e->type == type && e->sensor == handle_of(type) && e->timestamp == ts && !e->flags;
}
static bool is_flushed(const sensors_event_t *e, int type) {
    return e->type == 0 && e->sensor == 0 && e->meta.what == 1 && e->meta.sensor == handle_of(type);
}

/* One packed record: format letters h (s16) i (s32) b (byte) q (s64). */
static size_t rec(uint8_t *out, const char *f, ...) {
    va_list a;
    va_start(a, f);
    size_t n = 0;
    for (; *f; f++) {
        if (*f == 'q') { int64_t v = va_arg(a, int64_t); memcpy(out + n, &v, 8); n += 8; continue; }
        int v = va_arg(a, int);
        size_t w = *f == 'h' ? 2 : *f == 'i' ? 4 : 1;
        memcpy(out + n, &v, w);
        n += w;
    }
    va_end(a);
    return n;
}
#define SEND(hub, ...) do { uint8_t r_[80]; size_t n_ = rec(r_, __VA_ARGS__); \
        if ((int)n_ != rec_of(hub)) { printf("bad test record, line %d\n", __LINE__); exit(97); } \
        put_rec(hub, r_, n_); } while (0)

static void input(int fd, int type, int code, int value, int64_t ts) {
    struct input_event e = {.type = (uint16_t)type, .code = (uint16_t)code, .value = value};
    e.input_event_sec = ts / 1000000000;
    e.input_event_usec = ts % 1000000000 / 1000;
    if (write(fd, &e, sizeof e) != sizeof e) exit(99);
}
static void bio(const int *v, int n, int64_t ts) {
    for (int i = 0; i < n; i++) if (v[i] + 1) input(bio_fd, EV_REL, i, v[i] + 1, ts);
    input(bio_fd, EV_SYN, SYN_REPORT, 0, ts);
}
static int64_t us(int64_t t) { return t / 1000 * 1000; }

/* ---- tests ----------------------------------------------------------- */

static void test_list(void) {
    CHECK(n_list == 32, "%d sensors", n_list);
    bool seen[128] = {0}, ok = true;
    for (int i = 0; i < n_list; i++) {
        ok &= list[i].handle > 0 && list[i].handle < 128 && !seen[list[i].handle] && list[i].stringType && list[i].requiredPermission;
        seen[list[i].handle] = true;
        ok &= list[i].minDelay <= 0 || (list[i].maxDelay >= list[i].minDelay);
        if ((list[i].flags & 0xe) == FLAG_ONE_SHOT) ok &= list[i].minDelay == -1;
        for (int j = 0; j < i; j++) ok &= list[i].type != list[j].type;
    }
    CHECK(ok, "handles, types, strings and delays are consistent");
    CHECK(list[0].type == 1 && list[0].minDelay == 2000 && list[0].fifoMaxEventCount == 3000, "accelerometer first, 500 Hz");
    CHECK(dev->common.version >= 0x01030001u && dev->common.tag == HARDWARE_DEVICE_TAG, "device version");
    CHECK(clock_ioctls == 2, "both input devices use the boot clock");
}

static void test_unknown(void) {
    log_clear();
    static const int none[] = {-1, 0, 4, 50, 63, 127, 128, 1 << 30};
    for (unsigned i = 0; i < sizeof none / sizeof none[0]; i++)
        CHECK(dev->activate(dev, none[i], 1) == -EINVAL && dev->batch(dev, none[i], 0, 10000000, 0) == -EINVAL &&
              dev->flush(dev, none[i]) == -EINVAL, "handle %d refused", none[i]);
    CHECK(log_is(""), "nothing written for unknown handles");
    CHECK(on(65590) == -ENODEV, "sensor without a device");
    CHECK(off(65590) == 0, "switching it off is fine");
    CHECK(dev->flush(dev, handle_of(1)) == -EINVAL, "flush of a sensor that is off");
    absent = 1ull << 26;
    CHECK(on(22) == -EINVAL, "hub refuses a sensor");
    CHECK(log_is("iio:device15/buffer/length=1000;iio:device15/buffer/enable=1;iio:device15/buffer/enable=0;"), "buffer off again");
    absent = 0;
}

static void test_control(void) {
    int a = handle_of(1), m = handle_of(2), g = handle_of(4);
    log_clear();
    CHECK(dev->batch(dev, a, 0, 5000000, 100000000) == 0, "batch");
    CHECK(on(1) == 0 && on(1) == 0, "on twice");
    CHECK(log_is("batch0=5000000,100000000,0;iio:device0/buffer/length=1000;iio:device0/buffer/enable=1;enable=1;"), "accelerometer on");
    dev->batch(dev, m, 0, 1000, 0);
    CHECK(on(2) == 0, "magnetometer");
    CHECK(log_is("iio:device3/poll_delay=10000000;iio:device3/buffer/length=1000;iio:device3/buffer/enable=1;enable=17;"), "clamped, one bit added");
    dev->batch(dev, a, 0, 1, 0);
    dev->batch(dev, a, 0, 999999999999, 0);
    dev->batch(dev, g, 0, 7700000, 0);
    dev->setDelay(dev, handle_of(8), 66000000);
    CHECK(log_is("batch0=2000000,0,0;batch0=180000000,0,0;batch1=7700000,0,0;batch7=0,0,0;"), "period limits; gyro camera rate kept");
    CHECK(off(1) == 0 && off(2) == 0 && off(2) == 0, "off");
    CHECK(log_is("enable=16;iio:device0/buffer/enable=0;enable=0;iio:device3/buffer/enable=0;iio:device3/buffer/enable=0;"), "hub first, then buffer");
    CHECK(multi_bit_writes == 0, "never more than one bit per write");
}

static void test_decode(void) {
    static const int types[] = {1, 35, 4, 16, 65579, 2, 14, 6, 8, 5, 65589, 65578, 65587, 65582, 65583, 18, 19, 11, 15, 22};
    for (unsigned i = 0; i < sizeof types / sizeof types[0]; i++) CHECK(on(types[i]) == 0, "type %d on", types[i]);
    CHECK(pull(36, 0) == 0, "quiet at first");
    int64_t t = now() - 1000000;
#define ONE(ty, cond, what) do { int n_ = pull(36, 1); \
        CHECK(n_ == 1 && is_event(ev, ty, t), "%s: %d events, type %d, time off by %lld", what, n_, ev[0].type, (long long)(ev[0].timestamp - t)); \
        CHECK(cond, "%s: %.8g %.8g %.8g %.8g %.8g %.8g", what, ev[0].data[0], ev[0].data[1], ev[0].data[2], ev[0].data[3], ev[0].data[4], ev[0].data[5]); t += 1000; } while (0)
    float *d = ev[0].data;
    const double A = 8 * 9.80665 / 32767, W = 0.035 * M_PI / 180 / 1000;
    SEND(0, "hhhq", 4096, -8192, 32767, t);
    ONE(1, near_(d[0], 4096 * A) && near_(d[1], -8192 * A) && near_(d[2], 78.4532) && ev[0].vec.status == 3, "accelerometer");
    SEND(33, "hhhhhhq", 1, 2, 3, -4, -5, -6, t);
    ONE(35, near_(d[0], A) && near_(d[2], 3 * A) && near_(d[3], -4 * A) && near_(d[5], -6 * A), "accelerometer uncalibrated");
    SEND(1, "iiiq", 1000000, -28571428, 7, t);
    ONE(4, near_(d[0], 0.61086524) && near_(d[1], -17.453292) && near_(d[2], 7 * W) && ev[0].vec.status == 3, "gyroscope");
    SEND(15, "iiiiiiq", 1000, 2000, 3000, -4000, 5000, 100000, t);
    ONE(16, near_(d[0], 1000 * W) && near_(d[3], -4000 * W) && near_(d[5], 100000 * W), "gyroscope uncalibrated");
    SEND(25, "iiiq", 1, 2, -3000, t);
    ONE(65579, near_(d[2], -3000 * W), "interrupt gyroscope");
    SEND(4, "hhhbbq", 100, -200, 300, 2, 0, t);
    ONE(2, near_(d[0], 6) && near_(d[1], -12) && near_(d[2], 18) && ev[0].vec.status == 2, "magnetometer");
    SEND(4, "hhhbbq", 100, -200, 300, 1, 1, t);
    ONE(2, near_(d[0], 15) && near_(d[1], -30) && ev[0].vec.status == 1, "magnetometer in overflow range");
    SEND(2, "hhhhhhbq", 10, 20, 30, 40, 50, -60, 0, t);
    ONE(14, near_(d[0], 0.6) && near_(d[5], -3.6), "magnetometer uncalibrated");
    SEND(5, "iiiq", 4150272, 2500, 0, t);
    ONE(6, near_(d[0], 1013.25), "barometer");
    static const float cm[] = {8, 0, 4, 9};
    for (int k = 0; k < 4; k++) { SEND(7, "bq", k, t); ONE(8, d[0] == cm[k], "proximity"); }
    SEND(9, "iihhhhbbq", 1234, 5600, 1, 2, 3, 4, 5, 6, t);
    ONE(5, d[0] == 1234 && d[1] == 5600, "light");
    SEND(35, "bq", 0, t); ONE(65589, d[0] == 8, "pocket far");
    SEND(35, "bq", 1, t); ONE(65589, d[0] == 0, "pocket near");
    SEND(24, "hhhhhbbq", 65535, 2, 3, 4, 5, 6, 200, t);
    ONE(65578, d[0] == 65535 && d[4] == 5 && d[5] == 6 && d[6] == 200, "light IR");
    SEND(32, "iihhhhbbq", 77, 4100, 1, 2, 3, 4, 5, 6, t);
    ONE(65587, d[0] == 77 && d[1] == 4100, "light colour temperature");
    SEND(30, "bq", 1, t); ONE(65582, d[0] == 1, "proximity alert");
    SEND(31, "hq", 100, t); ONE(65583, d[0] == 100, "light flicker");
    SEND(13, "bq", 1, t); ONE(18, d[0] == 1, "step detector");
    SEND(18, "qq", (int64_t)5000000001, t); ONE(19, ev[0].step_counter == 5000000001, "step counter");
    SEND(17, "iiiibq", 500000, -500000, 500000, 500000, -10, t);
    ONE(11, near_(d[0], 0.5) && near_(d[1], -0.5) && near_(d[3], 0.5) && near_(d[4], -1), "rotation vector");
    SEND(16, "iiiibq", 0, 0, 0, 1000000, 0, t);
    ONE(15, near_(d[3], 1), "game rotation vector");
    SEND(26, "bq", 1, t); ONE(22, d[0] == 1, "tilt");
    for (unsigned i = 0; i < sizeof types / sizeof types[0]; i++) off(types[i]);
    CHECK(mask == 0, "all hub bits cleared");
}

static void test_stream(void) {
    on(1), on(4);
    int64_t t = now() - 900000000;
    /* 200 + 200 samples, one array of 7 per call */
    for (int k = 0; k < 200; k++) {
        SEND(0, "hhhq", k, 0, 0, t + k * 2000000ll);
        SEND(1, "iiiq", k, 0, 0, t + k * 2000000ll + 7);
    }
    int n = pull(7, 400), na = 0, ng = 0;
    bool ok = true;
    for (int i = 0; i < n; i++) {
        int *k = ev[i].type == 1 ? &na : &ng;
        ok &= ev[i].timestamp == t + *k * 2000000ll + (k == &ng ? 7 : 0);
        ++*k;
    }
    CHECK(n == 400 && na == 200 && ng == 200, "400 samples in, %d + %d out", na, ng);
    CHECK(ok, "in order with their own times");

    uint8_t r[28];
    rec(r, "hhhqhhhq", 11, 0, 0, t + 500000000, 22, 0, 0, t + 502000000);
    put_rec(0, r, 5);
    CHECK(pull(36, 0) == 0, "a piece of a record is kept back");
    put_rec(0, r + 5, 12);
    n = pull(36, 1);
    CHECK(n == 1 && ev[0].timestamp == t + 500000000 && near_(ev[0].data[0], 11 * 8 * 9.80665 / 32767), "first record complete");
    put_rec(0, r + 17, 11);
    n = pull(36, 1);
    CHECK(n == 1 && ev[0].timestamp == t + 502000000, "second record complete");

    off(1);
    SEND(0, "hhhq", 1, 1, 1, now());
    CHECK(pull(36, 0) == 0, "no events of a sensor that is off");
    off(4);
}

static void test_time(void) {
    on(1);
    /* hub clock 50 ms ahead: three samples in one read keep their distance */
    int64_t before = now(), hub = before + 50000000;
    uint8_t three[3 * 14];
    for (int k = 0; k < 3; k++) rec(three + 14 * k, "hhhq", 1, 1, 1, hub + k * 2000000ll);
    put_rec(0, three, sizeof three);
    int n = pull(36, 3);
    int64_t after = now();
    CHECK(n == 3, "%d events", n);
    bool ok = true;
    for (int k = 0; k < n; k++) ok &= ev[k].timestamp <= after;
    CHECK(ok, "no event from the future (last is %lld us ahead)", (long long)(ev[n - 1].timestamp - after) / 1000);
    CHECK(ev[2].timestamp - ev[1].timestamp == 2000000 && ev[1].timestamp - ev[0].timestamp == 2000000, "spacing kept");
    /* the hub corrects its clock: time must not go backwards */
    int64_t last = ev[2].timestamp;
    SEND(0, "hhhq", 1, 1, 1, last - 5000000);
    n = pull(36, 1);
    CHECK(n == 1 && ev[0].timestamp > last, "time moves forward");
    int64_t t = now();
    SEND(0, "hhhq", 1, 1, 1, t);
    n = pull(36, 1);
    CHECK(n == 1 && ev[0].timestamp == t, "good hub time passes unchanged");
    off(1);
}

static void test_flush(void) {
    on(1), on(8), on(35);
    auto_flush = false;
    log_clear();
    int64_t t = now();
    SEND(0, "hhhq", 1, 1, 1, t);
    CHECK(dev->flush(dev, handle_of(1)) == 0 && dev->flush(dev, handle_of(1)) == 0, "flush twice");
    CHECK(log_is("ssp_flush=0;ssp_flush=0;"), "hub number is written");
    int n = pull(36, 1);
    CHECK(n == 1 && ev[0].type == 1, "no completion before the hub answers");
    kernel_flush_done(0);
    SEND(0, "hhhq", 1, 1, 1, t + 1000);
    kernel_flush_done(0);
    n = pull(36, 3);
    CHECK(n == 3 && is_flushed(&ev[0], 1) && ev[1].timestamp == t + 1000 && is_flushed(&ev[2], 1), "two completions, in order");
    kernel_flush_done(0);
    CHECK(pull(36, 0) == 0, "an answer nobody asked for is not passed on");
    auto_flush = true;
    CHECK(dev->flush(dev, handle_of(8)) == 0 && dev->flush(dev, handle_of(35)) == 0, "flush through the meta buffer");
    n = pull(36, 2);
    CHECK(n == 2 && ((is_flushed(&ev[0], 8) && is_flushed(&ev[1], 35)) || (is_flushed(&ev[1], 8) && is_flushed(&ev[0], 35))), "%d completions", n);
    flush_result = 1;
    CHECK(dev->flush(dev, handle_of(1)) == -EINVAL, "hub refuses to flush");
    flush_result = 0;
    kernel_flush_done(0);
    CHECK(pull(36, 0) == 0, "no completion for the refused one");
    off(1), off(8), off(35);
}

static void test_one_shot(void) {
    static const struct { int type, hub; } s[] = {{17, 14}, {25, 27}, {65588, 34}};
    for (int k = 0; k < 3; k++) {
        CHECK(on(s[k].type) == 0 && mask == 1ull << s[k].hub, "type %d armed", s[k].type);
        CHECK(dev->flush(dev, handle_of(s[k].type)) == -EINVAL, "one-shot sensors do not flush");
        int64_t t = now();
        for (int j = 0; j < 2; j++)
            if (s[k].hub == 34) SEND(34, "bhq", 1, 256, t + j);
            else SEND(s[k].hub, "bq", 1, t + j);
        int n = pull(36, 1);
        CHECK(n == 1 && is_event(ev, s[k].type, t) && ev[0].data[0] == 1, "fires once (%d)", n);
        if (s[k].hub == 34) CHECK(near_(ev[0].data[1], 25.6), "thermistor %g", ev[0].data[1]);
        CHECK(mask == 0, "switched itself off");
    }
    /* Armed again while the hub still has it on: the hub must see off, then on. */
    mask = 1ull << 14;
    file("16384", "/sys/class/sensors/ssp_sensor/enable");
    log_clear();
    CHECK(on(17) == 0 && log_is("enable=0;iio:device8/buffer/length=1000;iio:device8/buffer/enable=1;enable=16384;"), "armed afresh");
    off(17);
}

static void test_grip(void) {
    log_clear();
    CHECK(on(65560) == 0 && log_is("grip_sensor/enable=1;"), "grip on");
    int64_t t = now();
    input(grip_fd, EV_REL, REL_MISC, 2, t);
    input(grip_fd, EV_SYN, SYN_REPORT, 0, t);
    input(grip_fd, EV_REL, REL_MISC, 1, t + 5000);
    input(grip_fd, EV_SYN, SYN_REPORT, 0, t + 5000);
    CHECK(dev->flush(dev, handle_of(65560)) == 0, "flush");
    int n = pull(36, 3);
    CHECK(n == 3 && is_event(&ev[0], 65560, us(t)) && ev[0].data[0] == 5 && ev[1].data[0] == 0 && is_flushed(&ev[2], 65560),
          "released, touched, flushed (%d)", n);
    int done = 0;
    for (int k = 0; k < 40; k++) {
        for (int j = 0; j < 30; j++) dev->flush(dev, handle_of(65560));
        done += pull(36, 30);
    }
    CHECK(done == 1200, "1200 flushes without data, %d answers", done);
    input(grip_fd, EV_REL, REL_MISC, 2, t);
    input(grip_fd, EV_SYN, SYN_DROPPED, 0, t);
    input(grip_fd, EV_SYN, SYN_REPORT, 0, t);
    CHECK(pull(36, 0) == 0, "incomplete report after an overrun is dropped");
    CHECK(off(65560) == 0 && log_is("grip_sensor/enable=0;"), "grip off");
}

static void test_bio(void) {
    enum { RAW = 65561, ALS = 65577, PROX = 65580, IR = 65571, RED = 65572, GREEN = 65573, BLUE = 65574 };
    static const int v[4] = {1000, 2000, 0, 4000};
    int n;
    log_clear();
    dev->batch(dev, handle_of(GREEN), 0, 5000000, 0);
    CHECK(on(GREEN) == 0, "green");
    bool fast = false;
    for (int i = 0; i < n_list; i++) if (list[i].type == GREEN) fast = list[i].minDelay == 1250;
    CHECK(log_is(fast ? "hrm_sensor/poll_delay=5000000;hrm_sensor/enable=12;hrm_sensor/poll_delay=5000000;"
                      : "hrm_sensor/poll_delay=10000000;hrm_sensor/enable=12;"), "green on");
    dev->batch(dev, handle_of(GREEN), 0, 1, 0);
    dev->batch(dev, handle_of(GREEN), 0, 3000000, 0);
    dev->batch(dev, handle_of(GREEN), 0, 10000000, 0);
    CHECK(log_is(fast ? "hrm_sensor/poll_delay=1250000;hrm_sensor/poll_delay=2500000;hrm_sensor/poll_delay=10000000;"
                      : "hrm_sensor/poll_delay=10000000;"), "LED rate");
    int64_t t = now();
    bio(v, 4, t);
    n = pull(36, 1);
    CHECK(n == 1 && is_event(ev, GREEN, us(t)) && ev[0].data[0] == 0, "green alone, value 0 (%d)", n);

    off(GREEN);
    no_led_rate = true;
    log_clear();
    dev->batch(dev, handle_of(GREEN), 0, 5000000, 0);
    CHECK(on(GREEN) == 0 && dev->batch(dev, handle_of(GREEN), 0, 10000000, 0) == 0 && log_is("hrm_sensor/enable=12;"), "runs without a rate setting");
    no_led_rate = false;

    /* Everything at once, HRM RAW last: with the stock module GREEN and BLUE die here. */
    on(IR), on(RED), on(BLUE);
    CHECK(log_is("hrm_sensor/enable=10;hrm_sensor/enable=11;hrm_sensor/enable=13;"), "LEDs are added one by one");
    CHECK(on(RAW) == 0 && log_is(""), "HRM RAW rides along");
    CHECK(on(ALS) == -EBUSY && on(PROX) == -EBUSY && log_is(""), "ambient light and proximity cannot run now");
    t = now();
    bio(v, 4, t);
    n = pull(2, 5); /* one report gives five events, room for two */
    float got[4] = {-1, -1, -1, -1}, raw3 = -1;
    bool same = true;
    for (int i = 0; i < n; i++) {
        same &= ev[i].timestamp == us(t);
        if (ev[i].type >= IR && ev[i].type <= BLUE) got[ev[i].type - IR] = ev[i].data[0];
        if (ev[i].type == RAW) raw3 = ev[i].data[3];
    }
    CHECK(n == 5 && same && got[0] == 1000 && got[1] == 2000 && got[2] == 0 && got[3] == 4000 && raw3 == 4000,
          "all five channels deliver (%d: %g %g %g %g, raw %g)", n, got[0], got[1], got[2], got[3], raw3);
    CHECK(dev->flush(dev, handle_of(BLUE)) == 0, "flush");
    n = pull(36, 1);
    CHECK(n == 1 && is_flushed(ev, BLUE), "completes without waiting for data");
    log_clear();
    off(IR), off(GREEN), off(BLUE);
    CHECK(log_is("hrm_sensor/enable=-12;hrm_sensor/enable=-13;"), "infrared stays on for HRM RAW");
    off(RED);
    CHECK(log_is("hrm_sensor/enable=0;hrm_sensor/poll_delay=10000000;hrm_sensor/enable=1;"), "back to heart-rate mode");
    t = now();
    bio(v, 2, t - 1000000000);
    bio(v, 2, t);
    n = pull(36, 1);
    CHECK(n == 1 && is_event(ev, RAW, us(t)) && ev[0].data[0] == 1000 && ev[0].data[1] == 2000 && ev[0].data[3] == 0, "sample from before the switch is dropped (%d)", n);
    off(RAW);

    log_clear();
    CHECK(on(ALS) == 0 && log_is("hrm_sensor/enable=2;"), "ambient light");
    t = now();
    bio((int[]){345, 0}, 2, t);
    n = pull(36, 1);
    CHECK(n == 1 && is_event(ev, ALS, us(t)) && ev[0].data[0] == 345 && ev[0].data[1] == 0, "level");
    for (int hz = 0; hz < 200; hz += hz ? 20 : 100) {
        for (int i = 0; i < 200; i++) flicker[i] = (uint32_t)(5000 + (i * 7919 % 13) + (hz < 140 ? 800 * sin(2 * M_PI * hz * i / 400 + 0.3) : 0));
        t = now();
        bio((int[]){300, -2}, 2, t);
        n = pull(36, 1);
        float want = hz == 100 || hz == 120 ? (float)hz : -1.0f;
        CHECK(n == 1 && ev[0].data[0] == -1 && ev[0].data[1] == want, "flicker %d Hz -> %g", hz, ev[0].data[1]);
    }
    bio((int[]){0, -5}, 2, now());
    n = pull(36, 1);
    CHECK(n == 1 && ev[0].data[0] == -2 && ev[0].data[1] == -5, "bus error");
    log_clear();
    on(RED);
    n = pull(36, 1);
    CHECK(n == 1 && ev[0].type == ALS && ev[0].data[0] == -2 && ev[0].data[1] == -3, "ambient light client is told that it stopped");
    off(RED);
    CHECK(log_is("hrm_sensor/enable=0;hrm_sensor/poll_delay=10000000;hrm_sensor/enable=11;hrm_sensor/enable=0;hrm_sensor/enable=2;"), "and it comes back");
    off(ALS);

    on(PROX);
    static const int ir[] = {99999, 5, 100000, 200000};
    for (int k = 0; k < 4; k++) bio((int[]){ir[k], 0}, 2, now());
    n = pull(36, 2);
    CHECK(n == 2 && ev[0].data[0] == -3 && ev[1].data[0] == -1, "rear proximity reports changes only (%d)", n);
    off(PROX);
}

static int64_t cpu_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &t);
    return t.tv_sec * 1000000000ll + t.tv_nsec;
}

int main(int c, char **a) {
    if (c != 2) return 96;
    setvbuf(stdout, NULL, _IOLBF, 0);
    build_phone();
    setenv("SENSORS_TEST_ROOT", root, 1);
    void *h = dlopen(a[1], RTLD_NOW);
    struct sensors_module_t *m = h ? dlsym(h, "HMI") : NULL;
    if (!m) { puts(dlerror()); return 95; }
    n_list = m->get_sensors_list(m, &list);
    if (m->common.methods->open(&m->common, "poll", (struct hw_device_t **)&dev) || !dev) return 94;
    CHECK(log_is("hrm_sensor/enable=0;grip_sensor/enable=0;iio:device24/buffer/length=1000;iio:device24/buffer/enable=1;hh_check_coef=1;"), "open");
    test_list();
    test_unknown();
    test_control();
    test_decode();
    test_stream();
    test_time();
    test_flush();
    test_one_shot();
    test_grip();
    test_bio();
    pull(36, 0);
    int64_t cpu = cpu_ns();
    usleep(300000);
    cpu = cpu_ns() - cpu;
    CHECK(cpu < 5000000, "idle poll sleeps (%lld us of CPU in 300 ms)", (long long)cpu / 1000);
    printf("%d checks, %d failed\n", checks, bad);
    char cmd[128];
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", root);
    if (system(cmd)) puts("could not remove the test tree");
    fflush(stdout);
    _exit(bad > 90 ? 90 : bad);
}
