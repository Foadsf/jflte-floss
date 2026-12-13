#ifndef HARDWARE_SENSORS_H
#define HARDWARE_SENSORS_H

/*
 * hardware_sensors.h - Clean-room Android legacy sensors HAL (1.0) ABI structs.
 *
 * Layouts are defined to match the binary sizes measured for the stock
 * sensors.vendor.msm8960.so and the AOSP <hardware/sensors.h> legacy layout,
 * NOT copied from any blob or decompilation.
 * Every layout constraint is enforced with a compile-time _Static_assert.
 *
 * ABI ground truth (the stock HAL's open() at 0x13e5c):
 *   sizeof(struct hw_device_t) == 0x40, close() at +0x3c.
 *   sensors_poll_device_1: activate +0x40, setDelay +0x44, poll +0x48,
 *   batch +0x4c, flush +0x50, inject_sensor_data +0x54, sizeof == 0x74.
 *   sensors_event_t: version +0x00, sensor +0x04, type +0x08, reserved0 +0x0c,
 *   int64_t timestamp +0x10, data +0x18, flags +0x58, sizeof == 0x68.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "bionic_min.h"

/* offsetof is not available in -ffreestanding without stddef.h. */
#ifndef offsetof
#define offsetof(TYPE, MEMBER) __builtin_offsetof(TYPE, MEMBER)
#endif

/* Forward declarations so function-pointer members can reference incomplete
 * types before their full definition. */
struct hw_module_t;
struct hw_device_t;
struct sensors_event_t;

/* ---- Android legacy sensor types (public, AOSP) ----
 * Values match what the stock sensor service reported on the reference phone:
 * significant_motion(17), step_detector(18), step_counter(19). */
#define SENSOR_TYPE_ACCELEROMETER          1
#define SENSOR_TYPE_MAGNETIC_FIELD         2
#define SENSOR_TYPE_ORIENTATION            3
#define SENSOR_TYPE_GYROSCOPE              4
#define SENSOR_TYPE_LIGHT                  5
#define SENSOR_TYPE_PRESSURE               6
#define SENSOR_TYPE_TEMPERATURE            7
#define SENSOR_TYPE_PROXIMITY              8
#define SENSOR_TYPE_RELATIVE_HUMIDITY     12
#define SENSOR_TYPE_AMBIENT_TEMPERATURE   13
#define SENSOR_TYPE_MAGNETIC_FIELD_UNCALIBRATED 14
#define SENSOR_TYPE_GYROSCOPE_UNCALIBRATED 16
#define SENSOR_TYPE_SIGNIFICANT_MOTION    17
#define SENSOR_TYPE_STEP_DETECTOR         18
#define SENSOR_TYPE_STEP_COUNTER          19
#define SENSOR_TYPE_META_DATA             21

/* ---- sensor accuracy / status (0..3) ---- */
#define SENSOR_STATUS_UNRELIABLE     0
#define SENSOR_STATUS_ACCURACY_LOW   1
#define SENSOR_STATUS_ACCURACY_MEDIUM 2
#define SENSOR_STATUS_ACCURACY_HIGH  3

/* ---- hw_module_methods_t ---- */
struct hw_module_methods_t {
    int (*open)(const struct hw_module_t *module, const char *id,
                struct hw_device_t **device);
    void *reserved[1];
};

/* ---- hw_module_t (sizeof == 0x80) ---- */
struct hw_module_t {
    uint32_t tag;                /* 0x00 */
    uint16_t module_api_version; /* 0x04 */
    uint16_t hal_api_version;    /* 0x06 */
    const char *id;              /* 0x08 */
    const char *name;            /* 0x0c */
    const char *author;          /* 0x10 */
    struct hw_module_methods_t *methods; /* 0x14 */
    void *dso;                   /* 0x18 */
    void *reserved[25];          /* 0x1c .. 0x7c  (pad to 0x80) */
};

/* ---- hw_device_t (sizeof == 0x40) ----
 *
 * Stock open() at 0x13e5c: sizeof == 0x40, close at +0x3c.
 * The region between module (+0x08) and close (+0x3c) is reserved.
 */
struct hw_device_t {
    uint32_t tag;            /* 0x00 */
    uint32_t version;        /* 0x04 */
    struct hw_module_t *module; /* 0x08 */
    uint8_t  reserved[0x30]; /* 0x0c .. 0x3b */
    int (*close)(struct hw_device_t *device); /* 0x3c */
}; /* size 0x40 */

/* ---- sensors_poll_device_1 (sizeof == 0x74) ----
 *
 * Embeds hw_device_t (0x40 bytes) followed by the vtable slots:
 * activate 0x40, setDelay 0x44, poll 0x48, batch 0x4c, flush 0x50,
 * inject_sensor_data 0x54, then reserved padding to 0x74.
 */
