// SPDX-License-Identifier: Apache-2.0
/*
 * Loads one build of android.hardware.gnss@2.0-impl.so on top of an invented GPS driver and writes down what arrives on both sides.
 * compare.sh runs it once with the stock library and once with the free one; the two texts have to be equal.
 *
 *   gnsstest <library> <scenario>
 *
 * The random numbers always start from the same seed. Bytes that have no known meaning are random too, so that a library that uses
 * them for something shows it. Doubles are multiples of 1/64, which the text shows exactly.
 */
#include <dlfcn.h>
#include <netinet/in.h>
#include <semaphore.h>
#include <unistd.h>

#include <vector>

#include "client.h"

extern "C" int (*fake_hw_get_module)(const char* id, const struct hw_module_t** module);

// ---- Random numbers ----

static uint64_t gSeed = 0x9e3779b97f4a7c15;
static uint64_t rnd() {
    gSeed ^= gSeed << 13;
    gSeed ^= gSeed >> 7;
    gSeed ^= gSeed << 17;
    return (gSeed * 0x2545f4914f6cdd1dULL) >> 8;
}
static int32_t rnd32() { return static_cast<int32_t>(rnd()); }
static void set(double& d) { d = static_cast<double>(static_cast<int64_t>(rnd() % 2000001) - 1000000) / 64; }
static void set(float& f) { f = static_cast<float>(static_cast<int64_t>(rnd() % 2000001) - 1000000) / 64; }
static void set(bool& b) { b = (rnd() & 1) != 0; }
template <class... T>
static void setAll(T&... values) { (set(values), ...); }
template <class T>
static void noise(T& value) {
    for (size_t i = 0; i < sizeof(T); i++) reinterpret_cast<uint8_t*>(&value)[i] = static_cast<uint8_t>(rnd());
}
static void word(char* s, size_t size) {  // a text of random length that fills at most size bytes
    size_t n = rnd() % size;
    for (size_t i = 0; i < n; i++) s[i] = static_cast<char>('!' + rnd() % 90);
    s[n] = 0;
}
static std::vector<hidl_string> words(size_t n) {
    std::vector<hidl_string> v;
    for (size_t i = 0; i < n; i++) {
        char s[60];
        word(s, sizeof(s));
        v.push_back(s);
    }
    return v;
}

// ---- Calls ----

