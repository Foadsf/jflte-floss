// SPDX-License-Identifier: Apache-2.0
/*
 * Sensors HAL module for the Galaxy S9 (Exynos 9810).
 *
 * One module for the three groups of sensors in the phone:
 *   - the sensor hub (accelerometer, gyroscope, ...): one IIO buffer per sensor,
 *     control through sysfs and /dev/batch_io;
 *   - the MAX86915 optical sensor on the back: input device "hrm_sensor";
 *   - the SX9320 grip sensor: input device "grip_sensor".
 *
 * The loader calls poll() in a loop on a thread of its own and every other
 * function from binder threads. All reading and decoding happens inside poll(),
 * straight into the caller's array; there are no threads, copies or sleeps in
 * here. Control calls share state with poll() through atomics only, so a slow
 * hub command never holds up data. SPEC.md describes the kernel interface.
 */
#define _GNU_SOURCE
#define LOG_TAG "sensors-floss"
#include <android/log.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <math.h>
#include <pthread.h>
#include <sched.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <sys/resource.h>
#include <time.h>
#include <unistd.h>

#include "sensor_hal.h"

#define ALOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)
#define ALOGW(...) __android_log_print(ANDROID_LOG_WARN, LOG_TAG, __VA_ARGS__)
#define ALOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)

/* ---- sensors --------------------------------------------------------- */

/* The hub's sensor numbers (kernel sensor_list.h). Handle = number + 1. */
enum {
    HUB_ACCEL = 0, HUB_GYRO = 1, HUB_MAG_UNCAL = 2, HUB_MAG = 4, HUB_PRESSURE = 5, HUB_PROX = 7,
    HUB_LIGHT = 9, HUB_STEP_DET = 13, HUB_SIG_MOTION = 14, HUB_GYRO_UNCAL = 15, HUB_GAME_RV = 16,
    HUB_RV = 17, HUB_STEP_CNT = 18, HUB_LIGHT_IR = 24, HUB_INT_GYRO = 25, HUB_TILT = 26,
    HUB_PICKUP = 27, HUB_PROX_ALERT = 30, HUB_FLICKER = 31, HUB_LIGHT_CCT = 32,
    HUB_ACCEL_UNCAL = 33, HUB_THERMISTOR = 34, HUB_PROX_POCKET = 35, HUB_WAKE_MOTION = 36,
};
/* Handles of the optical sensor's channels, and of grip. */
enum { H_BIO_RAW = 3, H_BIO_ALS, H_BIO_PROX, H_BIO_IR, H_BIO_RED, H_BIO_GREEN, H_BIO_BLUE, H_GRIP = 11 };
/*
 * The optical handles 3..9 collide with hub handles (each stock module had its
 * own numbering), so this module adds 64 to them. The loader renumbers handles
 * for the framework anyway.
 */
#define BIO(h) ((h) + 64)
#define GRIP_HANDLE (H_GRIP + 64)

/* The hub runs the LSM6DSL at +-8 g and +-1000 deg/s (0.035 deg/s per step). */
#define ACCEL_LSB (8.0f * 9.80665f / 32767.0f)              /* m/s^2 */
#define GYRO_LSB (0.035f * (float)(M_PI / 180.0) / 1000.0f) /* rad/s; raw is in 1/1000 step */
#define MAG_LSB 0.06f                                     /* uT */
#define MAG_LSB_OVERFLOW 0.15f

/*
 * Shortest period of the LED channels in us. The driver runs at 10, 5, 2.5 and
 * 1.25 ms; stock never asks for less than 9.95. Rates above 100 Hz need a
 * writable poll_delay, see NOTES.md. -DBIO_MIN_PERIOD_US=9950 is as in stock.
 */
#ifndef BIO_MIN_PERIOD_US
#define BIO_MIN_PERIOD_US 1250
#endif

#define PRIV(n) (SENSOR_TYPE_PRIVATE + (n))
#define S(nm, vd, ver, h, ty, mx, res, pw, mn, fifo, st, perm, mxd, fl) \
    {.name = nm, .vendor = vd, .version = ver, .handle = h, .type = ty, .maxRange = mx, .resolution = res, \
     .power = pw, .minDelay = mn, .fifoReservedEventCount = fifo, .fifoMaxEventCount = fifo, \
     .stringType = st, .requiredPermission = perm, .maxDelay = mxd, .flags = fl}
#define STM "STM"
#define AKM "Asahi Kasei Microdevices"
#define AMS "AMS, Inc."
#define SEC "Samsung Electronics"
#define SINC "Samsung Inc."
#define ACT "android.permission.ACTIVITY_RECOGNITION"
#define BODY "android.permission.BODY_SENSORS"
#define HRM_EXT "com.samsung.permission.HRM_EXT"

