// SPDX-License-Identifier: Apache-2.0
// The invented GPS driver of the test: writes down every call and returns gResult.
#pragma once

#include <math.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include <mutex>
#include <set>
#include <string>

#include "LegacyGps.h"

// ---- Text ----

static int gLines = 0;
static void say(const char* format, ...) __attribute__((format(printf, 1, 2)));
static void say(const char* format, ...) {
    static std::mutex mutex;
    std::lock_guard<std::mutex> lock(mutex);
    va_list args;
    va_start(args, format);
    vprintf(format, args);
    va_end(args);
    putchar('\n');
    gLines++;
}

static std::string hex(const void* data, size_t size) {
    std::string s;
    char b[3];
    for (size_t i = 0; i < size; i++) {
        snprintf(b, sizeof(b), "%02x", static_cast<const uint8_t*>(data)[i]);
        s += b;
    }
    return s;
}

static const char* have(const void* p) { return p != nullptr ? "set" : "null"; }
template <class R, class... A>
static const char* have(R (*p)(A...)) { return p != nullptr ? "set" : "null"; }
static const char* text(const char* s) { return s != nullptr ? s : "(null)"; }

// ---- The driver ----

static int gResult = 0;
static bool gHasExtensions = true;
static bool gCapabilityOnInit = true;
static std::set<std::string> gAsked;

static struct {
    s9::Callbacks* gps;
    GpsXtraCallbacks* xtra;
    AGpsCallbacks* agps;
    AGpsRilCallbacks* ril;
    GpsGeofenceCallbacks* geofence;
    GpsMeasurementCallbacks* measurement;
    GpsNavigationMessageCallbacks* navigation;
    FlpCallbacks* flp;
} cb;

static int gpsInit(GpsCallbacks* callbacks) {
    cb.gps = reinterpret_cast<s9::Callbacks*>(callbacks);
    const auto& c = *cb.gps;
    say("  gps.init size=%zu location=%s status=%s sv=%s nmea=%s capabilities=%s acquire=%s release=%s thread=%s time=%s info=%s gnss_sv=%s "
        "request_location=%s nfw=%s emergency=%s",
        c.base.size, have(c.base.location_cb), have(c.base.status_cb), have(c.base.sv_status_cb), have(c.base.nmea_cb),
        have(c.base.set_capabilities_cb), have(c.base.acquire_wakelock_cb), have(c.base.release_wakelock_cb), have(c.base.create_thread_cb),
        have(c.base.request_utc_time_cb), have(c.base.set_system_info_cb), have(c.base.gnss_sv_status_cb), have(c.request_location_cb),
        have(c.nfw_notify_cb), have(c.is_in_emergency_session_cb));
    return gResult;
}
static int gpsStart() { say("  gps.start"); return gResult; }
static int gpsStop() { say("  gps.stop"); return gResult; }
static void gpsCleanup() { say("  gps.cleanup"); }
static int gpsInjectTime(GpsUtcTime time, int64_t reference, int uncertainty) {
    say("  gps.inject_time %lld %lld %d", (long long)time, (long long)reference, uncertainty);
    return gResult;
}
static int gpsInjectLocation(double latitude, double longitude, float accuracy) {
    say("  gps.inject_location %a %a %a", latitude, longitude, accuracy);
    return gResult;
}
static void gpsDelete(GpsAidingData flags) { say("  gps.delete_aiding_data %x", flags); }
static int gpsMode(GpsPositionMode mode, GpsPositionRecurrence recurrence, uint32_t interval, uint32_t accuracy, uint32_t time, bool low) {
    say("  gps.set_position_mode %u %u %u %u %u low=%d", mode, recurrence, interval, accuracy, time, low);
    return gResult;
}

static int xtraInit(GpsXtraCallbacks* c) {
    cb.xtra = c;
    say("  xtra.init %s %s", have(c->download_request_cb), have(c->create_thread_cb));
    return gResult;
}
static int xtraInject(char* data, int length) { say("  xtra.inject %d %s", length, hex(data, length).c_str()); return gResult; }
static GpsXtraInterface gXtra = {sizeof(gXtra), xtraInit, xtraInject};

static void agpsInit(AGpsCallbacks* c) {
    cb.agps = c;
    say("  agps.init %s %s", have(c->status_cb), have(c->create_thread_cb));
}
static int agpsOpen(const char* apn) { say("  agps.open %s", text(apn)); return gResult; }
static int agpsClosed() { say("  agps.closed"); return gResult; }
static int agpsFailed() { say("  agps.failed"); return gResult; }
static int agpsServer(AGpsType type, const char* host, int port) { say("  agps.set_server %u %s %d", type, text(host), port); return gResult; }
static int agpsOpenType(const char* apn, ApnIpType type, uint64_t handle) {
    say("  agps.open_with_type %s %u network=%llx", text(apn), type, (unsigned long long)handle);
    return gResult;
}
static AGpsInterface gAgps = {sizeof(gAgps), agpsInit, agpsOpen, agpsClosed, agpsFailed, agpsServer,
                              reinterpret_cast<int (*)(const char*, ApnIpType)>(agpsOpenType)};

