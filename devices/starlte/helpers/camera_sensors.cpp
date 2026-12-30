// SPDX-License-Identifier: Apache-2.0
/*
 * Free libsensorlistener.so: gives the camera code the newest reading of a few sensors, taken from Android's sensor service
 * by one thread. A sensor is named by one bit; every sensor has its own place in the caller's struct (offsets below).
 *
 * Unlike the stock library, enabling a sensor fails when the sensor service gives no event queue. The stock one reports
 * success, and the camera code then asks for the reading of a sensor that never starts on every frame.
 */
#include <android/log.h>
#include <android/sensor.h>
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#define API __attribute__((visibility("default")))
#define LOG(...) __android_log_print(ANDROID_LOG_INFO, "SensorListener", __VA_ARGS__)

// from LineageOS' libshim_sensorndkbridge
extern "C" ALooper *ALooper_forCamera();
extern "C" int ALooper_release_forCamera(ALooper *);
extern "C" int ALooper_pollOnce_camera(ALooper *, int ms, int *fd, int *events, void **data);

enum { ACCEL = 1, GYRO = 2, LIGHT = 4, ROTATION = 8, FLICKER = 0x10, LIGHT_IR = 0x20, PROX_FLICKER = 0x40 };

namespace android {
struct SensorListenerEvent {
    float accel[3]; uint32_t pad0;
    float gyro[3]; uint32_t pad1; int64_t gyroTime;   // 0x10, 0x20
    float light;                                      // 0x28
    uint32_t rotation;                                // 0x2c: 0 to 3, quarter turns
    float flicker[9];                                 // 0x30: ambient light, light sensor model, flicker frequency, ...
    float lightIr[7];                                 // 0x54
    float proxFlicker;                                // 0x70
};
static_assert(offsetof(SensorListenerEvent, light) == 0x28 && offsetof(SensorListenerEvent, lightIr) == 0x54 && offsetof(SensorListenerEvent, proxFlicker) == 0x70, "layout");
}
using android::SensorListenerEvent;

static const struct { int id, type; } kinds[] = {{ACCEL, 1}, {GYRO, 4}, {LIGHT, 5}, {ROTATION, 27}, {FLICKER, 0x10029}, {LIGHT_IR, 0x1002a}, {PROX_FLICKER, 0x1002f}};

static pthread_mutex_t control = PTHREAD_MUTEX_INITIALIZER, lock = PTHREAD_MUTEX_INITIALIZER;   // control before lock
static pthread_cond_t arrived;                    // uses the monotonic clock
static pthread_once_t once = PTHREAD_ONCE_INIT;
static SensorListenerEvent now;                   // under lock, as are `valid` and `count`
static int valid;                                 // sensors with a reading
static unsigned count[sizeof kinds / sizeof *kinds];
static int enabled, shared;                       // sensors in use; in use by both cameras. Under control, as is the rest
static volatile bool running;
static pthread_t thread;
static ALooper *looper;
static ASensorManager *manager;
static ASensorEventQueue *queue;

static void init() {
    pthread_condattr_t a; pthread_condattr_init(&a); pthread_condattr_setclock(&a, CLOCK_MONOTONIC);
    pthread_cond_init(&arrived, &a); pthread_condattr_destroy(&a);
}

static int kind(int id) { for (size_t i = 0; i < sizeof kinds / sizeof *kinds; i++) if (kinds[i].id == id) return static_cast<int>(i); return -1; }

// The number the camera code knows the rear light sensor by
static float model() {
    static const struct { const char *name; float number; } models[] = {{"MAX86900", 0}, {"MAX86906", 0}, {"MAX86907B", 1}, {"MAX86917", 1},
        {"MAX86902", 2}, {"MAX86909", 3}, {"ADPD143RI", 4}, {"SFH7832", 6}, {"MAX86915", 7}};
    char s[24] = ""; float n = 1;
    FILE *f = fopen("/sys/class/sensors/hrm_sensor/name", "re");
    if (!f) return n;
    if (fgets(s, sizeof s, f)) s[strcspn(s, "\n")] = 0;
    fclose(f);
    for (auto &m : models) if (!strcmp(s, m.name)) n = m.number;
    return n;
}

static void take(const ASensorEvent &e) {
    int k = 0; while (k < 7 && kinds[k].type != e.type) k++;
    if (k == 7) return;
    switch (kinds[k].id) {
    case ACCEL: memcpy(now.accel, e.data, sizeof now.accel); break;
    case GYRO: memcpy(now.gyro, e.data, sizeof now.gyro); now.gyroTime = e.timestamp; break;
    case LIGHT: now.light = e.data[0]; break;
    case ROTATION:
        if (!(e.data[0] >= 0 && e.data[0] <= 3)) return;
        now.rotation = static_cast<uint32_t>(e.data[0]); break;
    case FLICKER:   // -1 or -2: this event carries only a new flicker frequency
        if (e.data[0] == -1.f || e.data[0] == -2.f) now.flicker[2] = e.data[1]; else now.flicker[0] = e.data[0];
        break;
    case LIGHT_IR: memcpy(now.lightIr, e.data, sizeof now.lightIr); break;
    case PROX_FLICKER: now.proxFlicker = e.data[0]; break;
    }
    valid |= kinds[k].id; count[k]++;
}