struct sensors_poll_device_1 {
    struct hw_device_t common; /* 0x00 .. 0x3f */
    int (*activate)(struct sensors_poll_device_1 *dev, int handle, int enabled);       /* 0x40 */
    int (*setDelay)(struct sensors_poll_device_1 *dev, int handle, int64_t ns);        /* 0x44 */
    int (*poll)(struct sensors_poll_device_1 *dev, struct sensors_event_t *events,
                 int num);                                                               /* 0x48 */
    int (*batch)(struct sensors_poll_device_1 *dev, int handle, int flags,
                 int64_t period_ns, int64_t timeout);                                    /* 0x4c */
    int (*flush)(struct sensors_poll_device_1 *dev, int handle);                       /* 0x50 */
    int (*inject_sensor_data)(struct sensors_poll_device_1 *dev,
                              const struct sensors_event_t *data);                     /* 0x54 */
    uint32_t reserved[7];      /* 0x58 .. 0x73 */
}; /* size 0x74 */

/* ---- sensor_t (sizeof == 0x44) ----
 *
 * AOSP legacy sensors HAL 1.0 layout:
 *   name, vendor, version, handle, type, maxRange, resolution, power,
 *   minDelay, fifoReservedEventCount, fifoMaxEventCount, stringType,
 *   requiredPermission, maxDelay, flags, reserved[2].
 *
 * NOTE: version at +0x08 is mandatory. Omitting it shifts handle..flags
 *       left by 4 bytes, so SensorService reads handle where version should
 *       be and a float (maxRange) where type should be.
 */
struct sensor_t {
    const char *name;                   /* 0x00 */
    const char *vendor;                 /* 0x04 */
    int32_t     version;                /* 0x08 (1 for all sensors) */
    int32_t     handle;                 /* 0x0c */
    int32_t     type;                   /* 0x10 */
    float       maxRange;               /* 0x14 */
    float       resolution;             /* 0x18 */
    float       power;                  /* 0x1c */
    int32_t     minDelay;               /* 0x20 */
    uint32_t    fifoReservedEventCount; /* 0x24 */
    uint32_t    fifoMaxEventCount;      /* 0x28 */
    const char *stringType;             /* 0x2c (NULL for standard types 1..19) */
    const char *requiredPermission;     /* 0x30 (NULL, or ACTIVITY_RECOGNITION for 18/19) */
    int32_t     maxDelay;               /* 0x34 */
    uint32_t    flags;                  /* 0x38 */
    void       *reserved[2];            /* 0x3c .. 0x43 */
}; /* size 0x44 */

/* ---- sensor_t flags (AOSP legacy) ---- */
#define SENSOR_FLAG_CONTINUOUS_MODE 0x0u   /* continuous reporting */
#define SENSOR_FLAG_WAKE_UP         0x1u   /* wake-up sensor */
#define SENSOR_FLAG_ON_CHANGE_MODE  0x2u   /* on-change mode */
#define SENSOR_FLAG_ONE_SHOT_MODE   0x4u   /* one-shot mode */
#define SENSOR_FLAG_SPECIAL         0x6u   /* special reporting mode */

/* ---- Compile-time ABI gate for sensor_t ---- */
_Static_assert(__builtin_offsetof(struct sensor_t, name) == 0x00U, "sensor_t name offset");
_Static_assert(__builtin_offsetof(struct sensor_t, vendor) == 0x04U, "sensor_t vendor offset");
_Static_assert(__builtin_offsetof(struct sensor_t, version) == 0x08U, "sensor_t version offset");
_Static_assert(__builtin_offsetof(struct sensor_t, handle) == 0x0cU, "sensor_t handle offset");
_Static_assert(__builtin_offsetof(struct sensor_t, type) == 0x10U, "sensor_t type offset");
_Static_assert(__builtin_offsetof(struct sensor_t, maxRange) == 0x14U, "sensor_t maxRange offset");
_Static_assert(__builtin_offsetof(struct sensor_t, resolution) == 0x18U, "sensor_t resolution offset");
_Static_assert(__builtin_offsetof(struct sensor_t, power) == 0x1cU, "sensor_t power offset");
_Static_assert(__builtin_offsetof(struct sensor_t, minDelay) == 0x20U, "sensor_t minDelay offset");
_Static_assert(__builtin_offsetof(struct sensor_t, fifoReservedEventCount) == 0x24U,
               "sensor_t fifoReservedEventCount offset");
_Static_assert(__builtin_offsetof(struct sensor_t, fifoMaxEventCount) == 0x28U,
               "sensor_t fifoMaxEventCount offset");
_Static_assert(__builtin_offsetof(struct sensor_t, stringType) == 0x2cU, "sensor_t stringType offset");
_Static_assert(__builtin_offsetof(struct sensor_t, requiredPermission) == 0x30U,
               "sensor_t requiredPermission offset");
_Static_assert(__builtin_offsetof(struct sensor_t, maxDelay) == 0x34U, "sensor_t maxDelay offset");
_Static_assert(__builtin_offsetof(struct sensor_t, flags) == 0x38U, "sensor_t flags offset");
_Static_assert(__builtin_offsetof(struct sensor_t, reserved) == 0x3cU, "sensor_t reserved offset");
_Static_assert(sizeof(struct sensor_t) == 0x44U, "sensor_t size");

/* ---- sensors_vec_t ---- */
struct sensors_vec_t {
    float x;
    float y;
    float z;
    uint8_t status;
    uint8_t reserved[3];
};