static void show(const char* what, const Return<bool>& r) { say("%s -> %s", what, r.isOk() ? (static_cast<bool>(r) ? "true" : "false") : "error"); }
static void show(const char* what, const Return<void>& r) { say("%s -> %s", what, r.isOk() ? "ok" : "error"); }
#define CALL(...)                     \
    do {                              \
        say("%s", #__VA_ARGS__);      \
        show("", __VA_ARGS__);        \
    } while (0)

template <class T>
static sp<T> get(const char* what, Return<sp<T>> r) {
    sp<T> object = r;
    say("%s -> %s", what, have(object.get()));
    return object;
}
#define GET(method) get(#method, gnss->method())

// Runs f with every return value the driver may give.
template <class F>
static void results(F f) {
    for (int r : {0, 1, -1, 7}) {
        gResult = r;
        say("-- driver returns %d", r);
        f();
    }
    gResult = 0;
}

static s9::Location location() {
    s9::Location l;
    noise(l);
    setAll(l.base.latitude, l.base.longitude, l.base.altitude, l.base.speed, l.base.bearing, l.base.accuracy);
    setAll(l.verticalAccuracyMeters, l.speedAccuracyMetersPerSecond, l.bearingAccuracyDegrees);
    if (rnd() % 4 == 0) l.verticalAccuracyMeters = 0.1 * (rnd() % 1000);  // has to be rounded to a float
    return l;
}
static V1_0::GnssLocation hidlLocation() {
    V1_0::GnssLocation l;
    noise(l);
    setAll(l.latitudeDegrees, l.longitudeDegrees, l.altitudeMeters, l.horizontalAccuracyMeters);
    return l;
}

struct ThreadArg {
    sem_t go;
    const char* from;
};
static void threadMain(void* arg) {
    auto* a = static_cast<ThreadArg*>(arg);
    sem_wait(&a->go);  // until the library has given the thread its name
    char name[32] = "";
    pthread_getname_np(pthread_self(), name, sizeof(name));
    say("    thread of %s runs as [%s]", a->from, name[0] == 'g' && strncmp(name, "gnsstest", 8) == 0 ? "unnamed" : name);
}
static void thread(const char* from, pthread_t (*create)(const char*, void (*)(void*), void*)) {
    ThreadArg arg;
    sem_init(&arg.go, 0, 0);
    arg.from = from;
    pthread_t t = create(from, threadMain, &arg);
    sem_post(&arg.go);
    say("  create_thread %s joined=%d", from, pthread_join(t, nullptr));
}

// ---- What the driver sends ----

static void fireGps(int rounds) {
    const auto& c = *cb.gps;
    for (int i = 0; i < rounds; i++) {
        gBefore = now();
        auto l = location();
        c.base.location_cb(&l.base);
        GpsStatus status;
        noise(status);
        c.base.status_cb(&status);
        s9::SvStatus sv;
        noise(sv);
        sv.num_svs = i == 0 ? 0 : i == 1 ? 64 : static_cast<int>(rnd() % 65);
        for (auto& s : sv.gnss_sv_list) {
            setAll(s.c_n0_dbhz, s.elevation, s.azimuth, s.carrier_frequency_hz);
            if (rnd() & 1) s.constellation = rnd() % 9;
        }
        c.base.gnss_sv_status_cb(reinterpret_cast<GnssSvStatus*>(&sv));
        GpsSvStatus old;
        noise(old);
        old.num_svs = static_cast<int>(rnd() % 33);
        for (auto& s : old.sv_list) {
            s.prn = static_cast<int>(rnd() % 260) - 5;
            setAll(s.snr, s.elevation, s.azimuth);
        }
        gOldSv = true;
        c.base.sv_status_cb(&old);
        gOldSv = false;
        char nmea[100];
        word(nmea, sizeof(nmea));
        c.base.nmea_cb(static_cast<int64_t>(rnd()), nmea, static_cast<int>(strlen(nmea)));
        c.base.set_capabilities_cb(static_cast<uint32_t>(rnd()));
        c.base.request_utc_time_cb();
        ::GnssSystemInfo info;
        noise(info);
        c.base.set_system_info_cb(&info);
        bool a, b;
        setAll(a, b);
        if (c.request_location_cb != nullptr) c.request_location_cb(a, b);
    }
    say("-- wakelock");
    for (int i = 0; i < 40; i++) (rnd() & 1 ? c.base.acquire_wakelock_cb : c.base.release_wakelock_cb)();
    c.base.release_wakelock_cb();
    say("-- null pointers");
    c.base.location_cb(nullptr);
    c.base.status_cb(nullptr);
    c.base.sv_status_cb(nullptr);
    c.base.gnss_sv_status_cb(nullptr);
    c.base.set_system_info_cb(nullptr);
    thread("gps", c.base.create_thread_cb);
    thread("name-that-is-too-long-for-a-thread", c.base.create_thread_cb);
}

static void fireNfw() {
    const auto& c = *cb.gps;
    char a[40], b[40], d[40];
    for (int i = 0; i < 30; i++) {
        s9::NfwNotification n;
        noise(n);
        word(a, sizeof(a)), word(b, sizeof(b)), word(d, sizeof(d));
        n.proxyAppPackageName = a, n.otherProtocolStackName = b, n.requestorId = d;
        setAll(n.inEmergencyMode, n.isCachedLocation, gEmergency);
        c.nfw_notify_cb(n);
        say("  emergency=%d", c.is_in_emergency_session_cb());
    }
    s9::NfwNotification n = {};
    c.nfw_notify_cb(n);
}

static void fireMeasurement(int rounds) {
    for (int i = 0; i < rounds; i++) {
        s9::MeasurementData d;
        noise(d);
        d.measurement_count = i == 0 ? 0 : i == 1 ? 64 : rnd() % 65;
        for (auto& x : d.measurements) {
            auto& m = x.base;
            setAll(m.time_offset_ns, m.c_n0_dbhz, m.pseudorange_rate_mps, m.pseudorange_rate_uncertainty_mps, m.accumulated_delta_range_m);
            setAll(m.accumulated_delta_range_uncertainty_m, m.carrier_frequency_hz, m.carrier_phase, m.carrier_phase_uncertainty, m.snr_db);
            set(x.agc_level_db);
            if (rnd() % 8 != 0) x.code_type = rnd() % 16;
        }
        auto& c = d.clock;
        setAll(c.time_uncertainty_ns, c.bias_ns, c.bias_uncertainty_ns, c.drift_nsps, c.drift_uncertainty_nsps);
        gBefore = now();
        cb.measurement->gnss_measurement_callback(reinterpret_cast<GnssData*>(&d));
    }
    cb.measurement->gnss_measurement_callback(nullptr);
}
static void fireOldMeasurement(int rounds) {
    gOldData = true;
    for (int i = 0; i < rounds; i++) {
        GpsData d;
        noise(d);
        d.measurement_count = rnd() % 33;
        for (auto& m : d.measurements) {
            setAll(m.time_offset_ns, m.c_n0_dbhz, m.pseudorange_rate_mps, m.pseudorange_rate_uncertainty_mps, m.accumulated_delta_range_m);
            setAll(m.accumulated_delta_range_uncertainty_m, m.carrier_frequency_hz, m.carrier_phase, m.carrier_phase_uncertainty, m.snr_db);
        }
        auto& c = d.clock;
        c.type = i % 4;
        gOldClockCounts = c.type == GPS_CLOCK_TYPE_GPS_TIME;
        c.time_ns >>= 1, c.full_bias_ns >>= 1;
        setAll(c.time_uncertainty_ns, c.bias_ns, c.bias_uncertainty_ns, c.drift_nsps, c.drift_uncertainty_nsps);
        cb.measurement->measurement_callback(&d);
    }
    cb.measurement->measurement_callback(nullptr);
    gOldData = false;
}

static void fireAgps() {
    for (int i = 0; i < 60; i++) {
        AGpsStatus s;
        noise(s);
        s.size = i == 10 ? sizeof(s) - 8 : i == 11 ? 16 : i == 12 ? sizeof(s) + 8 : sizeof(s);
        s.addr.ss_family = i % 3 == 0 ? AF_INET : i % 3 == 1 ? AF_INET6 : AF_UNSPEC;
        cb.agps->status_cb(&s);
    }
    cb.agps->status_cb(nullptr);
    thread("agps", cb.agps->create_thread_cb);
}
static void fireRil() {
    for (int i = 0; i < 20; i++) {
        cb.ril->request_setid(static_cast<uint32_t>(rnd()));
        cb.ril->request_refloc(static_cast<uint32_t>(rnd()));
    }
    thread("ril", cb.ril->create_thread_cb);
}
static void fireFlp() {
    auto batch = [](int32_t claimed, size_t real) {
        std::vector<s9::BatchedLocation> v(real);
        std::vector<FlpLocation*> p;
        for (auto& l : v) {
            noise(l);
            setAll(l.latitude, l.longitude, l.altitude, l.speed, l.bearing, l.accuracy);
            setAll(l.verticalAccuracyMeters, l.speedAccuracyMetersPerSecond, l.bearingAccuracyDegrees);
            if (rnd() % 5 != 0) l.sources_used &= FLP_TECH_MASK_GNSS | FLP_TECH_MASK_SENSORS;
            p.push_back(rnd() % 9 == 0 ? nullptr : reinterpret_cast<FlpLocation*>(&l));
        }
        cb.flp->location_cb(claimed, p.data());
    };
    for (int i = 0; i < 20; i++) {
        size_t n = rnd() % 40 + 1;
        batch(static_cast<int32_t>(n), n);
    }
    batch(0, 1);
    batch(-3, 1);
    batch(1000, 1000);
    batch(1100, 1100);
    cb.flp->location_cb(1, nullptr);
    cb.flp->acquire_wakelock_cb();
    cb.gps->base.acquire_wakelock_cb();
    cb.flp->release_wakelock_cb();
    cb.gps->base.release_wakelock_cb();
    say("  thread_event %d %d", cb.flp->set_thread_event_cb(ASSOCIATE_JVM), cb.flp->set_thread_event_cb(DISASSOCIATE_JVM));
    cb.flp->flp_status_cb(1);
}

// ---- Scenarios ----

static void commands(const sp<V2_0::IGnss>& gnss) {
    using Mode = V1_0::IGnss::GnssPositionMode;
    using Recurrence = V1_0::IGnss::GnssPositionRecurrence;
    results([&] {
        CALL(gnss->start());
        CALL(gnss->stop());
        CALL(gnss->cleanup());
        for (int i = 0; i < 20; i++) {
            double latitude, longitude;
            float accuracy;
            bool low;
            setAll(latitude, longitude, accuracy, low);
            int64_t t1 = static_cast<int64_t>(rnd()), t2 = -static_cast<int64_t>(rnd());
            uint32_t a = rnd32(), b = rnd32(), c = rnd32();
            auto mode = static_cast<Mode>(rnd());
            auto recurrence = static_cast<Recurrence>(rnd());
            CALL(gnss->injectLocation(latitude, longitude, accuracy));
            CALL(gnss->injectTime(t1, t2, rnd32()));
            CALL(gnss->deleteAidingData(static_cast<V1_0::IGnss::GnssAidingData>(rnd())));
            CALL(gnss->setPositionMode(mode, recurrence, a, b, c));
            CALL(gnss->setPositionMode_1_1(mode, recurrence, b, c, a, low));
            auto l = hidlLocation();
            CALL(gnss->injectBestLocation(l));
            l.gnssLocationFlags |= 0x11;
            CALL(gnss->injectBestLocation(l));
            V2_0::GnssLocation l2;
            noise(l2);
            l2.v1_0 = hidlLocation();
            CALL(gnss->injectBestLocation_2_0(l2));
            l2.v1_0.gnssLocationFlags |= 0x11;
            CALL(gnss->injectBestLocation_2_0(l2));
        }
    });
}

// The two versions of IAGnss have the same calls but dataConnOpen.
template <class T, class Client, class Type, class Open>
static void agnss(const sp<T>& a, Open open) {
    CALL(a->setCallback(new Client));
    fireAgps();
    auto w = words(12);
    results([&] {
        CALL(a->dataConnClosed());
        CALL(a->dataConnFailed());
        for (const auto& s : w) {
            CALL(a->setServer(static_cast<Type>(rnd()), s, rnd32()));
            CALL(open(s));
        }
    });
    CALL(a->setCallback(nullptr));
    fireAgps();
}
static void agnss(const sp<V2_0::IGnss>& gnss, bool v2) {
    if (v2) {
        auto a = GET(getExtensionAGnss_2_0);
        agnss<V2_0::IAGnss, AGnssClient2, V2_0::IAGnssCallback::AGnssType>(
                a, [&](const hidl_string& s) { uint64_t n = rnd(); return a->dataConnOpen(n, s, static_cast<V2_0::IAGnss::ApnIpType>(rnd())); });
    } else {
        auto a = GET(getExtensionAGnss);
        agnss<V1_0::IAGnss, AGnssClient, V1_0::IAGnssCallback::AGnssType>(
                a, [&](const hidl_string& s) { return a->dataConnOpen(s, static_cast<V1_0::IAGnss::ApnIpType>(rnd())); });
    }
}

static void ril(const sp<V2_0::IGnss>& gnss, bool v2) {
    sp<V2_0::IAGnssRil> r2;
    sp<V1_0::IAGnssRil> r;
    if (v2) r = r2 = GET(getExtensionAGnssRil_2_0);
    else r = GET(getExtensionAGnssRil);
    CALL(r->setCallback(new RilClient));
    fireRil();
    for (const auto& s : words(20)) {
        V1_0::IAGnssRil::AGnssRefLocation l;
        noise(l);
        bool a, b;
        setAll(a, b);
        CALL(r->setRefLocation(l));
        CALL(r->setSetId(static_cast<V1_0::IAGnssRil::SetIDType>(rnd()), s));
        CALL(r->updateNetworkState(a, static_cast<V1_0::IAGnssRil::NetworkType>(rnd()), b));
        CALL(r->updateNetworkAvailability(b, s));
        if (!v2) continue;
        V2_0::IAGnssRil::NetworkAttributes n;
        n.networkHandle = rnd(), n.isConnected = a, n.capabilities = static_cast<uint16_t>(rnd()), n.apn = s;
        CALL(r2->updateNetworkState_2_0(n));
    }
    CALL(r->setCallback(nullptr));
    fireRil();
}

static void configuration(const sp<V1_0::IGnssConfiguration>& c) {
    for (uint32_t v : {0u, 1u, 2u, 0x10000u, 0x20000u, 255u, 0xffffffffu, static_cast<uint32_t>(rnd32())}) {
        CALL(c->setSuplEs(v & 1));
        CALL(c->setSuplVersion(v));
        CALL(c->setSuplMode(static_cast<uint8_t>(v)));
        CALL(c->setGpsLock(static_cast<uint8_t>(v)));
        CALL(c->setLppProfile(static_cast<uint8_t>(v)));
        CALL(c->setGlonassPositioningProtocol(static_cast<uint8_t>(v)));
        CALL(c->setEmergencySuplPdn(v & 1));
    }
}
static void blacklist(const sp<V1_1::IGnssConfiguration>& c) {
    for (size_t n = 0; n < 12; n++) {
        hidl_vec<V1_1::IGnssConfiguration::BlacklistedSource> v(n);
        for (size_t i = 0; i < n; i++) {
            v[i].constellation = static_cast<V1_0::GnssConstellationType>(n == 11 ? rnd() % 256 : (i + n) % 8);
            v[i].svid = static_cast<int16_t>(rnd());
        }
        CALL(c->setBlacklist(v));
    }
}

static void debug(const sp<V2_0::IGnss>& gnss, bool v2) {
    sp<V2_0::IGnssDebug> d2;
    sp<V1_0::IGnssDebug> d;
    if (v2) d = d2 = GET(getExtensionGnssDebug_2_0);
    else d = GET(getExtensionGnssDebug);
    for (int i = 0; i < 24; i++) {
        auto& s = gState;
        noise(s);
        s.positionValid = i % 3 != 0;
        setAll(s.latitudeDegrees, s.longitudeDegrees, s.altitudeMeters, s.speedMetersPerSec, s.bearingDegrees, s.horizontalAccuracyMeters);
        setAll(s.verticalAccuracyMeters, s.speedAccuracyMetersPerSecond, s.bearingAccuracyDegrees, s.ageSeconds, s.timeUncertaintyNs);
        set(s.frequencyUncertaintyNsPerSec);
        s.satelliteCount = i == 0 ? 0 : i == 1 ? 64 : rnd() % 65;
        for (auto& e : s.satellites) setAll(e.ephemerisAgeSeconds, e.serverPredictionIsAvailable, e.serverPredictionAgeSeconds);
        s.text = i & 1 ? "text" : nullptr;
        gStateSize = i == 5 ? 0 : i == 6 ? sizeof(s) - 1 : i == 7 ? 2047 : sizeof(s);
        d->getDebugData([](const V1_0::IGnssDebug::DebugData& data) { say("    debug.data %s", str(data).c_str()); });
        if (v2) d2->getDebugData_2_0([](const V2_0::IGnssDebug::DebugData& data) { say("    debug.data_2_0 %s", str(data).c_str()); });
    }
}

static void batching(const sp<V2_0::IGnss>& gnss, bool v2) {
    for (Failure f : {NO_MODULE, NO_DEVICE, NO_IFACE}) {
        gFlpFailure = f;
        if (v2) GET(getExtensionGnssBatching_2_0);
        else GET(getExtensionGnssBatching);
    }
    gFlpFailure = NONE;
    sp<V2_0::IGnssBatching> b2;
    sp<V1_0::IGnssBatching> b;
    if (v2) b = b2 = GET(getExtensionGnssBatching_2_0);
    else b = GET(getExtensionGnssBatching);
    auto init = [&](bool null) {
        if (v2) CALL(b2->init_2_0(null ? nullptr : new BatchingClient2));
        else CALL(b->init(null ? nullptr : new BatchingClient));
    };
    auto commands = [&] {
        for (int i = 0; i < 4; i++) {
            V1_0::IGnssBatching::Options o;
            noise(o);
            CALL(b->start(o));
        }
        CALL(b->stop());
        CALL(b->flush());
        uint16_t size = b->getBatchSize();
        say("getBatchSize -> %u", size);
        CALL(b->cleanup());
    };
    gCapabilityOnInit = false;
    results([&] { init(false); });
    commands();
    cb.flp->flp_capabilities_cb(static_cast<int>(rnd() & ~1u));
    commands();
    gCapabilityOnInit = true;
    results([&] { init(false); commands(); });
    fireFlp();
    init(true);
    fireFlp();
}

static void geofencing(const sp<V2_0::IGnss>& gnss) {
    auto g = GET(getExtensionGnssGeofencing);
    auto fire = [] {
        const auto& c = *cb.geofence;
        for (int i = 0; i < 20; i++) {
            auto l = location();
            int32_t id = rnd32(), value = rnd32();
            c.geofence_transition_callback(id, &l.base, value, static_cast<int64_t>(rnd()));
            c.geofence_status_callback(value, &l.base);
            c.geofence_add_callback(id, value);
            c.geofence_remove_callback(id + 1, value - 1);
            c.geofence_pause_callback(id + 2, value - 2);
            c.geofence_resume_callback(id + 3, value - 3);
        }
        c.geofence_transition_callback(1, nullptr, 2, 3);
        c.geofence_status_callback(2, nullptr);
        thread("geofence", c.create_thread_cb);
    };
    CALL(g->setCallback(new GeofenceClient));
    fire();
    for (int i = 0; i < 20; i++) {
        double latitude, longitude, radius;
        setAll(latitude, longitude, radius);
        int32_t a = rnd32(), b = rnd32(), c = rnd32(), d = rnd32(), e = rnd32();
        CALL(g->addGeofence(a, latitude, longitude, radius, static_cast<V1_0::IGnssGeofenceCallback::GeofenceTransition>(b), c, d, e));
        CALL(g->pauseGeofence(b));
        CALL(g->resumeGeofence(c, d));
        CALL(g->removeGeofence(e));
    }
    CALL(g->setCallback(nullptr));
    fire();
}

static void navigation(const sp<V2_0::IGnss>& gnss) {
    auto n = GET(getExtensionGnssNavigationMessage);
    auto fire = [] {
        for (int i = 0; i < 0x90; i++) {
            ::GnssNavigationMessage m;
            noise(m);
            // Every type that hardware/gps.h or the interface knows, and others.
            if (i < 0x80) m.type = static_cast<int16_t>((i >> 4) << 8 | (i & 15));
            uint8_t data[50];
            noise(data);
            m.data_length = rnd() % sizeof(data);
            m.data = data;
            cb.navigation->gnss_navigation_message_callback(&m);
        }
        cb.navigation->gnss_navigation_message_callback(nullptr);
    };
    auto init = [&](const sp<NavigationClient>& client) {
        auto r = n->setCallback(client);
        say("setCallback -> %d", static_cast<int>(static_cast<V1_0::IGnssNavigationMessage::GnssNavigationMessageStatus>(r)));
    };
    results([&] { init(new NavigationClient); });
    fire();
    CALL(n->close());
    init(nullptr);
    fire();
}

static void xtra(const sp<V2_0::IGnss>& gnss) {
    auto x = GET(getExtensionXtra);
    results([&] {
        CALL(x->setCallback(new XtraClient));
        for (const auto& s : words(5)) CALL(x->injectXtraData(s));
        CALL(x->injectXtraData(hidl_string("a\0b\0", 4)));
        CALL(x->injectXtraData(""));
    });
    cb.xtra->download_request_cb();
    thread("xtra", cb.xtra->create_thread_cb);
    CALL(x->setCallback(nullptr));
    cb.xtra->download_request_cb();
}

static int status(const Return<V1_0::IGnssMeasurement::GnssMeasurementStatus>& r) {
    return static_cast<int>(static_cast<V1_0::IGnssMeasurement::GnssMeasurementStatus>(r));
}

static void measurement(const sp<V2_0::IGnss>& gnss, int version) {
    sp<V2_0::IGnssMeasurement> m2;
    sp<V1_1::IGnssMeasurement> m1;
    sp<V1_0::IGnssMeasurement> m;
    if (version == 20) m = m1 = m2 = GET(getExtensionGnssMeasurement_2_0);
    else if (version == 11) m = m1 = GET(getExtensionGnssMeasurement_1_1);
    else m = GET(getExtensionGnssMeasurement);
    CALL(m->close());
    auto setCallback = [&](int v, bool full) {
        sp<MeasurementClient> client = new MeasurementClient;
        int s = v == 20 ? status(m2->setCallback_2_0(client, full)) : v == 11 ? status(m1->setCallback_1_1(client, full)) : status(m->setCallback(client));
        say("setCallback %d full=%d -> %d", v, full, s);
    };
    // A client of a newer interface may use the older calls of it too.
    for (int v : {10, 11, 20}) {
        if (v > version) break;
        for (bool full : {false, true}) {
            setCallback(v, full);
            setCallback(v, !full);  // there is one already
            fireMeasurement(10);
            if (v == 10) fireOldMeasurement(12);
            CALL(m->close());
            fireMeasurement(1);
            CALL(m->close());
        }
        results([&] { setCallback(v, false); CALL(m->close()); });
    }
    setCallback(version, true);
    gClientBroken = true;
    fireMeasurement(2);
    gClientBroken = false;
    CALL(m->close());
}

static void setClient(const sp<V2_0::IGnss>& gnss, int version, const sp<GnssClient>& client) {
    if (version == 20) CALL(gnss->setCallback_2_0(client));
    else if (version == 11) CALL(gnss->setCallback_1_1(client));
    else CALL(gnss->setCallback(client));
}

static void all(const sp<V2_0::IGnss>& gnss, int version) {
    sp<GnssClient> client = new GnssClient("client"), other = new GnssClient("other");
    const bool v2 = version == 20;
    setClient(gnss, version, nullptr);
    results([&] { setClient(gnss, version, client); });
    fireGps(20);
    setClient(gnss, version, other);
    fireGps(3);
    setClient(gnss, version, nullptr);
    fireGps(1);
    gClientBroken = true;
    fireGps(2);
    setClient(gnss, version, client);
    gClientBroken = false;

    commands(gnss);
    agnss(gnss, v2);
    ril(gnss, v2);
    if (v2) {
        auto c = GET(getExtensionGnssConfiguration_2_0);
        configuration(c);
        blacklist(c);
    } else if (version == 11) {
        auto c = GET(getExtensionGnssConfiguration_1_1);
        configuration(c);
        blacklist(c);
    } else {
        configuration(GET(getExtensionGnssConfiguration));
    }
    debug(gnss, v2);
    measurement(gnss, version);
    geofencing(gnss);
    navigation(gnss);
    GET(getExtensionGnssNi);
    xtra(gnss);
    batching(gnss, v2);
    if (v2) {
        GET(getExtensionMeasurementCorrections);
        fireNfw();
        auto v = GET(getExtensionVisibilityControl);
        fireNfw();
        CALL(v->setCallback(new VisibilityClient));
        fireNfw();
        for (size_t n = 0; n < 6; n++) CALL(v->enableNfwLocationAccess(words(n)));
        CALL(v->setCallback(nullptr));
        fireNfw();
    }
    say("-- back to 1.0");
    setClient(gnss, 10, other);
    fireGps(2);
    say("same object: %d %d", GET(getExtensionXtra) == GET(getExtensionXtra), GET(getExtensionAGnss_2_0) == GET(getExtensionAGnss_2_0));
    for (const auto& name : gAsked) say("extension asked for: %s", name.c_str());
}

static void nothing(const sp<V2_0::IGnss>& gnss) {
    setClient(gnss, 10, new GnssClient("c10"));
    setClient(gnss, 11, new GnssClient("c11"));
    setClient(gnss, 20, new GnssClient("c20"));
    commands(gnss);
    for (int i = 0; i < 2; i++) {
        GET(getExtensionAGnssRil), GET(getExtensionGnssGeofencing), GET(getExtensionAGnss), GET(getExtensionGnssNi);
        GET(getExtensionGnssMeasurement), GET(getExtensionGnssNavigationMessage), GET(getExtensionXtra), GET(getExtensionGnssConfiguration);
        GET(getExtensionGnssDebug), GET(getExtensionGnssConfiguration_1_1), GET(getExtensionGnssMeasurement_1_1);
        GET(getExtensionGnssConfiguration_2_0), GET(getExtensionGnssDebug_2_0), GET(getExtensionAGnss_2_0), GET(getExtensionAGnssRil_2_0);
        GET(getExtensionGnssMeasurement_2_0), GET(getExtensionMeasurementCorrections);
    }
    if (gGpsFailure != NONE) GET(getExtensionGnssBatching), GET(getExtensionGnssBatching_2_0);
    auto v = GET(getExtensionVisibilityControl);
    CALL(v->enableNfwLocationAccess(words(2)));
    CALL(v->setCallback(new VisibilityClient));
    for (const auto& name : gAsked) say("extension asked for: %s", name.c_str());
}

static void death(const sp<V2_0::IGnss>& gnss, int version) {
    sp<GnssClient> client = new GnssClient("client");
    setClient(gnss, version, client);
    say("-- dies without extensions");
    gRecipient->serviceDied(0, client);
    cb.gps->base.status_cb(nullptr);
    setClient(gnss, version, client);
    auto n = GET(getExtensionGnssNavigationMessage);
    auto b = GET(getExtensionGnssBatching);
    auto m = GET(getExtensionGnssMeasurement);
    say("setCallback -> %d", status(m->setCallback(new MeasurementClient)));
    fireMeasurement(1);
    say("-- dies");
    gRecipient->serviceDied(0, client);
    fireMeasurement(1);
    if (version != 20) fireGps(1);
    say("-- comes back");
    setClient(gnss, version, client);
    fireGps(1);
    say("setCallback -> %d", status(m->setCallback(new MeasurementClient)));
    fireMeasurement(1);
}

// What is different on purpose, see NOTES.md.
static void intended(const sp<V2_0::IGnss>& gnss) {
    sp<GnssClient> client = new GnssClient("client");
    setClient(gnss, 20, client);
    say("== 1: EMERGENCY_EXTENSION_SEC");
    auto c = GET(getExtensionGnssConfiguration_2_0);
    for (uint32_t v : {0u, 65u, 300u}) CALL(c->setEsExtensionSec(v));
    say("== 2: the client dies during measurements of version 2.0");
    auto m = GET(getExtensionGnssMeasurement_2_0);
    say("setCallback_2_0 -> %d", status(m->setCallback_2_0(new MeasurementClient, true)));
    gRecipient->serviceDied(0, client);
    say("setCallback_2_0 -> %d", status(m->setCallback_2_0(new MeasurementClient, true)));
    CALL(m->close());
    say("== 3: the driver sends a location after that");
    gBefore = now();
    auto l = location();
    cb.gps->base.location_cb(&l.base);
    say("== 4: no callback for measurements");
    say("setCallback_2_0 -> %d", status(m->setCallback_2_0(nullptr, false)));
    CALL(m->close());
    say("setCallback_2_0 -> %d", status(m->setCallback_2_0(new MeasurementClient, false)));
}

// The client is gone when the driver asks it something. The stock library ends the process.
static void robust(const sp<V2_0::IGnss>& gnss) {
    setClient(gnss, 20, new GnssClient("client"));
    CALL(GET(getExtensionVisibilityControl)->setCallback(new VisibilityClient));
    gClientBroken = true;
    say("  emergency=%d", cb.gps->is_in_emergency_session_cb());
    say("survived");
}

int main(int argc, char** argv) {
    if (argc != 3) return 2;
    std::string scenario = argv[2];
    setvbuf(stdout, nullptr, _IOLBF, 0);  // so that nothing is missing after a crash
    fake_hw_get_module = getModule;
    setUpDriver();
    if (scenario == "nomodule") gGpsFailure = NO_MODULE;
    if (scenario == "nodevice") gGpsFailure = NO_DEVICE;
    if (scenario == "noiface") gGpsFailure = NO_IFACE;
    if (scenario == "noextensions") gHasExtensions = false;

    void* library = dlopen(argv[1], RTLD_NOW);
    if (library == nullptr) {
        fprintf(stderr, "%s\n", dlerror());
        return 2;
    }
    auto fetch = reinterpret_cast<V2_0::IGnss* (*)(const char*)>(dlsym(library, "HIDL_FETCH_IGnss"));
    if (fetch == nullptr) return 2;
    sp<V2_0::IGnss> gnss = fetch("default");
    say("again the same object: %d %d", fetch("default") == gnss.get(), fetch(nullptr) == gnss.get());

    if (scenario == "1.0") all(gnss, 10);
    else if (scenario == "1.1") all(gnss, 11);
    else if (scenario == "2.0") all(gnss, 20);
    else if (gGpsFailure != NONE || !gHasExtensions) nothing(gnss);
    else if (scenario == "death1.0") death(gnss, 10);
    else if (scenario == "death2.0") death(gnss, 20);
    else if (scenario == "intended") intended(gnss);
    else if (scenario == "robust") robust(gnss);
    else return 2;
    say("end after %d lines", gLines);
    fflush(stdout);
    _exit(0);  // not the destructors of a library that is made to stay
}