static void *loop(void *) {
    ASensorEvent e[8]; ssize_t n;
    pthread_setname_np(pthread_self(), "camera-sensors");
    while (running) {
        ALooper_pollOnce_camera(looper, 300, nullptr, nullptr, nullptr);
        while (running && (n = ASensorEventQueue_getEvents(queue, e, 8)) > 0) {
            pthread_mutex_lock(&lock);
            for (ssize_t i = 0; i < n; i++) take(e[i]);
            pthread_cond_broadcast(&arrived);
            pthread_mutex_unlock(&lock);
        }
    }
    return nullptr;
}

static void stop() {
    if (running) { running = false; ALooper_wake(looper); pthread_join(thread, nullptr); }
    if (queue) ASensorManager_destroyEventQueue(manager, queue);
    if (looper) ALooper_release_forCamera(looper);
    queue = nullptr; looper = nullptr;
}

static int start() {
    if (running) return 0;
    if (!(looper = ALooper_forCamera())) return -ENOMEM;
    if (!(queue = ASensorManager_createEventQueue(manager, looper, 0, nullptr, nullptr))) { LOG("the sensor service gave no event queue"); stop(); return -ENODEV; }
    running = true;
    int r = pthread_create(&thread, nullptr, loop, nullptr);
    if (r) { running = false; stop(); }
    return -r;
}

static const ASensor *find(int type) {
    if (!manager) manager = ASensorManager_getInstanceForPackage(nullptr);
    return manager ? ASensorManager_getDefaultSensor(manager, type) : nullptr;
}

namespace android {
API void *sensor_listener_load() { pthread_once(&once, init); return &now; }

API int sensor_listener_unload(void **handle) {
    if (!handle) return -EINVAL;
    pthread_mutex_lock(&control);
    if (!enabled) *handle = nullptr;      // else the caller goes on using it for another sensor
    pthread_mutex_unlock(&control);
    return 0;
}

API int sensor_listener_enable_sensor(void *handle, int id, int periodUs) {
    int k = kind(id);
    if (!handle) return -EINVAL;
    if (k < 0) return -ENODEV;
    pthread_mutex_lock(&control);
    int r = 0; const ASensor *s;
    if (enabled & id) shared |= id;
    else {
        if (!(s = find(kinds[k].type))) r = -ENODEV;
        else if (!(r = start())) {
            float m = id == FLICKER ? model() : 0;
            pthread_mutex_lock(&lock); if (id == FLICKER) now.flicker[1] = m; valid &= ~id; pthread_mutex_unlock(&lock);
            if (ASensorEventQueue_registerSensor(queue, s, periodUs > 0 ? periodUs : 0, 0) < 0) r = -ENODEV; else enabled |= id;
            if (!enabled) stop();
        }
    }
    LOG("sensor %#x: %s", static_cast<unsigned>(id), r ? strerror(-r) : "on");
    pthread_mutex_unlock(&control);
    return r;
}

API int sensor_listener_disable_sensor(void *handle, int id) {
    int k = kind(id);
    if (!handle || k < 0) return -EINVAL;
    pthread_mutex_lock(&control);
    if (shared & id) shared &= ~id;
    else if (enabled & id) {
        const ASensor *s = find(kinds[k].type);
        if (s) ASensorEventQueue_disableSensor(queue, s);
        enabled &= ~id;
        pthread_mutex_lock(&lock); valid &= ~id; pthread_mutex_unlock(&lock);
        if (!enabled) stop();
    }
    pthread_mutex_unlock(&control);
    return 0;
}

// Copy the newest reading; with `wait`, wait up to 2 s for the next one. -EAGAIN: no reading yet.
API int sensor_listener_get_data(void *handle, int id, SensorListenerEvent *out, bool wait) {
    int k = kind(id);
    if (!handle || !out || k < 0) return -EINVAL;
    if (!(__atomic_load_n(&enabled, __ATOMIC_RELAXED) & id)) return -EINVAL;
    pthread_mutex_lock(&lock);
    if (!(valid & id)) { pthread_mutex_unlock(&lock); return -EAGAIN; }
    if (wait) {
        struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); t.tv_sec += 2;
        for (unsigned c = count[k]; count[k] == c && !pthread_cond_timedwait(&arrived, &lock, &t);) {}
    }
    switch (id) {
    case ACCEL: memcpy(out->accel, now.accel, sizeof now.accel); break;
    case GYRO: memcpy(out->gyro, now.gyro, sizeof now.gyro); out->gyroTime = now.gyroTime; break;
    case LIGHT: out->light = now.light; break;
    case ROTATION: out->rotation = now.rotation; break;
    case FLICKER: memcpy(out->flicker, now.flicker, sizeof now.flicker); break;
    case LIGHT_IR: memcpy(out->lightIr, now.lightIr, sizeof now.lightIr); break;
    case PROX_FLICKER: out->proxFlicker = now.proxFlicker; break;
    }
    pthread_mutex_unlock(&lock);
    return 0;
}
}