static const struct sensor_t all_sensors[] = {
    S("LSM6DSL Acceleration Sensor", STM, 1, HUB_ACCEL + 1, SENSOR_TYPE_ACCEL, 78.4532013f, 0.0023942017f, 0.25f,
      2000, 3000, "android.sensor.accelerometer", "", 180000, FLAG_CONTINUOUS),
    S("LSM6DSL Gyroscope Sensor", STM, 1, HUB_GYRO + 1, SENSOR_TYPE_GYRO, 17.4532928f, 0.00061086525f, 6.1f,
      2000, 0, "android.sensor.gyroscope", "", 180000, FLAG_CONTINUOUS),
    S("Acceleration Sensor UnCalibrated", STM, 1, HUB_ACCEL_UNCAL + 1, SENSOR_TYPE_ACCEL_UNCAL, 78.4532013f,
      0.0023942017f, 0.25f, 2000, 3000, "android.sensor.accelerometer_uncalibrated", "", 180000, FLAG_CONTINUOUS),
    S("Gyroscope sensor UnCalibrated", STM, 1, HUB_GYRO_UNCAL + 1, SENSOR_TYPE_GYRO_UNCAL, 17.4532928f,
      0.00061086525f, 6.1f, 2000, 0, "android.sensor.gyroscope_uncalibrated", "", 180000, FLAG_CONTINUOUS),
    S("Interrupt Gyroscope Sensor", STM, 1, HUB_INT_GYRO + 1, PRIV(43), 17.45f, 0.00061f, 0.061f,
      20000, 0, "com.samsung.sensor.interrupt_gyro", "", 20000, FLAG_ON_CHANGE),
    S("AK09916C Magnetic field Sensor", AKM, 1, HUB_MAG + 1, SENSOR_TYPE_MAG, 2000.0f, 0.06f, 6.0f,
      10000, 0, "android.sensor.magnetic_field", "", 200000, FLAG_CONTINUOUS),
    S("Uncalibrated Magnetic Sensor", AKM, 1, HUB_MAG_UNCAL + 1, SENSOR_TYPE_MAG_UNCAL, 2000.0f, 0.06f, 6.0f,
      10000, 600, "android.sensor.magnetic_field_uncalibrated", "", 200000, FLAG_CONTINUOUS),
    S("LPS22H Barometer Sensor", "STMicroelectronics", 1, HUB_PRESSURE + 1, SENSOR_TYPE_PRESSURE, 1260.0f,
      1.0f / 4096.0f, 1.0f, 100000, 300, "android.sensor.pressure", "", 1000000, FLAG_CONTINUOUS),
    S("TMD4906 Proximity Sensor", AMS, 1, HUB_PROX + 1, SENSOR_TYPE_PROXIMITY, 8.0f, 8.0f, 0.75f,
      0, 300, "android.sensor.proximity", "", 0, FLAG_ON_CHANGE | FLAG_WAKE_UP),
    S("TMD4906 lux Sensor", AMS, 1, HUB_LIGHT + 1, SENSOR_TYPE_LIGHT, 60000.0f, 1.0f, 0.75f,
      200000, 0, "android.sensor.light", "", 200000, FLAG_ON_CHANGE),
    S("Proximity Pocket", AMS, 1, HUB_PROX_POCKET + 1, PRIV(53), 8.0f, 8.0f, 0.75f,
      0, 300, "com.samsung.sensor.proximity_pocket", "", 0, FLAG_ON_CHANGE),
    S("TMD4906 RGB IR Sensor", AMS, 1, HUB_LIGHT_IR + 1, PRIV(42), 60000.0f, 1.0f, 0.75f,
      200000, 0, "com.samsung.sensor.light_ir", "", 200000, FLAG_ON_CHANGE),
    S("TMD4906 RGB Sensor", AMS, 1, HUB_LIGHT_CCT + 1, PRIV(51), 60000.0f, 1.0f, 0.75f,
      200000, 0, "com.samsung.sensor.light_cct", "", 200000, FLAG_CONTINUOUS),
    S("Proximity Alert Sensor", SEC, 1, HUB_PROX_ALERT + 1, PRIV(46), 10.0f, 10.0f, 0.75f,
      0, 0, "com.samsung.sensor.proximity_alert", "", 0, FLAG_ON_CHANGE),
    S("Light Flicker Sensor", SEC, 1, HUB_FLICKER + 1, PRIV(47), 60000.0f, 0.0f, 0.0f,
      200000, 0, "com.samsung.sensor.light_flicker", "", 200000, FLAG_ON_CHANGE),
    S("SAMSUNG Step Detector Sensor", SINC, 1, HUB_STEP_DET + 1, SENSOR_TYPE_STEP_DET, 1.0f, 1.0f, 0.3f,
      0, 150, "android.sensor.step_detector", ACT, 0, FLAG_SPECIAL),
    S("SAMSUNG Step Counter Sensor", SINC, 1, HUB_STEP_CNT + 1, SENSOR_TYPE_STEP_CNT, 4294967296.0f, 1.0f, 0.3f,
      0, 0, "android.sensor.step_counter", ACT, 0, FLAG_ON_CHANGE),
    S("SAMSUNG Significant Motion Sensor", SINC, 2, HUB_SIG_MOTION + 1, SENSOR_TYPE_SIG_MOTION, 1.0f, 1.0f, 0.3f,
      -1, 0, "android.sensor.significant_motion", "", 0, FLAG_ONE_SHOT | FLAG_WAKE_UP),
    S("Samsung Rotation Vector", SEC, 1, HUB_RV + 1, SENSOR_TYPE_ROTATION, 1.0f, 5.9604645e-08f, 6.0f,
      10000, 0, "android.sensor.rotation_vector", "", 200000, FLAG_CONTINUOUS),
    S("Samsung Game Rotation Vector", SEC, 1, HUB_GAME_RV + 1, SENSOR_TYPE_GAME_ROTATION, 1.0f, 5.9604645e-08f, 6.0f,
      10000, 300, "android.sensor.game_rotation_vector", "", 200000, FLAG_CONTINUOUS),
    S("SAMSUNG Tilt Detector", SINC, 1, HUB_TILT + 1, SENSOR_TYPE_TILT, 1.0f, 1.0f, 0.3f,
      0, 0, "android.sensor.tilt_detector", "", 0, FLAG_SPECIAL | FLAG_WAKE_UP),
    S("SAMSUNG Pick Up Gesture", SINC, 1, HUB_PICKUP + 1, SENSOR_TYPE_PICKUP, 1.0f, 1.0f, 0.3f,
      -1, 0, "android.sensor.pick_up_gesture", "", 0, FLAG_ONE_SHOT | FLAG_WAKE_UP),
    S("SAMSUNG Thermistor Sensor", SINC, 2, HUB_THERMISTOR + 1, PRIV(52), 1.0f, 1.0f, 0.3f,
      -1, 0, "com.samsung.sensor.thermistor", "", 0, FLAG_ONE_SHOT | FLAG_WAKE_UP),
    S("SAMSUNG Wake Up Motion", SINC, 1, HUB_WAKE_MOTION + 1, PRIV(54), 1.0f, 1.0f, 0.3f,
      0, 0, "com.samsung.sensor.wake_up_motion", "", 0, FLAG_SPECIAL | FLAG_WAKE_UP),
    S("SX9320 Grip Sensor", "SEMTECH", 512, GRIP_HANDLE, PRIV(24), 5.0f, 5.0f, 0.75f,
      0, 0, "com.samsung.sensor.grip", "", 0, FLAG_ON_CHANGE | FLAG_WAKE_UP),
    S("MAX86915 Rear ALS", "MAXIM", 1, BIO(H_BIO_ALS), PRIV(41), 524287.0f, 1.0f, 1.0f,
      10000, 0, "com.samsung.sensor.bio_alc", HRM_EXT, 10000, FLAG_CONTINUOUS),
    S("MAX86915 Rear PROX", "MAXIM", 1, BIO(H_BIO_PROX), PRIV(44), 3.0f, 1.0f, 1.0f,
      0, 0, "com.samsung.sensor.rear_prox_detect", HRM_EXT, 10000, FLAG_ON_CHANGE),
    S("MAX86915 IR", "MAXIM", 1, BIO(H_BIO_IR), PRIV(35), 524287.0f, 1.0f, 1.0f,
      BIO_MIN_PERIOD_US, 0, "com.samsung.sensor.hrm_led_ir", BODY, 10000, FLAG_CONTINUOUS),
    S("MAX86915 RED", "MAXIM", 1, BIO(H_BIO_RED), PRIV(36), 524287.0f, 1.0f, 1.0f,
      BIO_MIN_PERIOD_US, 0, "com.samsung.sensor.hrm_led_red", BODY, 10000, FLAG_CONTINUOUS),
    S("MAX86915 GREEN", "MAXIM", 1, BIO(H_BIO_GREEN), PRIV(37), 524287.0f, 1.0f, 1.0f,
      BIO_MIN_PERIOD_US, 0, "com.samsung.sensor.hrm_led_green", BODY, 10000, FLAG_CONTINUOUS),
    S("MAX86915 BLUE", "MAXIM", 1, BIO(H_BIO_BLUE), PRIV(38), 524287.0f, 1.0f, 1.0f,
      BIO_MIN_PERIOD_US, 0, "com.samsung.sensor.hrm_led_blue", BODY, 10000, FLAG_CONTINUOUS),
    S("MAX86915 HRM RAW", "MAXIM", 1, BIO(H_BIO_RAW), PRIV(25), 524287.0f, 1.0f, 1.0f,
      10000, 0, "com.samsung.sensor.bio", "", 10000, FLAG_CONTINUOUS),
};
#define N_SENSORS (sizeof(all_sensors) / sizeof(all_sensors[0]))