static void rilInit(AGpsRilCallbacks* c) {
    cb.ril = c;
    say("  ril.init %s %s %s", have(c->request_setid), have(c->request_refloc), have(c->create_thread_cb));
}
static void rilLocation(const AGpsRefLocation* location, size_t size) {
    AGpsRefLocation copy = *location;
    memset(reinterpret_cast<char*>(&copy) + 2, 0, 2);  // padding: the stock library does not set it
    say("  ril.set_ref_location %zu %s", size, hex(&copy, sizeof(copy)).c_str());
}
static void rilSetId(AGpsSetIDType type, const char* id) { say("  ril.set_set_id %u %s", type, text(id)); }
static void rilMessage(uint8_t*, size_t) { say("  ril.ni_message"); }
static void rilState(int connected, int type, int roaming, const char* extra) {
    say("  ril.update_network_state %d %d %d %s", connected, type, roaming, text(extra));
}
static void rilAvailability(int available, const char* apn) { say("  ril.update_network_availability %d %s", available, text(apn)); }
static void rilState2(uint64_t handle, bool connected, uint16_t capabilities, const char* apn) {
    say("  ril.update_network_state_2_0 %llx %d %x %s", (unsigned long long)handle, connected, capabilities, text(apn));
}
static s9::RilInterface gRil = {{sizeof(gRil), rilInit, rilLocation, rilSetId, rilMessage, rilState, rilAvailability}, rilState2};

static GpsNiInterface gNi = {sizeof(gNi), nullptr, nullptr};  // the library does not pass it on

static void geofenceInit(GpsGeofenceCallbacks* c) {
    cb.geofence = c;
    say("  geofence.init %s %s %s %s %s %s %s", have(c->geofence_transition_callback), have(c->geofence_status_callback),
        have(c->geofence_add_callback), have(c->geofence_remove_callback), have(c->geofence_pause_callback),
        have(c->geofence_resume_callback), have(c->create_thread_cb));
}
static void geofenceAdd(int32_t id, double latitude, double longitude, double radius, int last, int monitor, int responsiveness, int timer) {
    say("  geofence.add %d %a %a %a %d %d %d %d", id, latitude, longitude, radius, last, monitor, responsiveness, timer);
}
static void geofencePause(int32_t id) { say("  geofence.pause %d", id); }
static void geofenceResume(int32_t id, int monitor) { say("  geofence.resume %d %d", id, monitor); }
static void geofenceRemove(int32_t id) { say("  geofence.remove %d", id); }
static GpsGeofencingInterface gGeofence = {sizeof(gGeofence), geofenceInit, geofenceAdd, geofencePause, geofenceResume, geofenceRemove};

static int measurementInit(GpsMeasurementCallbacks* c) {
    cb.measurement = c;
    say("  measurement.init size=%zu %s %s", c->size, have(c->measurement_callback), have(c->gnss_measurement_callback));
    return gResult;
}
static void measurementClose() { say("  measurement.close"); }
static int measurementInit11(GpsMeasurementCallbacks* c, bool full) {
    cb.measurement = c;
    say("  measurement.init_1_1 size=%zu %s %s full=%d", c->size, have(c->measurement_callback), have(c->gnss_measurement_callback), full);
    return gResult;
}
static s9::MeasurementInterface gMeasurement = {{sizeof(gMeasurement), measurementInit, measurementClose}, measurementInit11};

static int navigationInit(GpsNavigationMessageCallbacks* c) {
    cb.navigation = c;
    say("  navigation.init size=%zu %s %s", c->size, have(c->navigation_message_callback), have(c->gnss_navigation_message_callback));
    return gResult;
}
static void navigationClose() { say("  navigation.close"); }
static GpsNavigationMessageInterface gNavigation = {sizeof(gNavigation), navigationInit, navigationClose};

static void configurationUpdate(const char* data, int32_t length) { say("  configuration.update %d [%s]", length, text(data)); }
static ::GnssConfigurationInterface gConfiguration = {sizeof(gConfiguration), configurationUpdate};

static s9::InternalState gState;
static size_t gStateSize = 0;
static size_t debugState(char* buffer, size_t size) {
    say("  debug.get_internal_state %zu", size);
    memcpy(buffer, &gState, sizeof(gState));
    return gStateSize;
}
static GpsDebugInterface gDebug = {sizeof(gDebug), debugState};

