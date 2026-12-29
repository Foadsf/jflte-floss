/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The part of Android's hardware/hardware.h and hardware/sensors.h that a
 * sensors module needs (the NDK does not ship them). The layout is ABI: the
 * asserts below pin the 64-bit offsets that the vendor's sensors@1.0 loader
 * uses.
 */
#pragma once
#include <stddef.h>
#include <stdint.h>

#define HARDWARE_MODULE_TAG 0x48574d54u /* 'HWMT' */
#define HARDWARE_DEVICE_TAG 0x48574454u /* 'HWDT' */
#define SENSORS_MODULE_VERSION 0x0001u  /* 0.1 */
#define HARDWARE_HAL_VERSION 0x0100u    /* 1.0 */
#define SENSORS_DEVICE_VERSION 0x01040001u /* 1.4, header 1 */

enum {
    SENSOR_TYPE_META = 0,
    SENSOR_TYPE_ACCEL = 1,
    SENSOR_TYPE_MAG = 2,
    SENSOR_TYPE_GYRO = 4,
    SENSOR_TYPE_LIGHT = 5,
    SENSOR_TYPE_PRESSURE = 6,
    SENSOR_TYPE_PROXIMITY = 8,
    SENSOR_TYPE_ROTATION = 11,
    SENSOR_TYPE_MAG_UNCAL = 14,
    SENSOR_TYPE_GAME_ROTATION = 15,
    SENSOR_TYPE_GYRO_UNCAL = 16,
    SENSOR_TYPE_SIG_MOTION = 17,
    SENSOR_TYPE_STEP_DET = 18,
    SENSOR_TYPE_STEP_CNT = 19,
    SENSOR_TYPE_TILT = 22,
    SENSOR_TYPE_PICKUP = 25,
    SENSOR_TYPE_ACCEL_UNCAL = 35,
    SENSOR_TYPE_PRIVATE = 0x10000,
};
enum { /* sensor_t.flags */
    FLAG_WAKE_UP = 1,
    FLAG_CONTINUOUS = 0,
    FLAG_ON_CHANGE = 2,
    FLAG_ONE_SHOT = 4,
    FLAG_SPECIAL = 6,
    FLAG_MODE_MASK = 0xe,
};
#define META_FLUSH_COMPLETE 1
#define META_DATA_VERSION 0 /* enum META_DATA_VERSION in current AOSP; stock uses 0 too */
#define ACCURACY_HIGH 3

struct hw_module_t;
struct hw_device_t;
struct hw_module_methods_t {
    int (*open)(const struct hw_module_t *, const char *id, struct hw_device_t **);
};
struct hw_module_t {
    uint32_t tag;
    uint16_t module_api_version, hal_api_version;
    const char *id, *name, *author;
    struct hw_module_methods_t *methods;
    void *dso;
#ifdef __LP64__
    uint64_t reserved[32 - 7];
#else
    uint32_t reserved[32 - 7];
#endif
};
struct hw_device_t {
    uint32_t tag, version;
    struct hw_module_t *module;
#ifdef __LP64__
    uint64_t reserved[12];
#else
    uint32_t reserved[12];
#endif
    int (*close)(struct hw_device_t *);
};

struct sensor_t {
    const char *name, *vendor;
    int version, handle, type;
    float maxRange, resolution, power;
    int32_t minDelay; /* us */
    uint32_t fifoReservedEventCount, fifoMaxEventCount;
    const char *stringType, *requiredPermission;
#ifdef __LP64__
    int64_t maxDelay; /* us */
    uint64_t flags;
#else
    int32_t maxDelay;
    uint32_t flags;
#endif
    void *reserved[2];
};

typedef struct sensors_event_t {
    int32_t version, sensor, type, reserved0;
    int64_t timestamp;
    union {
        float data[16];
        struct { float v[3]; int8_t status; uint8_t reserved[3]; } vec;
        struct { int32_t what, sensor; } meta;
        uint64_t step_counter;
    };
    uint32_t flags, reserved1[3];
} sensors_event_t;

struct sensors_module_t {
    struct hw_module_t common;
    int (*get_sensors_list)(struct sensors_module_t *, struct sensor_t const **);
    int (*set_operation_mode)(unsigned int mode);
};
struct sensors_poll_device_1 {
    struct hw_device_t common;
    int (*activate)(struct sensors_poll_device_1 *, int handle, int enabled);
    int (*setDelay)(struct sensors_poll_device_1 *, int handle, int64_t ns);
    int (*poll)(struct sensors_poll_device_1 *, sensors_event_t *, int count);
    int (*batch)(struct sensors_poll_device_1 *, int handle, int flags, int64_t period_ns, int64_t latency_ns);
    int (*flush)(struct sensors_poll_device_1 *, int handle);
    int (*inject_sensor_data)(struct sensors_poll_device_1 *, const sensors_event_t *);
    int (*register_direct_channel)(struct sensors_poll_device_1 *, const void *mem, int channel);
    int (*config_direct_report)(struct sensors_poll_device_1 *, int handle, int channel, const void *cfg);
    void (*reserved_procs[5])(void);
};

#ifdef __LP64__
#define AT(t, f, o) _Static_assert(offsetof(t, f) == (o), #t "." #f)
AT(struct hw_module_t, methods, 0x20);
_Static_assert(sizeof(struct hw_module_t) == 0xf8, "hw_module_t");
AT(struct sensors_module_t, get_sensors_list, 0xf8);
AT(struct sensors_module_t, set_operation_mode, 0x100);
AT(struct hw_device_t, version, 4);
AT(struct hw_device_t, close, 0x70);
AT(struct sensors_poll_device_1, activate, 0x78);
AT(struct sensors_poll_device_1, setDelay, 0x80);
AT(struct sensors_poll_device_1, poll, 0x88);
AT(struct sensors_poll_device_1, batch, 0x90);
AT(struct sensors_poll_device_1, flush, 0x98);
AT(struct sensors_poll_device_1, inject_sensor_data, 0xa0);
AT(struct sensors_poll_device_1, register_direct_channel, 0xa8);
AT(struct sensors_poll_device_1, config_direct_report, 0xb0);
AT(struct sensor_t, version, 0x10);
AT(struct sensor_t, type, 0x18);
AT(struct sensor_t, minDelay, 0x28);
AT(struct sensor_t, stringType, 0x38);
AT(struct sensor_t, maxDelay, 0x48);
AT(struct sensor_t, flags, 0x50);
_Static_assert(sizeof(struct sensor_t) == 0x68, "sensor_t");
#undef AT
#endif
_Static_assert(offsetof(sensors_event_t, type) == 8, "type");
_Static_assert(offsetof(sensors_event_t, timestamp) == 0x10, "timestamp");
_Static_assert(offsetof(sensors_event_t, data) == 0x18, "data");
_Static_assert(offsetof(sensors_event_t, meta.sensor) == 0x1c, "meta.sensor");
_Static_assert(offsetof(sensors_event_t, flags) == 0x58, "flags");
_Static_assert(sizeof(sensors_event_t) == 0x68, "sensors_event_t");