/* How each hub sensor is read: IIO device name, record size without/with time. */
enum { VIA_BATCH_IO, VIA_POLL_DELAY };
#define HUB_MAX 37
static const struct hub_info {
    const char *iio;
    uint8_t rec;       /* record size, the 8-byte timestamp included */
    uint8_t via;       /* how the period is set */
    bool flush_inline; /* flush-complete comes as a zero record in the same buffer */
} hub_info[HUB_MAX] = {
    [HUB_ACCEL] = {"accelerometer_sensor", 14, VIA_BATCH_IO, true},
    [HUB_GYRO] = {"gyro_sensor", 20, VIA_BATCH_IO, true},
    [HUB_MAG_UNCAL] = {"uncal_geomagnetic_sensor", 21, VIA_BATCH_IO, true},
    [HUB_MAG] = {"geomagnetic_sensor", 16, VIA_POLL_DELAY, true},
    [HUB_PRESSURE] = {"pressure_sensor", 20, VIA_BATCH_IO, true},
    [HUB_PROX] = {"proximity_sensor", 9, VIA_BATCH_IO, false},
    [HUB_LIGHT] = {"light_sensor", 26, VIA_POLL_DELAY, false},
    [HUB_STEP_DET] = {"step_det_sensor", 9, VIA_BATCH_IO, true},
    [HUB_SIG_MOTION] = {"sig_motion_sensor", 9, VIA_POLL_DELAY, false},
    [HUB_GYRO_UNCAL] = {"uncal_gyro_sensor", 32, VIA_POLL_DELAY, true},
    [HUB_GAME_RV] = {"game_rotation_vector", 25, VIA_BATCH_IO, true},
    [HUB_RV] = {"rotation_vector_sensor", 25, VIA_BATCH_IO, true},
    [HUB_STEP_CNT] = {"step_cnt_sensor", 16, VIA_POLL_DELAY, false},
    [HUB_LIGHT_IR] = {"light_ir_sensor", 20, VIA_POLL_DELAY, false},
    [HUB_INT_GYRO] = {"interrupt_gyro_sensor", 20, VIA_POLL_DELAY, false},
    [HUB_TILT] = {"tilt_detector", 9, VIA_POLL_DELAY, false},
    [HUB_PICKUP] = {"pickup_gesture", 9, VIA_POLL_DELAY, false},
    [HUB_PROX_ALERT] = {"proximity_alert_sensor", 9, VIA_POLL_DELAY, false},
    [HUB_FLICKER] = {"light_flicker_sensor", 10, VIA_POLL_DELAY, false},
    [HUB_LIGHT_CCT] = {"light_cct_sensor", 26, VIA_POLL_DELAY, false},
    [HUB_ACCEL_UNCAL] = {"uncal_accel_sensor", 20, VIA_BATCH_IO, false},
    [HUB_THERMISTOR] = {"thermistor_sensor", 11, VIA_POLL_DELAY, false},
    [HUB_PROX_POCKET] = {"proximity_pocket", 9, VIA_POLL_DELAY, false},
    [HUB_WAKE_MOTION] = {"wake_up_motion", 9, VIA_POLL_DELAY, false},
};
#define META_NAME "meta_event"
#define META_REC 16 /* s32 what, s32 sensor, u64 time (0) */
#define BUFFER_LENGTH "1000"

/* ---- state ----------------------------------------------------------- */

/* Sources in the epoll set: one per hub sensor number, then these. */
enum { SRC_META = HUB_MAX, SRC_GRIP, SRC_BIO, N_SRC, SRC_WAKE };
enum { RD_RECORDS = 64, REC_MAX = 32 };

struct source {
    _Atomic int fd;
    int iio;       /* N of iio:deviceN */
    char dir[128]; /* sysfs directory of the input device */
    /* the rest belongs to the poll thread */
    unsigned rec, len, misses;
    int64_t last_ts;
    bool skew_logged;
    uint8_t buf[RD_RECORDS * REC_MAX] __attribute__((aligned(8)));
};

/* What the optical sensor's driver is doing. */
enum bio_mode { BIO_OFF, BIO_MODE_RAW, BIO_MODE_ALS, BIO_MODE_PROX, BIO_MODE_LEDS };

struct ctx {
    struct sensors_poll_device_1 dev;
    int ep, wake;
    pthread_mutex_t ctl; /* held by activate/batch, never waited for by poll() */

    /* indexed by position in all_sensors */
    _Atomic bool active[N_SENSORS];
    _Atomic bool fresh[N_SENSORS]; /* just enabled: forget the last timestamp */
    _Atomic int flushes[N_SENSORS];
    _Atomic uint64_t off_later; /* one-shot sensors that fired */

    struct source src[N_SRC];
    float mag_uncal_lsb;

    /* optical sensor */
    _Atomic int bio_mode;
    _Atomic int64_t bio_since;  /* ignore events from before this moment */
    _Atomic bool bio_als_ended; /* tell the ALS client that its data stopped */
    _Atomic int bio_threshold;
    unsigned bio_leds;          /* LEDs switched on in the driver, bit 0 = IR */
    int bio_last_ambient;       /* ALS or PROX, whichever was enabled last */
    int64_t bio_period;
    int bio_dev;                /* /dev/max_hrm */
    int32_t bio_ch[4];
    float bio_prox_last, bio_flicker;
    bool bio_got, bio_dropped, bio_was_off;

    bool grip_got, grip_dropped;
    float grip_value;

    bool rt_done;
    unsigned next_src;
    sensors_event_t spill[64]; /* events that did not fit the caller's array */
    int spill_n, spill_pos;
};

static struct sensor_t list[N_SENSORS]; /* the sensors this phone has */
static int8_t handle_index[128];        /* handle -> all_sensors index, -1 = none */
static uint64_t wake_sources;           /* sources with wake-up sensors */

static int index_of(int handle) {
    return handle >= 0 && handle < 128 ? handle_index[handle] : -1;
}
#define HUB_INDEX(hub) ((unsigned)handle_index[(hub) + 1])
#define BIO_INDEX(h) ((unsigned)handle_index[BIO(h)])
#define GRIP_INDEX ((unsigned)handle_index[GRIP_HANDLE])

__attribute__((constructor)) static void init_tables(void) {
    memset(handle_index, -1, sizeof handle_index);
    for (unsigned i = 0; i < N_SENSORS; i++) {
        handle_index[all_sensors[i].handle] = (int8_t)i;
        if (all_sensors[i].flags & FLAG_WAKE_UP) {
            int h = all_sensors[i].handle;
            wake_sources |= 1ull << (h == GRIP_HANDLE ? SRC_GRIP : h - 1);
        }
    }
}

/* ---- files ----------------------------------------------------------- */

#ifdef SENSORS_TEST
/* The test runs against a directory tree and plays the kernel's part. */
int test_ioctl(int fd, unsigned long req, void *arg);
int test_write(const char *path, const char *text);
#define dev_ioctl(fd, req, arg) test_ioctl(fd, req, arg)
static const char *root(void) {
    const char *r = getenv("SENSORS_TEST_ROOT");
    return r ? r : "/nonexistent";
}
#else
#define dev_ioctl(fd, req, arg) ioctl(fd, req, arg)
#define root() ""
#endif

#define PATH_LEN 256
__attribute__((format(printf, 2, 3))) static const char *path(char out[PATH_LEN], const char *fmt, ...) {
    int n = snprintf(out, PATH_LEN, "%s", root());
    va_list ap;
    va_start(ap, fmt);
    if (n >= 0 && n < PATH_LEN) vsnprintf(out + n, (size_t)(PATH_LEN - n), fmt, ap);
    va_end(ap);
    return out;
}

/* One write() per value: sysfs handles each write as a command. Some stores of
 * this kernel return 0 for success (poll_delay), so only < 0 is a failure. */
static int put(const char *file, const char *text) {
    int fd = open(file, O_WRONLY | O_CLOEXEC);
    int e = 0;
    if (fd < 0) {
        e = -errno;
    } else {
        if (write(fd, text, strlen(text)) < 0) e = -errno;
        close(fd);
    }
#ifdef SENSORS_TEST
    if (!e) e = test_write(file + strlen(root()), text);
#endif
    if (e) ALOGE("write '%s' to %s: %s", text, file, strerror(-e));
    return e;
}
static int get(const char *file, char *out, size_t cap) {
    int fd = open(file, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -errno;
    ssize_t n = read(fd, out, cap - 1);
    int e = n < 0 ? -errno : 0;
    close(fd);
    out[n > 0 ? n : 0] = 0;
    out[strcspn(out, "\n")] = 0;
    return e;
}

static int64_t now_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_BOOTTIME, &t);
    return t.tv_sec * 1000000000ll + t.tv_nsec;
}
static void wake_poll(struct ctx *c) {
    uint64_t one = 1;
    if (write(c->wake, &one, sizeof one) < 0) ALOGE("eventfd: %s", strerror(errno));
}

/* ---- finding devices ------------------------------------------------- */

static void watch(struct ctx *c, unsigned src, int fd) {
    struct epoll_event e = {.events = EPOLLIN, .data.u32 = src};
    /* Keeps the phone awake from the event until the framework has it. */
    if (src < N_SRC && (wake_sources >> src & 1)) e.events |= EPOLLWAKEUP;
    if (epoll_ctl(c->ep, EPOLL_CTL_ADD, fd, &e)) ALOGE("epoll: %s", strerror(errno));
}

