// SPDX-License-Identifier: Apache-2.0
// The invented framework of the test: callback objects that write down what they get.
#pragma once

#include <android/hardware/gnss/2.0/IGnss.h>
#include <time.h>

#include "driver.h"

using namespace android;
using namespace android::hardware;
using namespace android::hardware::gnss;
using visibility_control::V1_0::IGnssVisibilityControl;
using visibility_control::V1_0::IGnssVisibilityControlCallback;

template <class T>
static std::string str(const T& value) {
    return toString(value);
}

static sp<hidl_death_recipient> gRecipient;
static uint64_t gBefore;             // when the driver sent the data
static bool gClientBroken = false;   // every callback ends with a transport error
static bool gEmergency = false;
// The stock library leaves some fields unset when it converts the old GpsData and GpsSvStatus; they are not shown then.
static bool gOldData = false, gOldClockCounts = false, gOldSv = false;

static uint64_t now() {
    timespec t;
    clock_gettime(CLOCK_BOOTTIME, &t);
    return t.tv_sec * 1000000000ULL + t.tv_nsec;
}
// The time itself differs from run to run; whether it lies where it should does not.
static std::string when(const V2_0::ElapsedRealtime& e) {
    char s[120];
    bool good = e.timestampNs >= gBefore - 100000000 && e.timestampNs <= now() - 100000000;
    snprintf(s, sizeof(s), "elapsed flags=%x uncertainty=%llu time=%s", (unsigned)e.flags, (unsigned long long)e.timeUncertaintyNs,
             good ? "0.1 s ago" : e.timestampNs == 0 ? "0" : "wrong");
    return s;
}
static Return<void> done() {
    if (gClientBroken) return Status::fromExceptionCode(Status::EX_TRANSACTION_FAILED);
    return Void();
}

struct GnssClient : V2_0::IGnssCallback {
    const char* name;
    explicit GnssClient(const char* n) : name(n) {}
    Return<bool> linkToDeath(const sp<hidl_death_recipient>& r, uint64_t cookie) override {
        say("    %s.linkToDeath %s %llu", name, have(r.get()), (unsigned long long)cookie);
        gRecipient = r;
        return true;
    }
    Return<bool> unlinkToDeath(const sp<hidl_death_recipient>& r) override {
        say("    %s.unlinkToDeath same=%d", name, r == gRecipient);
        return true;
    }
    Return<void> gnssLocationCb(const V1_0::GnssLocation& l) override { say("    %s.location %s", name, str(l).c_str()); return done(); }
    Return<void> gnssStatusCb(GnssStatusValue s) override { say("    %s.status %u", name, (unsigned)s); return done(); }
    Return<void> gnssSvStatusCb(const GnssSvStatus& s) override {
        say("    %s.svStatus %u", name, s.numSvs);
        for (uint32_t i = 0; i < s.numSvs && i < 64; i++) {
            auto info = s.gnssSvList[i];
            if (gOldSv) info.carrierFrequencyHz = 0;
            say("     %s", str(info).c_str());
        }
        return done();
    }
    Return<void> gnssNmeaCb(int64_t t, const hidl_string& n) override {
        say("    %s.nmea %lld %zu %s", name, (long long)t, n.size(), hex(n.c_str(), n.size()).c_str());
        return done();
    }
    Return<void> gnssSetCapabilitesCb(uint32_t c) override { say("    %s.capabilities %x", name, c); return done(); }
    Return<void> gnssAcquireWakelockCb() override { say("    %s.acquireWakelock", name); return done(); }
    Return<void> gnssReleaseWakelockCb() override { say("    %s.releaseWakelock", name); return done(); }
    Return<void> gnssRequestTimeCb() override { say("    %s.requestTime", name); return done(); }
    Return<void> gnssSetSystemInfoCb(const V1_0::IGnssCallback::GnssSystemInfo& i) override {
        say("    %s.systemInfo %u", name, i.yearOfHw);
        return done();
    }
    Return<void> gnssNameCb(const hidl_string& n) override { say("    %s.name [%s]", name, n.c_str()); return done(); }
    Return<void> gnssRequestLocationCb(bool i) override { say("    %s.requestLocation %d", name, i); return done(); }
    Return<void> gnssSetCapabilitiesCb_2_0(uint32_t c) override { say("    %s.capabilities_2_0 %x", name, c); return done(); }
    Return<void> gnssLocationCb_2_0(const V2_0::GnssLocation& l) override {
        say("    %s.location_2_0 %s %s", name, str(l.v1_0).c_str(), when(l.elapsedRealtime).c_str());
        return done();
    }
    Return<void> gnssRequestLocationCb_2_0(bool i, bool e) override { say("    %s.requestLocation_2_0 %d %d", name, i, e); return done(); }
    Return<void> gnssSvStatusCb_2_0(const hidl_vec<V2_0::IGnssCallback::GnssSvInfo>& v) override {
        say("    %s.svStatus_2_0 %zu", name, v.size());
        for (size_t i = 0; i < v.size(); i++) say("     %s", str(v[i]).c_str());
        return done();
    }
};

