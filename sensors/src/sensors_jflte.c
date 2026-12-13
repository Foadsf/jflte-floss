#include "bionic_min.h"
#include "hardware_sensors.h"
#include "floss_comp.h"

/*
 * sensors_jflte.c - Clean-room FLOSS replacement for
 * sensors.vendor.msm8960.so (GT-I9505 / jflte, APQ8064AB).
 *
 * Implements the legacy Android 1.0 sensors HAL ABI described in
 * a written interface spec (no blob code), using only libc.so, libm.so and liblog.so.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/* Forward declaration: HMI is defined at the bottom of this file. */
extern const struct sensors_module_t HMI;

/* ---- spec constants (sensors-hal-spec-v2.md) ---- */
#define HAL_MODULE_TAG          0x48574D54u  /* HARDWARE_MODULE_TAG TMWH */
#define HAL_DEVICE_VERSION      0x01030001u   /* SENSORS_DEVICE_API_VERSION_1_3 */

#define SYSFS_ENABLE            "/sys/class/sensors/ssp_sensor/enable"
#define SYSFS_FLUSH             "/sys/class/sensors/ssp_sensor/ssp_flush"
#define SYSFS_INPUT_DIR         "/sys/class/input"
#define DEV_INPUT_DIR           "/dev/input"

#define NS_PER_SEC              1000000000LL
#define NS_PER_US               1000LL

#define META_DATA_FLUSH_COMPLETE 0

/* SSP enable bits (§7.2). One shared enable file; one bit per physical sensor. */
#define SSP_BIT_ACCEL        0x0001u
#define SSP_BIT_GYRO         0x0002u
#define SSP_BIT_MAG          0x0004u
#define SSP_BIT_PRESSURE     0x0008u
#define SSP_BIT_PROX         0x0020u
#define SSP_BIT_TEMPHUM      0x0040u
#define SSP_BIT_LIGHT        0x0080u
#define SSP_BIT_SIGMOTION    0x0800u
#define SSP_BIT_STEP_DETECT  0x1000u
#define SSP_BIT_STEP_COUNTER 0x2000u

/* Accelerometer scale (§7.4). */
#define ACCEL_SCALE 0.0005985504f
/* K330 (ST) gyro at the hub's 500 dps range (sysfs selftest_dps = 500):
 * 17.5 mdps/LSB per ST LSM330 datasheet -> rad/s. Unverified by motion test. */
#define GYRO_SCALE  (0.0175f * 3.14159265f / 180.0f)

/* ---- sensor object indices (11 objects, sensors[11] in §3.1) ---- */
enum {
    OBJ_ACCEL = 0,
    OBJ_MAG,
    OBJ_GYRO,
    OBJ_PRESSURE,
    OBJ_PROX,
    OBJ_LIGHT,
    OBJ_TEMPHUM,
    OBJ_SIGMOTION,
    OBJ_STEP_DETECT,
    OBJ_STEP_COUNTER,
    OBJ_META,
    OBJ_COUNT = 11
};

/* Active handles: 1..13 (contiguous, oracle handle order). */
#define HANDLE_COUNT 13
static const int32_t g_handles[HANDLE_COUNT] = {
    1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13
};

/* handle -> object index (-1 = no object). Indexed by handle value (0..15). */
static const int8_t g_handle2obj[16] = {
   -1,  /* 0  unused */
    0,  /* 1  accel */
    1,  /* 2  mag */
    2,  /* 3  gyro */
    3,  /* 4  pressure */
    4,  /* 5  prox */
    5,  /* 6  light */
    6,  /* 7  temphum (humidity) */
    6,  /* 8  temphum (temperature) */
    1,  /* 9  mag (uncalibrated) */
    7,  /* 10 significant motion */
    8,  /* 11 step detector */
    9,  /* 12 step counter */
    2,  /* 13 gyro (uncalibrated) */
   -1,  /* 14 unused */
   -1,  /* 15 unused */
};

/* ---- per-object configuration ---- */
typedef struct {
    int32_t handle;
    int32_t type;
    const char *name;          /* sensor_t name */
    const char *vendor;
    const char *input_name;    /* /sys/class/input/eventN/device/name match (NULL = virtual) */
    uint32_t ssp_bit;          /* enable bitmask bit (0 = virtual) */
    float maxRange;
    float resolution;
    float power;
    int32_t minDelay;
    float acc_scale;           /* only ACCEL */
} obj_config_t;