/* Open the IIO buffers that are not open yet. */
static void find_iio(struct ctx *c) {
    char p[PATH_LEN], name[64];
    DIR *d = opendir(path(p, "/sys/bus/iio/devices"));
    if (!d) {
        ALOGE("%s: %s", p, strerror(errno));
        return;
    }
    for (struct dirent *e; (e = readdir(d));) {
        int n;
        if (sscanf(e->d_name, "iio:device%d", &n) != 1) continue;
        if (get(path(p, "/sys/bus/iio/devices/iio:device%d/name", n), name, sizeof name)) continue;
        int src = strcmp(name, META_NAME) ? -1 : SRC_META;
        for (int h = 0; h < HUB_MAX && src < 0; h++)
            if (hub_info[h].iio && !strcmp(name, hub_info[h].iio)) src = h;
        if (src < 0 || c->src[src].fd >= 0) continue;
        int fd = open(path(p, "/dev/iio:device%d", n), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) {
            ALOGE("%s (%s): %s", p, name, strerror(errno));
            continue;
        }
        c->src[src].iio = n;
        c->src[src].rec = src == SRC_META ? META_REC : hub_info[src].rec;
        c->src[src].fd = fd;
        watch(c, (unsigned)src, fd);
    }
    closedir(d);
}

/* Input devices of the sensors have a link to their sysfs directory here. */
static void find_input(struct ctx *c, unsigned src, const char *name) {
    struct source *s = &c->src[src];
    char p[PATH_LEN];
    int n = -1;
    if (s->fd >= 0) return;
    snprintf(s->dir, sizeof s->dir, "/sys/class/sensor_event/symlink/%s", name);
    DIR *d = opendir(path(p, "%s", s->dir));
    if (!d) {
        ALOGE("%s: %s", p, strerror(errno));
        return;
    }
    for (struct dirent *e; n < 0 && (e = readdir(d));)
        if (sscanf(e->d_name, "event%d", &n) != 1) n = -1;
    closedir(d);
    int fd = n < 0 ? -1 : open(path(p, "/dev/input/event%d", n), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        ALOGE("%s: no input device (%s)", name, strerror(errno));
        return;
    }
    /* Let the kernel stamp events with the clock Android wants. */
    int clk = CLOCK_BOOTTIME;
    if (dev_ioctl(fd, EVIOCSCLOCKID, &clk)) ALOGE("%s: EVIOCSCLOCKID: %s", name, strerror(errno));
    s->rec = sizeof(struct input_event);
    s->fd = fd;
    watch(c, src, fd);
}

/* ---- hub control ----------------------------------------------------- */

static int iio_put(struct ctx *c, unsigned src, const char *file, const char *text) {
    char p[PATH_LEN];
    return put(path(p, "/sys/bus/iio/devices/iio:device%d/%s", c->src[src].iio, file), text);
}
static int iio_buffer(struct ctx *c, unsigned src, bool on) {
    if (on) iio_put(c, src, "buffer/length", BUFFER_LENGTH); /* room for bursts; not fatal */
    return iio_put(c, src, "buffer/enable", on ? "1" : "0");
}

/* The hub's enable file holds a bit mask. The driver acts on one changed bit
 * per write only, so change exactly one. */
static int hub_enable(unsigned hub, bool on) {
    char p[PATH_LEN], t[32], *end;
    int e = get(path(p, "/sys/class/sensors/ssp_sensor/enable"), t, sizeof t);
    if (e) {
        ALOGE("%s: %s", p, strerror(-e));
        return e;
    }
    uint64_t was = strtoull(t, &end, 10), mask = was;
    if (end == t) return -EIO;
    if (on) mask |= 1ull << hub;
    else mask &= ~(1ull << hub);
    if (mask == was) return 0;
    snprintf(t, sizeof t, "%llu", (unsigned long long)mask);
    return put(p, t);
}

static int hub_activate(struct ctx *c, unsigned i, bool on) {
    unsigned hub = (unsigned)all_sensors[i].handle - 1;
    if (c->src[hub].fd < 0 && on) find_iio(c); /* late driver? */
    atomic_fetch_and(&c->off_later, ~(1ull << i));
    c->flushes[i] = 0;
    if (c->src[hub].fd < 0) return on ? -ENODEV : hub_enable(hub, false);
    int e;
    if (on) {
        if (c->active[i]) return 0;
        /* A one-shot that fired may still be on in the hub, and "on" would then do
         * nothing. (Not for the others: off resets the period set by batch.) */
        if ((all_sensors[i].flags & FLAG_MODE_MASK) == FLAG_ONE_SHOT && (e = hub_enable(hub, false))) return e;
        /* Buffer first: events sent while it is off are lost. */
        if ((e = iio_buffer(c, hub, true))) return e;
        c->fresh[i] = true;
        c->active[i] = true;
        if (!(e = hub_enable(hub, true))) return 0;
        c->active[i] = false;
        iio_buffer(c, hub, false);
        return e;
    }
    c->active[i] = false; /* poll() drops whatever is still queued */
    e = hub_enable(hub, false);
    int e2 = iio_buffer(c, hub, false);
    return e ? e : e2;
}

static int hub_batch(struct ctx *c, unsigned i, int flags, int64_t period, int64_t latency) {
    unsigned hub = (unsigned)all_sensors[i].handle - 1;
    char p[PATH_LEN], t[32];
    if (c->src[hub].fd < 0) find_iio(c);
    if (c->src[hub].fd < 0) return -ENODEV;
    if (hub_info[hub].via == VIA_POLL_DELAY) {
        snprintf(t, sizeof t, "%lld", (long long)period);
        return iio_put(c, hub, "poll_delay", t);
    }
    /* The driver reads both numbers in ns and cuts them to whole ms. */
    struct { int64_t latency, period; int32_t flags; } arg = {latency, period, flags};
    int fd = open(path(p, "/dev/batch_io"), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        int e = -errno;
        ALOGE("%s: %s", p, strerror(-e));
        return e;
    }
    int e = dev_ioctl(fd, _IOC(_IOC_READ, 0xfc, hub, 8), &arg) < 0 ? -errno : 0;
    if (e) ALOGE("batch %s: %s", all_sensors[i].name, strerror(-e));
    close(fd);
    return e;
}

/* ---- optical sensor control ------------------------------------------ */

static bool on(struct ctx *c, int bio_handle) { return c->active[BIO_INDEX(bio_handle)]; }

static int bio_put(struct ctx *c, const char *file, const char *text) {
    char p[PATH_LEN];
    return put(path(p, "%s/%s", c->src[SRC_BIO].dir, file), text);
}
/* If the driver does not take the rate, the LEDs run at 100 Hz: put() logs it, and
 * slower data is better than none. */
static void bio_rate(struct ctx *c) {
    static const int64_t periods[] = {1250000, 2500000, 5000000};
    int64_t want = 10000000;
    char t[16];
    for (int k = 0; k < 3; k++) /* the slowest one that is not slower than asked */
        if (c->bio_period < want) want = periods[2 - k];
    /* 9.95 ms is how the framework writes 100 Hz for this sensor. */
    if (c->bio_period >= 9900000) want = 10000000;
    snprintf(t, sizeof t, "%lld", (long long)want);
    bio_put(c, "poll_delay", t);
}

/*
 * The chip does one thing at a time: ambient light, proximity, the heart-rate
 * mode (infrared + red) or any set of the four LEDs. Pick the driver mode that
 * serves the active sensors. Stock picks the one enabled last, so enabling
 * HRM RAW silences GREEN and BLUE; here the LED mode wins, because its samples
 * hold all that HRM RAW wants.
 */