struct AGnssClient : V1_0::IAGnssCallback {
    Return<void> agnssStatusIpV4Cb(const AGnssStatusIpV4& s) override { say("    agnss.v4 %s", str(s).c_str()); return done(); }
    Return<void> agnssStatusIpV6Cb(const AGnssStatusIpV6& s) override { say("    agnss.v6 %s", str(s).c_str()); return done(); }
};
struct AGnssClient2 : V2_0::IAGnssCallback {
    Return<void> agnssStatusCb(AGnssType t, AGnssStatusValue s) override { say("    agnss2.status %u %u", (unsigned)t, (unsigned)s); return done(); }
};
struct RilClient : V1_0::IAGnssRilCallback {
    Return<void> requestSetIdCb(uint32_t f) override { say("    ril.requestSetId %x", f); return done(); }
    Return<void> requestRefLocCb() override { say("    ril.requestRefLoc"); return done(); }
};
struct BatchingClient : V1_0::IGnssBatchingCallback {
    Return<void> gnssLocationBatchCb(const hidl_vec<V1_0::GnssLocation>& v) override {
        say("    batching.batch %zu", v.size());
        for (size_t i = 0; i < v.size() && i < 40; i++) say("     %s", str(v[i]).c_str());
        return done();
    }
};
struct BatchingClient2 : V2_0::IGnssBatchingCallback {
    Return<void> gnssLocationBatchCb(const hidl_vec<V2_0::GnssLocation>& v) override {
        say("    batching2.batch %zu", v.size());
        for (size_t i = 0; i < v.size() && i < 40; i++) say("     %s %s", str(v[i].v1_0).c_str(), when(v[i].elapsedRealtime).c_str());
        return done();
    }
};
struct GeofenceClient : V1_0::IGnssGeofenceCallback {
    Return<void> gnssGeofenceTransitionCb(int32_t id, const V1_0::GnssLocation& l, GeofenceTransition t, int64_t time) override {
        say("    geofence.transition %d %s %d %lld", id, str(l).c_str(), (int)t, (long long)time);
        return done();
    }
    Return<void> gnssGeofenceStatusCb(GeofenceAvailability s, const V1_0::GnssLocation& l) override {
        say("    geofence.status %d %s", (int)s, str(l).c_str());
        return done();
    }
    Return<void> gnssGeofenceAddCb(int32_t id, GeofenceStatus s) override { say("    geofence.add %d %d", id, (int)s); return done(); }
    Return<void> gnssGeofenceRemoveCb(int32_t id, GeofenceStatus s) override { say("    geofence.remove %d %d", id, (int)s); return done(); }
    Return<void> gnssGeofencePauseCb(int32_t id, GeofenceStatus s) override { say("    geofence.pause %d %d", id, (int)s); return done(); }
    Return<void> gnssGeofenceResumeCb(int32_t id, GeofenceStatus s) override { say("    geofence.resume %d %d", id, (int)s); return done(); }
};
struct MeasurementClient : V2_0::IGnssMeasurementCallback {
    Return<void> GnssMeasurementCb(const V1_0::IGnssMeasurementCallback::GnssData& d) override {
        auto clock = d.clock;
        if (gOldData && !gOldClockCounts) clock.hwClockDiscontinuityCount = 0;
        say("    measurement.data_1_0 %u %s", d.measurementCount, str(clock).c_str());
        for (uint32_t i = 0; i < d.measurementCount && i < 64; i++) {
            auto m = d.measurements[i];
            if (gOldData) m.carrierCycles = 0, m.agcLevelDb = 0;
            say("     %s", str(m).c_str());
        }
        return done();
    }
    Return<void> gnssMeasurementCb(const V1_1::IGnssMeasurementCallback::GnssData& d) override {
        say("    measurement.data_1_1 %zu %s", d.measurements.size(), str(d.clock).c_str());
        for (size_t i = 0; i < d.measurements.size(); i++) say("     %s", str(d.measurements[i]).c_str());
        return done();
    }
    Return<void> gnssMeasurementCb_2_0(const V2_0::IGnssMeasurementCallback::GnssData& d) override {
        say("    measurement.data_2_0 %zu %s %s", d.measurements.size(), str(d.clock).c_str(), when(d.elapsedRealtime).c_str());
        for (size_t i = 0; i < d.measurements.size(); i++) say("     %s", str(d.measurements[i]).c_str());
        return done();
    }
};
struct NavigationClient : V1_0::IGnssNavigationMessageCallback {
    Return<void> gnssNavigationMessageCb(const GnssNavigationMessage& m) override {
        say("    navigation.message svid=%d type=%x status=%x id=%d sub=%d data=%s", m.svid, (unsigned)m.type, (unsigned)m.status, m.messageId,
            m.submessageId, hex(m.data.data(), m.data.size()).c_str());
        return done();
    }
};
struct XtraClient : V1_0::IGnssXtraCallback {
    Return<void> downloadRequestCb() override { say("    xtra.download"); return done(); }
};
struct VisibilityClient : IGnssVisibilityControlCallback {
    Return<void> nfwNotifyCb(const NfwNotification& n) override { say("    visibility.notify %s", str(n).c_str()); return done(); }
    Return<bool> isInEmergencySession() override {
        say("    visibility.isInEmergencySession");
        if (gClientBroken) return Status::fromExceptionCode(Status::EX_TRANSACTION_FAILED);
        return gEmergency;
    }
};