static const obj_config_t g_obj_cfg[OBJ_COUNT] = {
    /* 0 accel */ {1, SENSOR_TYPE_ACCELEROMETER, "K330 3-axis Accelerometer",
                   "STMicroelectronics", "accelerometer_sensor", SSP_BIT_ACCEL,
                   20.0f, 0.01f, 0.30f, 5000, ACCEL_SCALE},
    /* 1 mag   */ {2, SENSOR_TYPE_MAGNETIC_FIELD, "YAS532 Magnetic Sensor",
                   "Yamaha Corporation", "geomagnetic_sensor", SSP_BIT_MAG,
                   100.0f, 0.10f, 0.60f, 5000, 0.0f},
    /* 2 gyro  */ {3, SENSOR_TYPE_GYROSCOPE, "K330 Gyroscope sensor",
                   "STMicroelectronics", "gyro_sensor", SSP_BIT_GYRO,
                   34.9f, 0.01f, 0.60f, 5000, 0.0f},
    /* 3 pressure */{4, SENSOR_TYPE_PRESSURE, "Barometer Sensor",
                   "BOSCH", "pressure_sensor", SSP_BIT_PRESSURE,
                   1100.0f, 0.01f, 0.50f, 0, 0.0f},
    /* 4 prox  */ {5, SENSOR_TYPE_PROXIMITY, "MAX88920 Proximity Sensor",
                   "MAXIM, Inc.", "proximity_sensor", SSP_BIT_PROX,
                   5.0f, 5.0f, 0.20f, 0, 0.0f},
    /* 5 light */ {6, SENSOR_TYPE_LIGHT, "CM3323 RGB Sensor",
                   "Capella Microsystems, Inc.", "light_sensor", SSP_BIT_LIGHT,
                   50000.0f, 1.0f, 0.20f, 0, 0.0f},
    /* 6 temphum*/{7, SENSOR_TYPE_RELATIVE_HUMIDITY, "SHTC1 relative humidity sensor",
                   "Sensirion", "temp_humidity_sensor", SSP_BIT_TEMPHUM,
                   100.0f, 0.10f, 0.50f, 0, 0.0f},
    /* 7 sigmotion */{10, SENSOR_TYPE_SIGNIFICANT_MOTION, "SAMSUNG Significant Motion Sensor",
                   "Samsung Inc.", "significant_motion_sensor", SSP_BIT_SIGMOTION,
                   1.0f, 1.0f, 0.20f, 0, 0.0f},
    /* 8 step detect */{11, SENSOR_TYPE_STEP_DETECTOR, "SAMSUNG Step Detector Sensor",
                   "Samsung Inc.", "step_detector_sensor", SSP_BIT_STEP_DETECT,
                   1.0f, 1.0f, 0.20f, 0, 0.0f},
    /* 9 step counter */{12, SENSOR_TYPE_STEP_COUNTER, "SAMSUNG Step Counter Sensor",
                   "Samsung Inc.", "step_counter_sensor", SSP_BIT_STEP_COUNTER,
                   1.0f, 1.0f, 0.20f, 0, 0.0f},
    /* 10 meta   */ {-1, SENSOR_TYPE_META_DATA, "MetaEvent",
                   "jflte FLOSS", NULL, 0u,
                   0.0f, 0.0f, 0.0f, 0, 0.0f},
};

/* ---- runtime sensor object ---- */
typedef struct {
    const obj_config_t *cfg;
    int fd;                         /* input device fd (-1 if none/virtual) */
    int enabled;
    int64_t delay_ns;
    char poll_delay_path[256];      /* real poll_delay node: /sys/class/input/eventN/device/poll_delay */
    uint8_t accuracy;               /* compensation accuracy 0..3 */
    /* accumulated input sample */
    int have_event;
    struct sensors_event_t ev;
    /* compensation state */
    magcal_t magcal;
    shtc1_t shtc1;
} sensor_obj_t;

/* ---- HAL context (module_open returns its .dev) ---- */
typedef struct {
    struct sensors_poll_device_1 dev;
    int enable_fd;                  /* ssp_sensor/enable (O_RDWR) */
    int flush_fd;                   /* ssp_flush (O_WRONLY) */
    int wake_pipe[2];               /* self-pipe for thread-safe wakeup */
    pthread_mutex_t lock;           /* protects sysfs RMW + flush_state */
    uint32_t enable_state;          /* last written enable bitmask */
    uint32_t flush_state;           /* bit per armed flush handle */
    sensor_obj_t objs[OBJ_COUNT];
} hal_context_t;

static hal_context_t g_ctx;

/* ---- forward declarations ---- */
static int context_activate(struct sensors_poll_device_1 *dev,
                            int handle, int enabled);
static int context_setDelay(struct sensors_poll_device_1 *dev,
                            int handle, int64_t ns);
static int context_poll(struct sensors_poll_device_1 *dev,
                        struct sensors_event_t *events, int num);
static int context_batch(struct sensors_poll_device_1 *dev, int handle,
                         int flags, int64_t period_ns, int64_t timeout);
static int context_flush(struct sensors_poll_device_1 *dev, int handle);
static int context_close(struct hw_device_t *dev);