static int bio_apply(struct ctx *c) {
    static const char *const bio_cmd[] = {[BIO_MODE_RAW] = "1", [BIO_MODE_ALS] = "2", [BIO_MODE_PROX] = "3"};
    unsigned leds = 0;
    int mode = BIO_OFF, e = 0;
    for (int k = 0; k < 4; k++) leds |= (unsigned)on(c, H_BIO_IR + k) << k;
    if (leds) mode = BIO_MODE_LEDS;
    else if (on(c, H_BIO_RAW)) mode = BIO_MODE_RAW;
    else if (on(c, H_BIO_ALS) && on(c, H_BIO_PROX)) mode = c->bio_last_ambient;
    else if (on(c, H_BIO_ALS)) mode = BIO_MODE_ALS;
    else if (on(c, H_BIO_PROX)) mode = BIO_MODE_PROX;
    if (leds && on(c, H_BIO_RAW)) leds |= 3;

    if (mode != c->bio_mode) {
        if (c->bio_mode == BIO_MODE_ALS && on(c, H_BIO_ALS)) c->bio_als_ended = true;
        /* The driver counts "on" commands, so always go through off. */
        if (c->bio_mode != BIO_OFF) e = bio_put(c, "enable", "0");
        c->bio_leds = 0;
        c->bio_mode = BIO_OFF;
        c->bio_since = now_ns();
        if (e) return e;
        if (mode == BIO_MODE_LEDS || mode == BIO_MODE_RAW) bio_rate(c);
        c->bio_mode = mode;
        wake_poll(c);
        if (mode != BIO_OFF && mode != BIO_MODE_LEDS) e = bio_put(c, "enable", bio_cmd[mode]);
    }
    if (mode == BIO_MODE_LEDS) {
        unsigned first = !c->bio_leds;
        char t[8];
        for (unsigned k = 0; k < 4 && !e; k++) /* on before off: with no LED left the driver stops */
            if (leds & ~c->bio_leds & 1u << k) {
                snprintf(t, sizeof t, "%u", 10 + k);
                if (!(e = bio_put(c, "enable", t))) c->bio_leds |= 1u << k;
            }
        for (unsigned k = 0; k < 4 && !e; k++)
            if (c->bio_leds & ~leds & 1u << k) {
                snprintf(t, sizeof t, "-%u", 10 + k);
                if (!(e = bio_put(c, "enable", t))) c->bio_leds &= ~(1u << k);
            }
        /* Starting programs 100 Hz whatever was asked; other rates need a second write. */
        if (first && !e && c->bio_period < 9900000) bio_rate(c);
    }
    return e;
}

static int bio_activate(struct ctx *c, unsigned i, bool en) {
    int h = all_sensors[i].handle - 64;
    char p[PATH_LEN], t[16];
    if (c->active[i] == en) return 0;
    if (en) {
        find_input(c, SRC_BIO, "hrm_sensor");
        if (c->src[SRC_BIO].fd < 0) return -ENODEV;
        if (h == H_BIO_ALS || h == H_BIO_PROX) {
            /* Refuse rather than accept and stay silent. */
            if (c->bio_mode == BIO_MODE_RAW || c->bio_mode == BIO_MODE_LEDS) {
                ALOGW("%s: the chip is busy with the LED channels", all_sensors[i].name);
                return -EBUSY;
            }
            c->bio_last_ambient = h == H_BIO_ALS ? BIO_MODE_ALS : BIO_MODE_PROX;
        }
        if (h == H_BIO_PROX) {
            int thd = get(path(p, "/sys/class/sensors/hrm_sensor/prox_thd"), t, sizeof t) ? 0 : atoi(t);
            c->bio_threshold = thd > 0 ? thd : 100000;
        }
        c->fresh[i] = true;
    }
    c->flushes[i] = 0;
    c->active[i] = en;
    int e = bio_apply(c);
    if (e && en) {
        c->active[i] = false;
        bio_apply(c);
    }
    return e;
}

static int bio_batch(struct ctx *c, unsigned i, int64_t period) {
    int h = all_sensors[i].handle - 64;
    if (h < H_BIO_IR || period == c->bio_period) return 0;
    c->bio_period = period; /* one rate for all four LEDs: the last request counts */
    if (c->bio_mode == BIO_MODE_LEDS) bio_rate(c);
    return 0;
}

/* ---- grip control ---------------------------------------------------- */

static int grip_activate(struct ctx *c, unsigned i, bool en) {
    char p[PATH_LEN];
    if (c->active[i] == en) return 0;
    if (en) find_input(c, SRC_GRIP, "grip_sensor");
    if (c->src[SRC_GRIP].fd < 0) return en ? -ENODEV : 0;
    c->flushes[i] = 0;
    c->fresh[i] = en;
    c->active[i] = en; /* before the write: the driver reports the current state at once */
    int e = put(path(p, "%s/enable", c->src[SRC_GRIP].dir), en ? "1" : "0");
    if (e && en) c->active[i] = false;
    return e;
}

/* ---- control entry points -------------------------------------------- */

static void ctl_unlock(struct ctx *c) {
    /* Switch off one-shot sensors that poll() saw firing. Whoever holds the lock
     * does it; look again after unlocking in case poll() just missed the lock. */
    for (;;) {
        uint64_t m = atomic_exchange(&c->off_later, 0);
        for (unsigned i = 0; m; i++, m >>= 1)
            if ((m & 1) && !c->active[i]) hub_activate(c, i, false); /* active: armed again already */
        pthread_mutex_unlock(&c->ctl);
        if (!c->off_later || pthread_mutex_trylock(&c->ctl)) return;
    }
}

static int hal_activate(struct sensors_poll_device_1 *dev, int handle, int enabled) {
    struct ctx *c = (struct ctx *)dev;
    int i = index_of(handle);
    if (i < 0) return -EINVAL;
    pthread_mutex_lock(&c->ctl);
    int e = handle == GRIP_HANDLE ? grip_activate(c, (unsigned)i, enabled)
            : handle >= 64        ? bio_activate(c, (unsigned)i, enabled)
                                  : hub_activate(c, (unsigned)i, enabled);
    ctl_unlock(c);
    ALOGI("%s %s: %d", enabled ? "on" : "off", all_sensors[i].name, e);
    return e;
}

static int hal_batch(struct sensors_poll_device_1 *dev, int handle, int flags, int64_t period, int64_t latency) {
    struct ctx *c = (struct ctx *)dev;
    int i = index_of(handle);
    if (i < 0 || period < 0 || latency < 0) return -EINVAL;
    const struct sensor_t *s = &all_sensors[i];
    if (period > s->maxDelay * 1000) period = s->maxDelay * 1000;
    else if (period < s->minDelay * 1000ll) period = s->minDelay * 1000ll;
    if (handle == GRIP_HANDLE) return 0;
    pthread_mutex_lock(&c->ctl);
    int e = handle >= 64 ? bio_batch(c, (unsigned)i, period) : hub_batch(c, (unsigned)i, flags, period, latency);
    ctl_unlock(c);
    return e;
}
static int hal_set_delay(struct sensors_poll_device_1 *dev, int handle, int64_t ns) {
    return hal_batch(dev, handle, 0, ns, 0);
}

static int hal_flush(struct sensors_poll_device_1 *dev, int handle) {
    struct ctx *c = (struct ctx *)dev;
    int i = index_of(handle);
    if (i < 0 || !c->active[i] || (all_sensors[i].flags & FLAG_MODE_MASK) == FLAG_ONE_SHOT) return -EINVAL;
    atomic_fetch_add(&c->flushes[i], 1);
    if (handle >= 64) {
        /* These have no FIFO, and the optical driver's own flush report has no
         * SYN_REPORT, so it would wait for the next sample. poll() answers. */
        wake_poll(c);
        return 0;
    }
    /* The hub answers through the sensor's buffer or the meta buffer. Can take up
     * to a second, so not under the lock. */
    char p[PATH_LEN], t[8];
    snprintf(t, sizeof t, "%d", handle - 1);
    int e = put(path(p, "/sys/class/sensors/ssp_sensor/ssp_flush"), t);
    if (e) atomic_fetch_sub(&c->flushes[i], 1);
    return e ? -EINVAL : 0;
}