/* ---- sensors_event_t (sizeof == 0x68) ----
 *
 * ABI_GROUND_TRUTH.txt (D2): int32_t reserved0 at +0x0c and a true int64_t
 * timestamp at +0x10 (not split into seconds/nanoseconds), data at +0x18,
 * flags at +0x58, sizeof == 0x68 under 32-bit ARM AAPCS.
 */
struct sensors_event_t {
    int32_t version;       /* 0x00 */
    int32_t sensor;        /* 0x04 */
    int32_t type;          /* 0x08 */
    int32_t reserved0;     /* 0x0c */
    int64_t timestamp;     /* 0x10 (nanoseconds) */
    union {                /* 0x18 .. 0x57 */
        float data[16];
        float pressure;
        float light;
        float temperature;
        float relative_humidity;
        uint32_t step_counter;
        uint32_t significant_event;
        struct { int32_t sensor, what; } meta_data;
        uint8_t raw[64];
    } data;
    int32_t flags;         /* 0x58 */
    uint8_t reserved[12];  /* 0x5c .. 0x67 */
};

/* ---- sensors_module_t (get_sensors_list at offset 0x80; sizeof == 0x84) ---- */
struct sensors_module_t {
    struct hw_module_t common;                                    /* 0x00 .. 0x7f */
    int (*get_sensors_list)(struct sensors_module_t *module,
                            struct sensor_t const **list);        /* 0x80 */
};

/* ---- Compile-time ABI gate  ---- */
_Static_assert(sizeof(struct hw_module_t) == 0x80U,
               "struct hw_module_t must be 0x80 bytes");
_Static_assert(__builtin_offsetof(struct hw_module_t, methods) == 0x14U,
               "offsetof(hw_module_t, methods) must be 0x14");
_Static_assert(__builtin_offsetof(struct sensors_module_t, get_sensors_list) == 0x80U,
               "offsetof(sensors_module_t, get_sensors_list) must be 0x80");
_Static_assert(sizeof(struct sensors_module_t) == 0x84U,
               "struct sensors_module_t must be 0x84 bytes");

_Static_assert(sizeof(struct hw_device_t) == 0x40U,
               "struct hw_device_t must be 0x40 bytes");
_Static_assert(__builtin_offsetof(struct hw_device_t, close) == 0x3cU,
               "offsetof(hw_device_t, close) must be 0x3c");
_Static_assert(__builtin_offsetof(struct sensors_poll_device_1, activate) == 0x40U,
               "offsetof(sensors_poll_device_1, activate) must be 0x40");
_Static_assert(__builtin_offsetof(struct sensors_poll_device_1, setDelay) == 0x44U,
               "offsetof(sensors_poll_device_1, setDelay) must be 0x44");
_Static_assert(__builtin_offsetof(struct sensors_poll_device_1, poll) == 0x48U,
               "offsetof(sensors_poll_device_1, poll) must be 0x48");
_Static_assert(__builtin_offsetof(struct sensors_poll_device_1, batch) == 0x4cU,
               "offsetof(sensors_poll_device_1, batch) must be 0x4c");
_Static_assert(__builtin_offsetof(struct sensors_poll_device_1, flush) == 0x50U,
               "offsetof(sensors_poll_device_1, flush) must be 0x50");
_Static_assert(__builtin_offsetof(struct sensors_poll_device_1, inject_sensor_data) == 0x54U,
               "offsetof(sensors_poll_device_1, inject_sensor_data) must be 0x54");
_Static_assert(sizeof(struct sensors_poll_device_1) == 0x74U,
               "struct sensors_poll_device_1 must be 0x74 bytes");

_Static_assert(sizeof(struct sensor_t) == 0x44U,
               "struct sensor_t must be 0x44 (68) bytes");
_Static_assert(__builtin_offsetof(struct sensors_event_t, version) == 0x00U,
               "offsetof(sensors_event_t, version) must be 0x00");
_Static_assert(__builtin_offsetof(struct sensors_event_t, sensor) == 0x04U,
               "offsetof(sensors_event_t, sensor) must be 0x04");
_Static_assert(__builtin_offsetof(struct sensors_event_t, type) == 0x08U,
               "offsetof(sensors_event_t, type) must be 0x08");
_Static_assert(__builtin_offsetof(struct sensors_event_t, reserved0) == 0x0cU,
               "offsetof(sensors_event_t, reserved0) must be 0x0c");
_Static_assert(__builtin_offsetof(struct sensors_event_t, timestamp) == 0x10U,
               "offsetof(sensors_event_t, timestamp) must be 0x10");
_Static_assert(__builtin_offsetof(struct sensors_event_t, data) == 0x18U,
               "offsetof(sensors_event_t, data) must be 0x18");
_Static_assert(__builtin_offsetof(struct sensors_event_t, flags) == 0x58U,
               "offsetof(sensors_event_t, flags) must be 0x58");
_Static_assert(sizeof(struct sensors_event_t) == 0x68U,
               "struct sensors_event_t must be 0x68 (104) bytes");

#endif /* HARDWARE_SENSORS_H */