/* ---- get_sensors_list ---- */
static int get_sensors_list(struct sensors_module_t *module,
                            struct sensor_t const **list)
{
    (void)module;
    /* 13 sensors, handles 0x01..0x0d in oracle handle order
     * (as the stock sensor service reported them). */
    static struct sensor_t const g_sensor_list[HANDLE_COUNT] = {
        /* handle 1  accel  (oracle: ver 1, type 1, flags 0x0, continuous,
         *             minRate=5.00Hz -> minDelay 5000us = 200 Hz, maxDelay 200000us) */
        {"K330 3-axis Accelerometer", "STMicroelectronics", 1, 1,
         SENSOR_TYPE_ACCELEROMETER,
         20.0f, 0.01f, 0.30f, 5000, 0u, 0u, NULL, NULL, 200000,
         SENSOR_FLAG_CONTINUOUS_MODE, {NULL, NULL}},
        /* handle 2  mag    (oracle: ver 1, type 2, flags 0x0, continuous,
         *             minRate=5.00Hz -> minDelay 5000us = 200 Hz, maxDelay 200000us) */
        {"YAS532 Magnetic Sensor", "Yamaha Corporation", 1, 2,
         SENSOR_TYPE_MAGNETIC_FIELD,
         100.0f, 0.10f, 0.60f, 5000, 0u, 0u, NULL, NULL, 200000,
         SENSOR_FLAG_CONTINUOUS_MODE, {NULL, NULL}},
        /* handle 3  gyro   (oracle: ver 1, type 4, flags 0x0, continuous,
         *             minRate=5.00Hz -> minDelay 5000us = 200 Hz, maxDelay 200000us) */
        {"K330 Gyroscope sensor", "STMicroelectronics", 1, 3,
         SENSOR_TYPE_GYROSCOPE,
         34.9f, 0.01f, 0.60f, 5000, 0u, 0u, NULL, NULL, 200000,
         SENSOR_FLAG_CONTINUOUS_MODE, {NULL, NULL}},
        /* handle 4  pressure (oracle: ver 1, type 6, flags 0x0, continuous,
         *             minRate=5.56Hz -> maxDelay 180000us) */
        {"Barometer Sensor", "BOSCH", 1, 4,
         SENSOR_TYPE_PRESSURE,
         1100.0f, 0.01f, 0.50f, 0, 0u, 0u, NULL, NULL, 180000,
         SENSOR_FLAG_CONTINUOUS_MODE, {NULL, NULL}},
        /* handle 5  prox   (oracle: ver 1, type 8, flags 0x3 wake+on-change,
         *             maxDelay=0us) */
        {"MAX88920 Proximity Sensor", "MAXIM, Inc.", 1, 5,
         SENSOR_TYPE_PROXIMITY,
         5.0f, 5.0f, 0.20f, 0, 0u, 0u, NULL, NULL, 0,
         SENSOR_FLAG_WAKE_UP | SENSOR_FLAG_ON_CHANGE_MODE, {NULL, NULL}},
        /* handle 6  light  (oracle: ver 1, type 5, flags 0x2 on-change,
         *             minRate=5.00Hz -> maxDelay 200000us) */
        {"CM3323 RGB Sensor", "Capella Microsystems, Inc.", 1, 6,
         SENSOR_TYPE_LIGHT,
         50000.0f, 1.0f, 0.20f, 0, 0u, 0u, NULL, NULL, 200000,
         SENSOR_FLAG_ON_CHANGE_MODE, {NULL, NULL}},
        /* handle 7  humidity (oracle: ver 1, type 12, flags 0x2 on-change,
         *             SHTC1: maxDelay 1000000us) */
        {"SHTC1 relative humidity sensor", "Sensirion", 1, 7,
         SENSOR_TYPE_RELATIVE_HUMIDITY,
         100.0f, 0.10f, 0.50f, 0, 0u, 0u, NULL, NULL, 1000000,
         SENSOR_FLAG_ON_CHANGE_MODE, {NULL, NULL}},
        /* handle 8  temperature (oracle: ver 1, type 13, flags 0x2 on-change,
         *             SHTC1: maxDelay 1000000us) */
        {"SHTC1 ambient temperature sensor", "Sensirion", 1, 8,
         SENSOR_TYPE_AMBIENT_TEMPERATURE,
         100.0f, 0.10f, 0.50f, 0, 0u, 0u, NULL, NULL, 1000000,
         SENSOR_FLAG_ON_CHANGE_MODE, {NULL, NULL}},
        /* handle 9  mag uncalibrated (oracle: ver 1, type 14, flags 0x0,
         *             minRate=5.00Hz -> minDelay 5000us = 200 Hz, maxDelay 200000us) */
        {"YAS532 Magnetic Sensor UnCalibrated", "Yamaha Corporation", 1, 9,
         SENSOR_TYPE_MAGNETIC_FIELD_UNCALIBRATED,
         100.0f, 0.10f, 0.60f, 5000, 0u, 0u, NULL, NULL, 200000,
         SENSOR_FLAG_CONTINUOUS_MODE, {NULL, NULL}},
        /* handle 10  significant motion (oracle: ver 1, type 17, flags 0x5
         *             wake+one-shot, maxDelay -1) */
        {"SAMSUNG Significant Motion Sensor", "Samsung Inc.", 1, 10,
         SENSOR_TYPE_SIGNIFICANT_MOTION,
         1.0f, 1.0f, 0.20f, 0, 0u, 0u, NULL, NULL, -1,
         SENSOR_FLAG_WAKE_UP | SENSOR_FLAG_ONE_SHOT_MODE, {NULL, NULL}},
        /* handle 11  step detector (oracle: ver 1, type 18, flags 0x6 special,
         *             perm android.permission.ACTIVITY_RECOGNITION) */
        {"SAMSUNG Step Detector Sensor", "Samsung Inc.", 1, 11,
         SENSOR_TYPE_STEP_DETECTOR,
         1.0f, 1.0f, 0.20f, 0, 0u, 0u, NULL,
         "android.permission.ACTIVITY_RECOGNITION", 0,
         SENSOR_FLAG_SPECIAL, {NULL, NULL}},
        /* handle 12  step counter (oracle: ver 1, type 19, flags 0x2 on-change,
         *             perm android.permission.ACTIVITY_RECOGNITION) */
        {"SAMSUNG Step Counter Sensor", "Samsung Inc.", 1, 12,
         SENSOR_TYPE_STEP_COUNTER,
         1.0f, 1.0f, 0.20f, 0, 0u, 0u, NULL,
         "android.permission.ACTIVITY_RECOGNITION", 0,
         SENSOR_FLAG_ON_CHANGE_MODE, {NULL, NULL}},
        /* handle 13  gyro uncalibrated (oracle: ver 1, type 16, flags 0x0,
         *             minRate=5.00Hz -> minDelay 5000us = 200 Hz, maxDelay 200000us) */
        {"UnCalibrated Gyroscope sensor", "Samsung Inc", 1, 13,
         SENSOR_TYPE_GYROSCOPE_UNCALIBRATED,
         34.9f, 0.01f, 0.60f, 5000, 0u, 0u, NULL, NULL, 200000,
         SENSOR_FLAG_CONTINUOUS_MODE, {NULL, NULL}},
    };
    *list = g_sensor_list;
    return HANDLE_COUNT;
}