/* ---- events ---------------------------------------------------------- */

struct out {
    sensors_event_t *ev;
    int cap, n;
};
static sensors_event_t *emit(struct ctx *c, struct out *o, unsigned i, int64_t ts) {
    sensors_event_t *e;
    if (o->n < o->cap) {
        e = &o->ev[o->n++];
    } else {
        if (c->spill_n == (int)(sizeof c->spill / sizeof c->spill[0])) c->spill_n--; /* cannot happen, see service_input */
        e = &c->spill[c->spill_n++];
    }
    memset(e, 0, sizeof *e);
    e->version = sizeof *e;
    e->sensor = all_sensors[i].handle;
    e->type = all_sensors[i].type;
    e->timestamp = ts;
    return e;
}
static void emit_flushed(struct ctx *c, struct out *o, unsigned i) {
    int n = c->flushes[i];
    while (n > 0 && !atomic_compare_exchange_weak(&c->flushes[i], &n, n - 1)) {}
    if (n <= 0 || !c->active[i]) return; /* nobody asked */
    sensors_event_t *e = emit(c, o, i, 0);
    e->version = META_DATA_VERSION;
    e->type = SENSOR_TYPE_META;
    e->sensor = 0;
    e->meta.what = META_FLUSH_COMPLETE;
    e->meta.sensor = all_sensors[i].handle;
}

/* Time per sensor always moves forward. */
static int64_t forward(struct ctx *c, struct source *s, unsigned i, int64_t ts) {
    if (atomic_exchange(&c->fresh[i], false)) {
        s->last_ts = 0;
        s->skew_logged = false;
    }
    if (ts <= s->last_ts) ts = s->last_ts + 1;
    return s->last_ts = ts;
}

static int16_t s16(const uint8_t *p) { int16_t v; memcpy(&v, p, 2); return v; }
static uint16_t u16(const uint8_t *p) { uint16_t v; memcpy(&v, p, 2); return v; }
static int32_t s32(const uint8_t *p) { int32_t v; memcpy(&v, p, 4); return v; }
static uint32_t u32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static int64_t s64(const uint8_t *p) { int64_t v; memcpy(&v, p, 8); return v; }

static void decode(struct ctx *c, unsigned hub, const uint8_t *r, sensors_event_t *e) {
    float *d = e->data, k;
    switch (hub) {
    case HUB_ACCEL_UNCAL:
        for (int j = 3; j < 6; j++) d[j] = s16(r + 2 * j) * ACCEL_LSB;
        /* fallthrough */
    case HUB_ACCEL:
        for (int j = 0; j < 3; j++) d[j] = s16(r + 2 * j) * ACCEL_LSB;
        if (hub == HUB_ACCEL) e->vec.status = ACCURACY_HIGH;
        break;
    case HUB_GYRO_UNCAL:
        for (int j = 3; j < 6; j++) d[j] = (float)s32(r + 4 * j) * GYRO_LSB;
        /* fallthrough */
    case HUB_GYRO:
    case HUB_INT_GYRO:
        for (int j = 0; j < 3; j++) d[j] = (float)s32(r + 4 * j) * GYRO_LSB;
        if (hub != HUB_GYRO_UNCAL) e->vec.status = ACCURACY_HIGH;
        break;
    case HUB_MAG:
        k = r[7] ? MAG_LSB_OVERFLOW : MAG_LSB;
        for (int j = 0; j < 3; j++) d[j] = s16(r + 2 * j) * k;
        e->vec.status = (int8_t)r[6];
        break;
    case HUB_MAG_UNCAL:
        k = r[12] ? MAG_LSB_OVERFLOW : c->mag_uncal_lsb;
        for (int j = 0; j < 6; j++) d[j] = s16(r + 2 * j) * k;
        break;
    case HUB_PRESSURE: d[0] = (float)s32(r) / 4096.0f; break;
    case HUB_LIGHT: d[2] = (float)u32(r); /* fallthrough */
    case HUB_LIGHT_CCT:
        d[0] = (float)u32(r);
        d[1] = (float)s32(r + 4);
        break;
    case HUB_LIGHT_IR:
        for (int j = 0; j < 5; j++) d[j] = u16(r + 2 * j);
        d[5] = r[10];
        d[6] = r[11];
        break;
    case HUB_FLICKER: d[0] = s16(r); break;
    case HUB_PROX: d[0] = r[0] == 0 ? 8.0f : r[0] == 1 ? 0.0f : r[0] == 2 ? 4.0f : 9.0f; break;
    case HUB_PROX_POCKET: d[0] = r[0] ? 0.0f : 8.0f; break;
    case HUB_RV:
    case HUB_GAME_RV:
        for (int j = 0; j < 4; j++) d[j] = (float)s32(r + 4 * j) / 1000000.0f;
        d[4] = (float)(int8_t)r[16] / 10.0f;
        break;
    case HUB_STEP_CNT: e->step_counter = (uint64_t)s64(r); break;
    case HUB_SIG_MOTION:
    case HUB_PICKUP: d[0] = 1.0f; break;
    case HUB_THERMISTOR:
        d[0] = r[0];
        d[1] = s16(r + 1) / 10.0f;
        break;
    default: d[0] = r[0]; break; /* step detector, tilt, wake-up motion, proximity alert */
    }
}

static void lost(struct ctx *c, unsigned src, const char *why) {
    /* Out of the epoll set, or it would report forever. */
    int fd = c->src[src].fd;
    ALOGE("source %u gone: %s", src, why);
    epoll_ctl(c->ep, EPOLL_CTL_DEL, fd, NULL);
    c->src[src].len = c->src[src].misses = 0;
    c->src[src].fd = -1;
    close(fd);
}

/* Read as many whole records as fit. Returns the number, 0 when there is no more. */
static unsigned fill(struct ctx *c, unsigned src, unsigned max) {
    struct source *s = &c->src[src];
    if (max > RD_RECORDS) max = RD_RECORDS;
    ssize_t n = read(s->fd, s->buf + s->len, max * s->rec - s->len);
    if (n < 0) {
        /* EINVAL: buffer never enabled so far */
        if (errno != EAGAIN && errno != EINTR && errno != EINVAL) lost(c, src, strerror(errno));
        return 0;
    }
    if (n == 0) {
        lost(c, src, "end of file");
        return 0;
    }
    s->misses = 0;
    s->len += (unsigned)n;
    return s->len / s->rec;
}
static void keep_rest(struct source *s, unsigned nrec) {
    unsigned used = nrec * s->rec;
    s->len -= used;
    if (used && s->len) memmove(s->buf, s->buf + used, s->len);
}

static void service_iio(struct ctx *c, unsigned src, struct out *o) {
    struct source *s = &c->src[src];
    if (o->n >= o->cap) return;
    unsigned n = fill(c, src, (unsigned)(o->cap - o->n));
    if (n == 0) {
        /* This thread has real-time priority: never let it spin on a device that
         * says "readable" and gives nothing. */
        if (s->fd >= 0 && ++s->misses > 1000) lost(c, src, "readable, but no data");
        return;
    }
    if (src == SRC_META) {
        for (unsigned r = 0; r < n; r++) {
            int32_t hub = s32(s->buf + r * META_REC + 4); /* "what" is not always set */
            if (hub >= 0 && hub < HUB_MAX && hub_info[hub].iio) emit_flushed(c, o, HUB_INDEX(hub));
        }
        keep_rest(s, n);
        return;
    }
    unsigned i = HUB_INDEX(src), tail = s->rec - 8;
    int64_t now = now_ns(), ahead = 0;
    /*
     * The hub stamps samples with its own copy of the boot clock, which it sets
     * from messages of ours. Until the first few have passed it can be ahead. A
     * sample cannot be younger than this read: shift the whole read back, so the
     * distances between its samples stay as they are.
     */
    for (unsigned r = 0; r < n; r++) {
        int64_t d = s64(s->buf + r * s->rec + tail) - now;
        if (d > ahead) ahead = d;
    }
    for (unsigned r = 0; r < n && c->active[i]; r++) {
        const uint8_t *p = s->buf + r * s->rec;
        int64_t ts = s64(p + tail);
        if (ts == 0 && hub_info[src].flush_inline) {
            emit_flushed(c, o, i);
            continue;
        }
        ts = forward(c, s, i, ts > 0 ? ts - ahead : now);
        decode(c, src, p, emit(c, o, i, ts));
        if (ahead > 0 && !s->skew_logged) {
            ALOGW("%s: hub clock %lld us ahead", all_sensors[i].name, (long long)ahead / 1000);
            s->skew_logged = true;
        }
        if ((all_sensors[i].flags & FLAG_MODE_MASK) == FLAG_ONE_SHOT) {
            c->active[i] = false;
            atomic_fetch_or(&c->off_later, 1ull << i);
            if (!pthread_mutex_trylock(&c->ctl)) ctl_unlock(c);
        }
    }
    keep_rest(s, n);
}