static const void* gpsExtension(const char* name) {
    gAsked.insert(name);
    if (!gHasExtensions) return nullptr;
    static const struct { const char* name; const void* iface; } kAll[] = {
            {GPS_XTRA_INTERFACE, &gXtra}, {AGPS_INTERFACE, &gAgps}, {AGPS_RIL_INTERFACE, &gRil}, {GPS_NI_INTERFACE, &gNi},
            {GPS_GEOFENCING_INTERFACE, &gGeofence}, {GPS_MEASUREMENT_INTERFACE, &gMeasurement},
            {GPS_NAVIGATION_MESSAGE_INTERFACE, &gNavigation}, {GNSS_CONFIGURATION_INTERFACE, &gConfiguration}, {GPS_DEBUG_INTERFACE, &gDebug}};
    for (const auto& e : kAll) {
        if (strcmp(e.name, name) == 0) return e.iface;
    }
    say("  unknown extension %s", name);
    return nullptr;
}
static GpsInterface gGps = {sizeof(gGps), gpsInit, gpsStart, gpsStop, gpsCleanup, gpsInjectTime, gpsInjectLocation, gpsDelete,
                            reinterpret_cast<decltype(GpsInterface::set_position_mode)>(gpsMode), gpsExtension};

static int flpInit(FlpCallbacks* c) {
    cb.flp = c;
    say("  flp.init size=%zu %s %s %s %s %s %s", c->size, have(c->location_cb), have(c->acquire_wakelock_cb), have(c->release_wakelock_cb),
        have(c->set_thread_event_cb), have(c->flp_capabilities_cb), have(c->flp_status_cb));
    if (gCapabilityOnInit) c->flp_capabilities_cb(CAPABILITY_GNSS);
    return gResult;
}
static int flpBatchSize() { say("  flp.get_batch_size"); return 70000 + gResult; }
static int flpStart(int id, FlpBatchOptions* o) {
    say("  flp.start %d power=%a sources=%x flags=%x period=%lld displacement=%a", id, o->max_power_allocation_mW, o->sources_to_use, o->flags,
        (long long)o->period_ns, o->smallest_displacement_meters);
    return gResult;
}
static int flpUpdate(int, FlpBatchOptions*) { say("  flp.update"); return gResult; }
static int flpStop(int id) { say("  flp.stop %d", id); return gResult; }
static void flpCleanup() { say("  flp.cleanup"); }
static void flpGet(int n) { say("  flp.get_batched_location %d", n); }
static int flpInject(FlpLocation*) { say("  flp.inject"); return gResult; }
static const void* flpExtension(const char* name) { say("  flp.get_extension %s", name); return nullptr; }
static void flpFlush() { say("  flp.flush"); }
static FlpLocationInterface gFlp = {sizeof(gFlp), flpInit, flpBatchSize, flpStart, flpUpdate, flpStop, flpCleanup, flpGet, flpInject,
                                    flpExtension, flpFlush};

// ---- How the library gets to it ----

enum Failure { NONE, NO_MODULE, NO_DEVICE, NO_IFACE };
static Failure gGpsFailure = NONE, gFlpFailure = NONE;
static const GpsInterface* gpsGet(struct gps_device_t*) { return gGpsFailure == NO_IFACE ? nullptr : &gGps; }
static const FlpLocationInterface* flpGetIface(struct flp_device_t*) { return gFlpFailure == NO_IFACE ? nullptr : &gFlp; }
static gps_device_t gGpsDevice;
static flp_device_t gFlpDevice;
static int openDevice(const hw_module_t* module, const char* id, hw_device_t** device) {
    say("  open %s %s", module->id, id);
    bool gps = strcmp(module->id, "gps") == 0;
    if ((gps ? gGpsFailure : gFlpFailure) == NO_DEVICE) return -5;
    *device = gps ? &gGpsDevice.common : &gFlpDevice.common;
    return 0;
}
static hw_module_methods_t gMethods = {openDevice};
static hw_module_t gGpsModule, gFlpModule;
static int getModule(const char* id, const hw_module_t** module) {
    say("  hw_get_module %s", id);
    bool gps = strcmp(id, "gps") == 0;
    if ((gps ? gGpsFailure : gFlpFailure) == NO_MODULE) return -2;
    *module = gps ? &gGpsModule : &gFlpModule;
    return 0;
}
static void setUpDriver() {
    gGpsModule.id = "gps", gGpsModule.methods = &gMethods;
    gFlpModule.id = "flp", gFlpModule.methods = &gMethods;
    gGpsDevice.get_gps_interface = gpsGet;
    gFlpDevice.get_flp_interface = flpGetIface;
}