/* ---- tiny helpers ---- */

static int obj_index_for_handle(int32_t handle)
{
    int i;
    for (i = 0; i < HANDLE_COUNT; i++) {
        if (g_handles[i] == handle) {
            int8_t oi = g_handle2obj[handle];
            if (oi < 0) return -1;
            return (int)oi;
        }
    }
    return -1;
}

/* Discover /dev/input/eventN by reading /sys/class/input/eventN/device/name.
 * Never hard-codes an event number (probe order can shift). */
static int open_input_by_name(const char *name)
{
    DIR *d;
    struct dirent *de;
    int found = -1;

    if (name == NULL) return -1;
    d = opendir(SYSFS_INPUT_DIR);
    if (d == NULL) return -1;

    while ((de = readdir(d)) != NULL) {
        if (strncmp(de->d_name, "event", 5) != 0) continue;
        char syspath[260];
        int len = snprintf(syspath, sizeof(syspath),
                           "%s/%s/device/name", SYSFS_INPUT_DIR, de->d_name);
        if (len < 0 || (size_t)len >= sizeof(syspath)) continue;
        int fd = open(syspath, O_RDONLY);
        if (fd < 0) continue;
        char buf[64];
        ssize_t n = read(fd, buf, sizeof(buf) - 1);
        close(fd);
        if (n > 0) {
            buf[n] = '\0';
            while (n > 0 && (buf[n-1] == '\n' || buf[n-1] == '\r' ||
                             buf[n-1] == ' ' || buf[n-1] == '\t'))
                buf[--n] = '\0';
            if (strcmp(buf, name) == 0) {
                char devpath[128];
                int dl = snprintf(devpath, sizeof(devpath), "%s/%s",
                                  DEV_INPUT_DIR, de->d_name);
                if (dl > 0 && (size_t)dl < sizeof(devpath))
                    found = open(devpath, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
                break;
            }
        }
    }
    closedir(d);
    return found;
}

/* Resolve /sys/class/input/eventN/device/poll_delay for the input device
 * named `name` (found on the device: the REAL poll_delay nodes live
 * under /sys/class/input/eventN/device/, NOT /sys/class/sensors/<name>/). */
static int poll_delay_path_for(const char *name, char *out, size_t outsz)
{
    DIR *d;
    struct dirent *de;
    int rc = -1;

    if (name == NULL || out == NULL || outsz == 0) return -1;
    d = opendir(SYSFS_INPUT_DIR);
    if (d == NULL) return -1;

    while ((de = readdir(d)) != NULL) {
        if (strncmp(de->d_name, "event", 5) != 0) continue;
        char syspath[260];
        int len = snprintf(syspath, sizeof(syspath),
                           "%s/%s/device/name", SYSFS_INPUT_DIR, de->d_name);
        if (len < 0 || (size_t)len >= sizeof(syspath)) continue;
        int fd = open(syspath, O_RDONLY);
        if (fd < 0) continue;
        char buf[64];
        ssize_t n = read(fd, buf, sizeof(buf) - 1);
        close(fd);
        if (n > 0) {
            buf[n] = '\0';
            while (n > 0 && (buf[n-1] == '\n' || buf[n-1] == '\r' ||
                             buf[n-1] == ' ' || buf[n-1] == '\t'))
                buf[--n] = '\0';
            if (strcmp(buf, name) == 0) {
                int pl = snprintf(out, outsz, "%s/%s/device/poll_delay",
                                  SYSFS_INPUT_DIR, de->d_name);
                if (pl > 0 && (size_t)pl < outsz) { rc = 0; break; }
            }
        }
    }
    closedir(d);
    return rc;
}

/* ---- sysfs enable bitmask (shared file, mutex-protected RMW) ---- */

static int enable_fd_get(void)
{
    if (g_ctx.enable_fd < 0) {
        g_ctx.enable_fd = open(SYSFS_ENABLE, O_RDWR);
        if (g_ctx.enable_fd >= 0) {
            char buf[16];
            lseek(g_ctx.enable_fd, 0, SEEK_SET);
            ssize_t n = read(g_ctx.enable_fd, buf, sizeof(buf) - 1);
            if (n > 0) {
                buf[n] = '\0';
                g_ctx.enable_state = (uint32_t)atoi(buf);
            } else {
                g_ctx.enable_state = 0u;
            }
        }
    }
    return g_ctx.enable_fd;
}

static int enable_write_locked(uint32_t new_state)
{
    char buf[16];
    int fd;
    int len;

    if (new_state == g_ctx.enable_state) return 0;
    fd = enable_fd_get();
    if (fd < 0) return -1;
    len = snprintf(buf, sizeof(buf), "%u", new_state);
    if (len < 0) return -1;
    lseek(fd, 0, SEEK_SET);
    if (write(fd, buf, (size_t)(len + 1)) < 0) return -1; /* stock writes NUL too */
    g_ctx.enable_state = new_state;
    return 0;
}

/* ---- flush trigger (ssp_flush) ---- */

static int flush_fd_get(void)
{
    if (g_ctx.flush_fd < 0) {
        g_ctx.flush_fd = open(SYSFS_FLUSH, O_WRONLY);
    }
    return g_ctx.flush_fd;
}

static int flush_trigger(int32_t sensor_type)
{
    char buf[16];
    int fd, len;
    fd = flush_fd_get();
    if (fd < 0) return -1;
    len = snprintf(buf, sizeof(buf), "%d", (int)sensor_type);
    if (len < 0) return -1;
    lseek(fd, 0, SEEK_SET);
    if (write(fd, buf, (size_t)len) < 0) return -1;
    return 0;
}

/* ---- per-object input event accumulation -> sensors_event_t ---- */

static void obj_init_event(sensor_obj_t *o, struct sensors_event_t *ev)
{
    memset(ev, 0, sizeof(*ev));
    ev->version = (int32_t)sizeof(struct sensors_event_t);
    ev->sensor = o->cfg->handle;
    ev->type = o->cfg->type;
}

/* Returns 1 when a complete event is ready (on EV_SYN), 0 otherwise. */
static int obj_feed(sensor_obj_t *o, const struct input_event *iev,
                    struct sensors_event_t *out)
{
    if (iev->type == EV_SYN) {
        if (!o->have_event) return 0;
        *out = o->ev;
        o->have_event = 0;
        return 1;
    }
    if (iev->type != EV_ABS && iev->type != EV_REL) return 0;

    if (!o->have_event) {
        o->have_event = 1;
        obj_init_event(o, &o->ev);
        o->ev.timestamp = ((int64_t)iev->tv_sec * NS_PER_SEC) +
                          ((int64_t)iev->tv_usec * NS_PER_US);
    }

    switch (o->cfg->type) {
    case SENSOR_TYPE_ACCELEROMETER:
    case SENSOR_TYPE_GYROSCOPE:
    case SENSOR_TYPE_MAGNETIC_FIELD:
    case SENSOR_TYPE_GYROSCOPE_UNCALIBRATED:
    case SENSOR_TYPE_MAGNETIC_FIELD_UNCALIBRATED: {
        /* Input encoding per GPL drivers/sensorhub/ssp_input.c:
         *  accel: REL_X/Y/Z (0..2) = calibrated counts (1 g = 16384);
         *         REL_DIAL/REL_MISC carry the timestamp.
         *  gyro:  REL_RX/RY/RZ (3..5) = raw+1, REL_HWHEEL/DIAL/WHEEL (6..8) =
         *         factory cal+1 (the +1 keeps zero REL values from being
         *         dropped); REL_X/REL_Y carry the timestamp.
         *  mag:   REL_RX/RY/RZ (3..5) = counts; REL_X/REL_Y = timestamp.
         * Encoded counts are stored here and scaled in obj_finalize(). */
        int code = (int)iev->code;
        if (o->cfg->type == SENSOR_TYPE_ACCELEROMETER) {
            if (code >= 0 && code <= 2) o->ev.data.data[code] = (float)iev->value * ACCEL_SCALE;
        } else if (code >= 3 && code <= 8) {
            o->ev.data.data[code - 3] = (float)iev->value;
        }
        break;
    }
    case SENSOR_TYPE_PRESSURE:
        if (iev->code == 6) o->ev.data.pressure = (float)iev->value / 100.0f;
        break;
    case SENSOR_TYPE_LIGHT:
        if (iev->code == 6) {
            float lux = (float)iev->value;
            if (lux > 50000.0f) lux = 50000.0f;
            o->ev.data.light = lux;
        }
        break;
    case SENSOR_TYPE_RELATIVE_HUMIDITY:
        if (iev->code == 7) o->ev.data.relative_humidity = (float)iev->value / 100.0f;
        break;
    case SENSOR_TYPE_AMBIENT_TEMPERATURE:
        if (iev->code == 6) o->ev.data.temperature = (float)iev->value / 100.0f;
        o->ev.sensor = 8; /* temperature is a distinct handle on this device */
        break;
    case SENSOR_TYPE_STEP_COUNTER:
        if (iev->code == 6) o->ev.data.step_counter = (uint32_t)iev->value;
        break;
    case SENSOR_TYPE_SIGNIFICANT_MOTION:
        if (iev->code == 6) o->ev.data.significant_event = (uint32_t)iev->value;
        break;
    default:
        break;
    }
    return 0;
}

/* Runtime gyro bias tracking (the hub's factory cal leaves a residual
 * zero-rate offset; observed ~4.6/3.3/0.8 dps at rest on 2026-12-11).
 * Over windows of GB_WIN samples, if every axis stayed within GB_SPAN counts
 * (device still), the window mean of (raw - cal) becomes the bias. */
#define GB_WIN  64
#define GB_SPAN 40.0f   /* counts, ~0.7 dps at 17.5 mdps/LSB */
static float g_gyro_bias[3];
static void gyro_bias_track(const float raw[3], const float cal[3])
{
    static float sum[3], mn[3], mx[3];
    static int n;
    for (int i = 0; i < 3; i++) {
        float v = raw[i] - cal[i];
        if (n == 0 || v < mn[i]) mn[i] = v;
        if (n == 0 || v > mx[i]) mx[i] = v;
        sum[i] = (n == 0 ? 0.0f : sum[i]) + v;
    }
    if (++n < GB_WIN) return;
    int still = 1;
    for (int i = 0; i < 3; i++) if (mx[i] - mn[i] > GB_SPAN) still = 0;
    if (still) for (int i = 0; i < 3; i++) g_gyro_bias[i] = sum[i] / (float)GB_WIN;
    n = 0;
}

/* Apply compensation + status to a completed event. */
static void obj_finalize(sensor_obj_t *o, struct sensors_event_t *ev)
{
    switch (ev->type) {
    case SENSOR_TYPE_MAGNETIC_FIELD:
    case SENSOR_TYPE_MAGNETIC_FIELD_UNCALIBRATED: {
        /* FLOSS hard-iron compensation replaces libsam sam_magcalib_update. */
        int32_t bias[3];
        magcal_update(&o->magcal,
                      (int32_t)ev->data.data[0], (int32_t)ev->data.data[1],
                      (int32_t)ev->data.data[2], bias, &o->accuracy);
        ev->data.data[0] = (float)((int32_t)ev->data.data[0] - bias[0]);
        ev->data.data[1] = (float)((int32_t)ev->data.data[1] - bias[1]);
        ev->data.data[2] = (float)((int32_t)ev->data.data[2] - bias[2]);
        break;
    }
    case SENSOR_TYPE_GYROSCOPE:
    case SENSOR_TYPE_GYROSCOPE_UNCALIBRATED: {
        /* Absent REL axes mean encoded value 0, i.e. raw -1 (see obj_feed). */
        float raw[3], cal[3];
        for (int i = 0; i < 3; i++) {
            raw[i] = ev->data.data[i] - 1.0f;
            cal[i] = ev->data.data[3 + i] - 1.0f;
        }
        if (ev->type == SENSOR_TYPE_GYROSCOPE) gyro_bias_track(raw, cal);
        for (int i = 0; i < 3; i++) {
            if (ev->type == SENSOR_TYPE_GYROSCOPE) {
                ev->data.data[i] = (raw[i] - cal[i] - g_gyro_bias[i]) * GYRO_SCALE;
                ev->data.data[3 + i] = 0.0f;
            } else {
                ev->data.data[i] = raw[i] * GYRO_SCALE;
                ev->data.data[3 + i] = cal[i] * GYRO_SCALE;
            }
        }
        break;
    }
    case SENSOR_TYPE_RELATIVE_HUMIDITY:
    case SENSOR_TYPE_AMBIENT_TEMPERATURE:
        /* The sensor-hub firmware already reports physical units in hundredths
         * (observed 2026-12-11: REL_HWHEEL 0x9fb = 25.55 degC, REL_DIAL 0x14ba =
         * 53.06 %RH; GPL ssp_input.c passes the s16 through unchanged), so
         * obj_feed()'s value/100 is final. No SHTC1 raw-ADC formula and no
         * self-heating model: values are uncompensated in-device readings. */
        break;
    default:
        break;
    }
}

/* ---- context methods ---- */

static int context_activate(struct sensors_poll_device_1 *dev,
                            int handle, int enabled)
{
    (void)dev;
    int oi = obj_index_for_handle(handle);
    if (oi < 0) return -1;
    sensor_obj_t *o = &g_ctx.objs[oi];
    if (o->cfg->ssp_bit == 0u) {   /* virtual / no sysfs enable */
        o->enabled = enabled ? 1 : 0;
        return 0;
    }
    pthread_mutex_lock(&g_ctx.lock);
    /* Compute the new mask without touching g_ctx.enable_state:
     * enable_write_locked() skips the write when new == current, and only
     * commits enable_state after the sysfs write succeeded. */
    uint32_t new_state = g_ctx.enable_state;
    if (enabled) {
        new_state |= o->cfg->ssp_bit;
    } else {
        new_state &= ~o->cfg->ssp_bit;
    }
    int rc = enable_write_locked(new_state);
    o->enabled = enabled ? 1 : 0;
    pthread_mutex_unlock(&g_ctx.lock);
    return rc;
}

static int context_setDelay(struct sensors_poll_device_1 *dev,
                            int handle, int64_t ns)
{
    (void)dev;
    int oi = obj_index_for_handle(handle);
    if (oi < 0) return -1;
    sensor_obj_t *o = &g_ctx.objs[oi];
    o->delay_ns = ns;
    /* Write the sampling period to the REAL poll_delay sysfs node
     * (/sys/class/input/eventN/device/poll_delay).
     * The previous code wrote /sys/class/sensors/<name>/poll_delay, which does
     * not exist on this device, so the SSP hub stayed at its 200 ms / 5 Hz
     * boot default. Ignore node failures: delay is tracked in RAM as fallback. */
    if (o->poll_delay_path[0] != '\0') {
        int fd = open(o->poll_delay_path, O_WRONLY);
        if (fd >= 0) {
            char buf[24];
            int bl = snprintf(buf, sizeof(buf), "%lld", (long long)ns);
            if (bl > 0) {
                lseek(fd, 0, SEEK_SET);
                (void)write(fd, buf, (size_t)bl);
            }
            close(fd);
        }
    }
    return 0;
}

static int context_batch(struct sensors_poll_device_1 *dev, int handle,
                         int flags, int64_t period_ns, int64_t timeout)
{
    (void)dev; (void)flags; (void)timeout;
    return context_setDelay(dev, handle, period_ns);
}

static int context_flush(struct sensors_poll_device_1 *dev, int handle)
{
    (void)dev;
    int oi = obj_index_for_handle(handle);
    if (oi < 0) return -1;
    sensor_obj_t *o = &g_ctx.objs[oi];

    /* Arm the flush bit and trigger the hub via ssp_flush (§6). */
    pthread_mutex_lock(&g_ctx.lock);
    g_ctx.flush_state |= (1u << (handle & 0xffu));
    int rc = flush_trigger(o->cfg->type);
    pthread_mutex_unlock(&g_ctx.lock);
    return rc;
}

static int context_close(struct hw_device_t *dev)
{
    (void)dev;
    int i;
    for (i = 0; i < OBJ_COUNT; i++) {
        if (g_ctx.objs[i].fd >= 0) { close(g_ctx.objs[i].fd); g_ctx.objs[i].fd = -1; }
    }
    if (g_ctx.enable_fd >= 0) { close(g_ctx.enable_fd); g_ctx.enable_fd = -1; }
    if (g_ctx.flush_fd >= 0) { close(g_ctx.flush_fd); g_ctx.flush_fd = -1; }
    if (g_ctx.wake_pipe[0] >= 0) { close(g_ctx.wake_pipe[0]); g_ctx.wake_pipe[0] = -1; }
    if (g_ctx.wake_pipe[1] >= 0) { close(g_ctx.wake_pipe[1]); g_ctx.wake_pipe[1] = -1; }
    pthread_mutex_destroy(&g_ctx.lock);
    return 0;
}

/* Deliver pending flush-complete META_DATA events into the output buffer.
 * Returns number of events written. */
static int flush_deliver_pending(struct sensors_event_t *events, int num)
{
    int written = 0;
    int h;
    pthread_mutex_lock(&g_ctx.lock);
    uint32_t state = g_ctx.flush_state;
    g_ctx.flush_state = 0u;
    pthread_mutex_unlock(&g_ctx.lock);

    for (h = 0; h < 16 && written < num; h++) {
        if ((state & (1u << h)) == 0) continue;
        int oi = obj_index_for_handle(h);
        if (oi < 0) continue;
        struct sensors_event_t ev;
        memset(&ev, 0, sizeof(ev));
        ev.version = (int32_t)sizeof(struct sensors_event_t);
        ev.sensor = h;
        ev.type = SENSOR_TYPE_META_DATA;
        ev.data.meta_data.sensor = h;
        ev.data.meta_data.what = META_DATA_FLUSH_COMPLETE;
        events[written++] = ev;
    }
    return written;
}

static int context_poll(struct sensors_poll_device_1 *dev,
                        struct sensors_event_t *events, int num)
{
    (void)dev;
    int i, nfds = 0, rc, written = 0;
    struct pollfd fds[OBJ_COUNT + 1];

    /* Build poll set: input fds + wake pipe read end. */
    for (i = 0; i < OBJ_COUNT; i++) {
        if (g_ctx.objs[i].fd >= 0) {
            fds[nfds].fd = g_ctx.objs[i].fd;
            fds[nfds].events = POLLIN;
            fds[nfds].revents = 0;
            nfds++;
        }
    }
    if (g_ctx.wake_pipe[0] >= 0) {
        fds[nfds].fd = g_ctx.wake_pipe[0];
        fds[nfds].events = POLLIN;
        fds[nfds].revents = 0;
        nfds++;
    }

    /* If a flush is already armed, do not block: deliver meta event(s) now. */
    int timeout;
    pthread_mutex_lock(&g_ctx.lock);
    uint32_t pending = g_ctx.flush_state;
    pthread_mutex_unlock(&g_ctx.lock);
    timeout = (pending != 0u) ? 0 : -1;

    rc = poll(fds, nfds, timeout);
    if (rc < 0) return -1;

    /* Drain readable input devices. */
    for (i = 0; i < OBJ_COUNT; i++) {
        if (g_ctx.objs[i].fd < 0) continue;
        /* find this obj's pollfd index (linear scan) */
        int pfd = -1, j;
        for (j = 0; j < nfds; j++) {
            if (fds[j].fd == g_ctx.objs[i].fd) { pfd = j; break; }
        }
        if (pfd < 0 || !(fds[pfd].revents & POLLIN)) continue;
        sensor_obj_t *o = &g_ctx.objs[i];
        for (;;) {
            struct input_event iev;
            ssize_t n = read(o->fd, &iev, sizeof(iev));
            if (n < 0) break;
            if ((size_t)n < sizeof(iev)) break;
            struct sensors_event_t ev;
            if (obj_feed(o, &iev, &ev)) {
                obj_finalize(o, &ev);
                if (written < num) events[written++] = ev;
            }
        }
    }

    /* Deliver any armed flush-complete meta events. */
    if (pending != 0u) {
        int added = flush_deliver_pending(events + written, num - written);
        written += added;
    }

    return written;
}

/* ---- module entry points ---- */

static int module_open(const struct hw_module_t *module, const char *id,
                       struct hw_device_t **device)
{
    (void)module;
    (void)id;
    int i;
    int pipe_rc;

    if (device == NULL) return -1;

    /* One-shot init of the static context. */
    static int initialized = 0;
    if (!initialized) {
        memset(&g_ctx, 0, sizeof(g_ctx));

        /* device ops */
        g_ctx.dev.common.tag = 0x48574454u;  /* HARDWARE_DEVICE_TAG */
        g_ctx.dev.common.version = HAL_DEVICE_VERSION;
        g_ctx.dev.common.module = (struct hw_module_t *)&HMI;
        g_ctx.dev.common.close = context_close;
        memset(g_ctx.dev.common.reserved, 0, sizeof(g_ctx.dev.common.reserved));
        g_ctx.dev.activate = context_activate;
        g_ctx.dev.setDelay = context_setDelay;
        g_ctx.dev.poll = context_poll;
        g_ctx.dev.batch = context_batch;
        g_ctx.dev.flush = context_flush;
        g_ctx.dev.inject_sensor_data = NULL;

        /* enable bitmask + flush fds (opened lazily on first use) */
        g_ctx.enable_fd = -1;
        g_ctx.flush_fd = -1;
        g_ctx.enable_state = 0u;
        g_ctx.flush_state = 0u;

        /* wake/flush self-pipe */
        pipe_rc = pipe(g_ctx.wake_pipe);
        if (pipe_rc != 0) {
            g_ctx.wake_pipe[0] = -1;
            g_ctx.wake_pipe[1] = -1;
        }

        pthread_mutex_init(&g_ctx.lock, NULL);

        /* Configure + open input devices for every physical object. */
        for (i = 0; i < OBJ_COUNT; i++) {
            sensor_obj_t *o = &g_ctx.objs[i];
            o->cfg = &g_obj_cfg[i];
            o->fd = -1;
            o->enabled = 0;
            o->delay_ns = 0;
            o->accuracy = SENSOR_STATUS_UNRELIABLE;
            o->have_event = 0;
            magcal_init(&o->magcal);
            memset(&o->shtc1, 0, sizeof(o->shtc1));
            if (o->cfg->input_name != NULL) {
                o->fd = open_input_by_name(o->cfg->input_name);
                o->poll_delay_path[0] = '\0';
                if (poll_delay_path_for(o->cfg->input_name,
                                        o->poll_delay_path,
                                        sizeof(o->poll_delay_path)) != 0) {
                    o->poll_delay_path[0] = '\0';
                }
                /* A missing input node is not fatal for this clean-room build;
                 * the sensor simply reports no events until the node exists. */
            }
        }
        initialized = 1;
    }

    *device = (struct hw_device_t *)&g_ctx.dev;
    return 0;
}

/* ---- HMI: exported HAL_MODULE_INFO_SYM (symbol name "HMI") ---- */

static struct hw_module_methods_t g_module_methods = {
    .open = module_open,
};

__attribute__((visibility("default")))
const struct sensors_module_t HMI = {
    .common = {
        .tag = HAL_MODULE_TAG,
        .module_api_version = 1,
        .hal_api_version = 0,
        .id = "sensors",
        .name = "jflte FLOSS Sensors HAL",
        .author = "Clean-room FLOSS",
        .methods = &g_module_methods,
        .dso = NULL,
        .reserved = {0},
    },
    .get_sensors_list = get_sensors_list,
};