/* Mains flicker (100 or 120 Hz) in the 200 ambient samples the driver keeps, taken
 * at 400 Hz. Both frequencies complete whole cycles in that window. -1 = neither. */
static float bio_detect_flicker(struct ctx *c) {
    uint32_t v[256] = {0};
    enum { N = 200 };
    char p[PATH_LEN];
    if (c->bio_dev < 0) c->bio_dev = open(path(p, "/dev/max_hrm"), O_RDONLY | O_CLOEXEC);
    if (c->bio_dev < 0 || dev_ioctl(c->bio_dev, _IOC(_IOC_READ, 0xfd, 1, 8), v) < 0) return -1.0f;
    float mean = 0, var = 0, share[2];
    for (int j = 0; j < N; j++) mean += (float)v[j] / N;
    for (int j = 0; j < N; j++) var += ((float)v[j] - mean) * ((float)v[j] - mean) / N;
    for (int f = 0; f < 2; f++) {
        float k = 2.0f * cosf((float)(2 * M_PI) * (f ? 120.0f : 100.0f) / 400.0f), a = 0, b = 0;
        for (int j = 0; j < N; j++) {
            float t = (float)v[j] - mean + k * a - b;
            b = a;
            a = t;
        }
        /* part of the variance that this one frequency explains, 0..1 */
        share[f] = var > 0 ? 2.0f * (a * a + b * b - k * a * b) / ((float)N * N * var) : 0;
    }
    if (var < 1.0f || (share[0] < 0.2f && share[1] < 0.2f)) return -1.0f;
    return share[0] >= share[1] ? 100.0f : 120.0f;
}

static void bio_sample(struct ctx *c, struct out *o, int64_t ts) {
    struct source *s = &c->src[SRC_BIO];
    int mode = c->bio_mode;
    unsigned i;
    sensors_event_t *e;
    if (mode == BIO_MODE_ALS && c->active[i = BIO_INDEX(H_BIO_ALS)]) {
        /* {level, last flicker}, {-1, flicker frequency} or {-2, error} */
        if (c->fresh[i]) c->bio_flicker = 0;
        float level = (float)c->bio_ch[0], second = c->bio_flicker;
        switch (c->bio_ch[1]) {
        case -5: /* I2C */
        case -4: /* power */
            level = -2.0f;
            second = (float)c->bio_ch[1];
            break;
        case -2: /* flicker window full */
            level = -1.0f;
            second = c->bio_flicker = bio_detect_flicker(c);
            break;
        }
        e = emit(c, o, i, forward(c, s, i, ts));
        e->data[0] = level;
        e->data[1] = second;
    } else if (mode == BIO_MODE_PROX && c->active[i = BIO_INDEX(H_BIO_PROX)]) {
        float v = c->bio_ch[0] >= c->bio_threshold ? -1.0f : -3.0f;
        if (c->fresh[i]) c->bio_prox_last = 0;
        if (v == c->bio_prox_last) return;
        c->bio_prox_last = v;
        emit(c, o, i, forward(c, s, i, ts))->data[0] = v;
    } else if (mode == BIO_MODE_LEDS || mode == BIO_MODE_RAW) {
        ts = ts <= s->last_ts ? s->last_ts + 1 : ts;
        s->last_ts = ts; /* all channels of one sample carry the same time */
        for (int h = H_BIO_IR; h <= H_BIO_BLUE; h++)
            if (mode == BIO_MODE_LEDS && c->active[i = BIO_INDEX(h)])
                emit(c, o, i, ts)->data[0] = (float)c->bio_ch[h - H_BIO_IR];
        if (c->active[i = BIO_INDEX(H_BIO_RAW)]) {
            e = emit(c, o, i, ts);
            /* the heart-rate mode measures the first two only */
            for (int k = 0; k < (mode == BIO_MODE_LEDS ? 4 : 2); k++) e->data[k] = (float)c->bio_ch[k];
        }
    }
}

/* Returns true when the device has nothing more to read. */
static bool service_input(struct ctx *c, unsigned src, struct out *o) {
    struct source *s = &c->src[src];
    /* At most 16 events hold 8 reports of up to 5 sensor events: fits the spill. */
    if (s->fd < 0) return true;
    if (o->n >= o->cap || c->spill_n) return false;
    unsigned n = fill(c, src, 16);
    for (unsigned r = 0; r < n; r++) {
        struct input_event in;
        memcpy(&in, s->buf + r * sizeof in, sizeof in);
        int64_t ts = in.input_event_sec * 1000000000ll + in.input_event_usec * 1000ll;
        bool *got = src == SRC_GRIP ? &c->grip_got : &c->bio_got;
        bool *dropped = src == SRC_GRIP ? &c->grip_dropped : &c->bio_dropped;
        if (in.type == EV_SYN && in.code == SYN_DROPPED) {
            *dropped = true; /* what follows up to the next report is incomplete */
        } else if (in.type == EV_REL && src == SRC_GRIP) {
            if (in.code == REL_MISC && in.value >= 1) {
                c->grip_value = (float)(in.value - 1) * 5.0f; /* 1 = touched, 2 = released */
                *got = true;
            }
        } else if (in.type == EV_REL && in.code <= REL_RX) {
            c->bio_ch[in.code] = in.value - 1; /* the driver adds 1: input drops zeros */
            *got = true;
        } else if (in.type == EV_SYN && in.code == SYN_REPORT) {
            bool whole = *got && !*dropped;
            *got = *dropped = false;
            if (!whole) continue;
            if (src == SRC_BIO) {
                if (ts >= c->bio_since) bio_sample(c, o, ts);
            } else if (c->active[GRIP_INDEX]) {
                emit(c, o, GRIP_INDEX, forward(c, s, GRIP_INDEX, ts))->data[0] = c->grip_value;
            }
        }
    }
    keep_rest(s, n);
    return n < 16;
}

/* Flush-complete for the sensors that have no hub behind them: after all that is
 * queued has been passed on. Returns false if the caller's array filled up. */
static bool answer_flushes(struct ctx *c, struct out *o, unsigned src) {
    for (int h = src == SRC_GRIP ? GRIP_HANDLE : BIO(H_BIO_RAW), last = src == SRC_GRIP ? h : BIO(H_BIO_BLUE); h <= last; h++) {
        unsigned i = (unsigned)handle_index[h];
        while (c->flushes[i] > 0) {
            if (o->n >= o->cap) return false;
            emit_flushed(c, o, i);
        }
    }
    return true;
}
static bool flush_waits(struct ctx *c, unsigned src) {
    if (src == SRC_GRIP) return c->flushes[GRIP_INDEX] > 0;
    for (int h = H_BIO_RAW; h <= H_BIO_BLUE; h++)
        if (c->flushes[BIO_INDEX(h)] > 0) return true;
    return false;
}

/* The caller's thread carries every sample. Give it real-time priority if the
 * service is allowed to (init sets RLIMIT_RTPRIO). */
static void go_realtime(void) {
    struct rlimit r;
    if (getrlimit(RLIMIT_RTPRIO, &r) || r.rlim_cur == 0) return;
    struct sched_param p = {.sched_priority = r.rlim_cur < 10 ? (int)r.rlim_cur : 10};
    if (sched_setscheduler(0, SCHED_FIFO | SCHED_RESET_ON_FORK, &p)) ALOGW("SCHED_FIFO: %s", strerror(errno));
}

static int hal_poll(struct sensors_poll_device_1 *dev, sensors_event_t *ev, int count) {
    struct ctx *c = (struct ctx *)dev;
    struct epoll_event got[N_SRC + 1];
    struct out o = {ev, count, 0};
    if (!ev || count < 1) return -EINVAL;
    if (!c->rt_done) {
        c->rt_done = true;
        go_realtime();
    }
    for (;;) {
        while (c->spill_pos < c->spill_n && o.n < o.cap) o.ev[o.n++] = c->spill[c->spill_pos++];
        if (c->spill_pos == c->spill_n) c->spill_pos = c->spill_n = 0;
        if (o.n == o.cap) return o.n;

        bool more = o.n > 0 || flush_waits(c, SRC_BIO) || flush_waits(c, SRC_GRIP);
        int n = epoll_wait(c->ep, got, N_SRC + 1, more ? 0 : -1);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -errno;
        }
        uint64_t ready = 0;
        for (int k = 0; k < n; k++) {
            uint64_t ignored;
            if (got[k].data.u32 == SRC_WAKE) (void)!read(c->wake, &ignored, sizeof ignored);
            else ready |= 1ull << got[k].data.u32;
        }
        if (atomic_exchange(&c->bio_als_ended, false)) {
            unsigned i = BIO_INDEX(H_BIO_ALS);
            sensors_event_t *e = emit(c, &o, i, forward(c, &c->src[SRC_BIO], i, now_ns()));
            e->data[0] = -2.0f;
            e->data[1] = -3.0f; /* stopped */
        }
        /* Start one further each time, so that a busy sensor cannot starve the rest. */
        for (unsigned k = 0; k < N_SRC; k++) {
            unsigned src = (c->next_src + k) % N_SRC;
            bool input = src == SRC_BIO || src == SRC_GRIP;
            if (input && flush_waits(c, src)) {
                bool dry = service_input(c, src, &o);
                if (dry && !c->spill_n) answer_flushes(c, &o, src);
            } else if (ready >> src & 1) {
                if (input) service_input(c, src, &o);
                else service_iio(c, src, &o);
            }
        }
        c->next_src = (c->next_src + 1) % N_SRC;
        if (o.n) return o.n;
    }
}

static int hal_inject(struct sensors_poll_device_1 *dev, const sensors_event_t *e) {
    (void)dev, (void)e;
    return -EINVAL;
}
static int hal_direct_register(struct sensors_poll_device_1 *dev, const void *mem, int ch) {
    (void)dev, (void)mem, (void)ch;
    return -EINVAL;
}
static int hal_direct_config(struct sensors_poll_device_1 *dev, int h, int ch, const void *cfg) {
    (void)dev, (void)h, (void)ch, (void)cfg;
    return -EINVAL;
}

/* ---- module ---------------------------------------------------------- */

static int hal_close(struct hw_device_t *dev) {
    struct ctx *c = (struct ctx *)dev;
    if (!c) return 0;
    for (unsigned i = 0; i < N_SENSORS; i++)
        if (c->active[i]) hal_activate(&c->dev, all_sensors[i].handle, 0);
    for (int k = 0; k < N_SRC; k++)
        if (c->src[k].fd >= 0) close(c->src[k].fd);
    if (c->bio_dev >= 0) close(c->bio_dev);
    if (c->wake >= 0) close(c->wake);
    if (c->ep >= 0) close(c->ep);
    pthread_mutex_destroy(&c->ctl);
    free(c);
    return 0;
}

static int hal_open(const struct hw_module_t *m, const char *id, struct hw_device_t **out) {
    char p[PATH_LEN], t[32];
    (void)id;
    if (!out) return -EINVAL;
    struct ctx *c = calloc(1, sizeof *c);
    if (!c) return -ENOMEM;
    for (int k = 0; k < N_SRC; k++) c->src[k].fd = -1;
    c->bio_dev = -1;
    c->bio_period = 10000000;
    c->ep = epoll_create1(EPOLL_CLOEXEC);
    c->wake = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    pthread_mutex_init(&c->ctl, NULL);
    if (c->ep < 0 || c->wake < 0) {
        int e = -errno;
        hal_close(&c->dev.common);
        return e;
    }
    watch(c, SRC_WAKE, c->wake);
    find_iio(c);
    find_input(c, SRC_GRIP, "grip_sensor");
    find_input(c, SRC_BIO, "hrm_sensor");
    /* A HAL that died may have left these on. (The framework itself switches off
     * all hub sensors when it starts.) */
    if (c->src[SRC_BIO].fd >= 0) bio_put(c, "enable", "0");
    if (c->src[SRC_GRIP].fd >= 0) put(path(p, "%s/enable", c->src[SRC_GRIP].dir), "0");
    if (c->src[SRC_META].fd >= 0) iio_buffer(c, SRC_META, true); /* flush answers */
    /* AKM magnetometer: 0.06 uT per step; the kernel supports others at 0.1. */
    c->mag_uncal_lsb = MAG_LSB;
    if (!get(path(p, "/sys/class/sensors/magnetic_sensor/vendor"), t, sizeof t) && strncmp(t, "AKM", 3)) c->mag_uncal_lsb = 0.1f;
    /* Any write makes the driver load the light sensor's calibration for this
     * phone's glass colour from EFS, which is not mounted yet when it probes. */
    put(path(p, "/sys/class/sensors/hidden_hole/hh_check_coef"), "1");

    c->dev.common.tag = HARDWARE_DEVICE_TAG;
    c->dev.common.version = SENSORS_DEVICE_VERSION;
    c->dev.common.module = (struct hw_module_t *)(uintptr_t)m;
    c->dev.common.close = hal_close;
    c->dev.activate = hal_activate;
    c->dev.setDelay = hal_set_delay;
    c->dev.poll = hal_poll;
    c->dev.batch = hal_batch;
    c->dev.flush = hal_flush;
    c->dev.inject_sensor_data = hal_inject;
    c->dev.register_direct_channel = hal_direct_register;
    c->dev.config_direct_report = hal_direct_config;
    *out = &c->dev.common;
    return 0;
}

static bool chip_is(const char *dir, const char *prefix) {
    char p[PATH_LEN], t[32];
    int e = get(path(p, "/sys/class/sensors/%s/name", dir), t, sizeof t);
    if (e) ALOGE("%s: %s", p, strerror(-e));
    return !e && !strncmp(t, prefix, strlen(prefix));
}

static int hal_list(struct sensors_module_t *m, struct sensor_t const **out) {
    int n = 0;
    (void)m;
    bool bio = chip_is("hrm_sensor", "MAX8691"), grip = chip_is("grip_sensor", "SX9320");
    for (unsigned i = 0; i < N_SENSORS; i++) {
        int h = all_sensors[i].handle;
        if (h == GRIP_HANDLE ? grip : h >= 64 ? bio : true) memcpy(&list[n++], &all_sensors[i], sizeof list[0]);
    }
    *out = list;
    return n;
}
static int hal_mode(unsigned mode) { return mode == 0 ? 0 : -EINVAL; }

static struct hw_module_methods_t methods = {.open = hal_open};

__attribute__((visibility("default"))) struct sensors_module_t HMI = {
    .common = {
        .tag = HARDWARE_MODULE_TAG,
        .module_api_version = SENSORS_MODULE_VERSION,
        .hal_api_version = HARDWARE_HAL_VERSION,
        .id = "sensors",
        .name = "Galaxy S9 sensors",
        .author = "jflte-floss",
        .methods = &methods,
    },
    .get_sensors_list = hal_list,
    .set_operation_mode = hal_mode,
};
