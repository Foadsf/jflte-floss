/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Copyright (C) 2016 The Android Open Source Project
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 *
 * Based on AOSP hardware/interfaces/gnss/1.0/default, changed for the Galaxy S9 (see NOTES.md).
 */
#define LOG_TAG "Gnss@2.0"

#include "Gnss.h"

#include <algorithm>

namespace android {
namespace hardware {
namespace gnss {
namespace s9impl {

using V1_0::GnssConstellationType;
using V1_0::IGnssCallback;

// What the framework shows as the name of the GNSS hardware. The numbers are those of gps.default.so on the S9.
static constexpr char kName[] = "Broadcom, BCM4775, GLL ver. 108.20.22 545200";

s9::Callbacks Gnss::sCallbacks = {};
Callback<V1_0::IGnssCallback> Gnss::sCallback;
Callback<V1_1::IGnssCallback> Gnss::sCallback_1_1;
Callback<V2_0::IGnssCallback> Gnss::sCallback_2_0;
std::mutex Gnss::sWakelockMutex;
bool Gnss::sWakelockHeldGnss = false;
bool Gnss::sWakelockHeldFused = false;

// Declares "callback", or returns if there is no client.
#define CALLBACK_OR_RETURN(from)                                                         \
    auto callback = (from).get();                                                        \
    if (callback == nullptr) {                                                           \
        ALOGE("%s: GNSS Callback Interface configured incorrectly", __func__);           \
        return;                                                                          \
    }

#define VALID_OR_RETURN(pointer)                                  \
    if ((pointer) == nullptr) {                                   \
        ALOGE("%s: Invalid data from GNSS HAL", __func__);        \
        return;                                                   \
    }

#define IFACE_OR_RETURN(value)                                    \
    if (mIface == nullptr) {                                      \
        ALOGE("%s: Gnss interface is unavailable", __func__);     \
        return value;                                             \
    }

Gnss::Gnss() : mDeathRecipient(new GnssHidlDeathRecipient(this)) {
    const hw_module_t* module = nullptr;
    int err = hw_get_module(GPS_HARDWARE_MODULE_ID, &module);
    if (err != 0) {
        ALOGE("hw_get_module %s failed: %d", GPS_HARDWARE_MODULE_ID, err);
        return;
    }
    hw_device_t* device = nullptr;
    err = module->methods->open(module, GPS_HARDWARE_MODULE_ID, &device);
    if (err != 0) {
        ALOGE("gnssDevice open %s failed: %d", GPS_HARDWARE_MODULE_ID, err);
        return;
    }
    auto* gnssDevice = reinterpret_cast<struct gps_device_t*>(device);
    mIface = gnssDevice->get_gps_interface(gnssDevice);
}

// ---- Callbacks from gps.default.so ----

void Gnss::resetCallbacks() {
    sCallbacks = {.base = {.size = sizeof(s9::Callbacks),
                           .location_cb = locationCb,
                           .status_cb = statusCb,
                           .sv_status_cb = gpsSvStatusCb,
                           .nmea_cb = nmeaCb,
                           .set_capabilities_cb = setCapabilitiesCb,
                           .acquire_wakelock_cb = acquireWakelockCb,
                           .release_wakelock_cb = releaseWakelockCb,
                           .create_thread_cb = createThread,
                           .request_utc_time_cb = requestUtcTimeCb,
                           .set_system_info_cb = setSystemInfoCb,
                           .gnss_sv_status_cb = gnssSvStatusCb},
                  .request_location_cb = nullptr,
                  .nfw_notify_cb = nullptr,
                  .is_in_emergency_session_cb = nullptr};
}

void Gnss::locationCb(GpsLocation* location) {
    CALLBACK_OR_RETURN(sCallback);
    VALID_OR_RETURN(location);
    check(callback->gnssLocationCb(convertToGnssLocation(location)), __func__);
}

void Gnss::locationCb_2_0(GpsLocation* location) {
    CALLBACK_OR_RETURN(sCallback_2_0);
    VALID_OR_RETURN(location);
    check(callback->gnssLocationCb_2_0({.v1_0 = convertToGnssLocation(location), .elapsedRealtime = elapsedRealtime()}), __func__);
}

void Gnss::statusCb(GpsStatus* status) {
    CALLBACK_OR_RETURN(sCallback);
    VALID_OR_RETURN(status);
    check(callback->gnssStatusCb(static_cast<IGnssCallback::GnssStatusValue>(status->status)), __func__);
}

static uint32_t clampSatellites(int count) {
    const uint32_t max = static_cast<uint32_t>(V1_0::GnssMax::SVS_COUNT);
    if (static_cast<uint32_t>(count) > max) ALOGW("Too many satellites %u. Clamps to %u.", count, max);
    return std::min(static_cast<uint32_t>(count), max);
}

static IGnssCallback::GnssSvInfo convert(const s9::SvInfo& svInfo) {
    return {.svid = svInfo.svid,
            .constellation = static_cast<GnssConstellationType>(svInfo.constellation),
            .cN0Dbhz = svInfo.c_n0_dbhz,
            .elevationDegrees = svInfo.elevation,
            .azimuthDegrees = svInfo.azimuth,
            .carrierFrequencyHz = svInfo.carrier_frequency_hz,
            .svFlag = svInfo.flags};
}

void Gnss::gnssSvStatusCb(GnssSvStatus* legacyStatus) {
    CALLBACK_OR_RETURN(sCallback);
    VALID_OR_RETURN(legacyStatus);
    auto* status = reinterpret_cast<const s9::SvStatus*>(legacyStatus);
    IGnssCallback::GnssSvStatus svStatus = {};
    svStatus.numSvs = clampSatellites(status->num_svs);
    for (size_t i = 0; i < svStatus.numSvs; i++) svStatus.gnssSvList[i] = convert(status->gnss_sv_list[i]);
    check(callback->gnssSvStatusCb(svStatus), __func__);
}

void Gnss::gnssSvStatusCb_2_0(GnssSvStatus* legacyStatus) {
    CALLBACK_OR_RETURN(sCallback_2_0);
    VALID_OR_RETURN(legacyStatus);
    auto* status = reinterpret_cast<const s9::SvStatus*>(legacyStatus);
    hidl_vec<V2_0::IGnssCallback::GnssSvInfo> svInfoList(clampSatellites(status->num_svs));
    for (size_t i = 0; i < svInfoList.size(); i++) {
        const auto& svInfo = status->gnss_sv_list[i];
        svInfoList[i] = {.v1_0 = convert(svInfo), .constellation = static_cast<V2_0::GnssConstellationType>(svInfo.constellation)};
    }
    check(callback->gnssSvStatusCb_2_0(svInfoList), __func__);
}

/*
 * This enum is used by gpsSvStatusCb() method below to convert GpsSvStatus
 * to GnssSvStatus for backward compatibility. It is only used by the default
 * implementation and is not part of the GNSS interface.
 */
enum SvidValues : uint16_t {
    GLONASS_SVID_OFFSET = 64,
    GLONASS_SVID_COUNT = 24,
    BEIDOU_SVID_OFFSET = 200,
    BEIDOU_SVID_COUNT = 35,
    SBAS_SVID_MIN = 33,
    SBAS_SVID_MAX = 64,
    SBAS_SVID_ADD = 87,
    QZSS_SVID_MIN = 193,
    QZSS_SVID_MAX = 200
};

/*
 * The following code that converts GpsSvStatus to GnssSvStatus is moved here from
 * GnssLocationProvider. GnssLocationProvider does not require it anymore since GpsSvStatus is
 * being deprecated and is no longer part of the GNSS interface.
 */
void Gnss::gpsSvStatusCb(GpsSvStatus* svInfo) {
    CALLBACK_OR_RETURN(sCallback);
    VALID_OR_RETURN(svInfo);

    IGnssCallback::GnssSvStatus svStatus = {};
    svStatus.numSvs = std::min<uint32_t>(clampSatellites(svInfo->num_svs), std::size(svInfo->sv_list));
    for (size_t i = 0; i < svStatus.numSvs; i++) {
        IGnssCallback::GnssSvInfo& info = svStatus.gnssSvList[i];
        info.svid = svInfo->sv_list[i].prn;
        if (info.svid >= 1 && info.svid <= 32) {
            info.constellation = GnssConstellationType::GPS;
        } else if (info.svid > GLONASS_SVID_OFFSET && info.svid <= GLONASS_SVID_OFFSET + GLONASS_SVID_COUNT) {
            info.constellation = GnssConstellationType::GLONASS;
            info.svid -= GLONASS_SVID_OFFSET;
        } else if (info.svid > BEIDOU_SVID_OFFSET && info.svid <= BEIDOU_SVID_OFFSET + BEIDOU_SVID_COUNT) {
            info.constellation = GnssConstellationType::BEIDOU;
            info.svid -= BEIDOU_SVID_OFFSET;
        } else if (info.svid >= SBAS_SVID_MIN && info.svid <= SBAS_SVID_MAX) {
            info.constellation = GnssConstellationType::SBAS;
            info.svid += SBAS_SVID_ADD;
        } else if (info.svid >= QZSS_SVID_MIN && info.svid <= QZSS_SVID_MAX) {
            info.constellation = GnssConstellationType::QZSS;
        } else {
            ALOGD("Unknown constellation type with Svid = %d.", info.svid);
            info.constellation = GnssConstellationType::UNKNOWN;
        }

        info.cN0Dbhz = svInfo->sv_list[i].snr;
        info.elevationDegrees = svInfo->sv_list[i].elevation;
        info.azimuthDegrees = svInfo->sv_list[i].azimuth;
        info.svFlag = static_cast<uint8_t>(IGnssCallback::GnssSvFlags::NONE);

        /*
         * Only GPS info is valid for these fields, as these masks are just 32
         * bits, by GPS prn.
         */
        if (info.constellation == GnssConstellationType::GPS) {
            uint32_t svidMask = 1u << (info.svid - 1);
            if ((svInfo->ephemeris_mask & svidMask) != 0) info.svFlag |= IGnssCallback::GnssSvFlags::HAS_EPHEMERIS_DATA;
            if ((svInfo->almanac_mask & svidMask) != 0) info.svFlag |= IGnssCallback::GnssSvFlags::HAS_ALMANAC_DATA;
            if ((svInfo->used_in_fix_mask & svidMask) != 0) info.svFlag |= IGnssCallback::GnssSvFlags::USED_IN_FIX;
        }
    }
    check(callback->gnssSvStatusCb(svStatus), __func__);
}

void Gnss::nmeaCb(GpsUtcTime timestamp, const char* nmea, int length) {
    CALLBACK_OR_RETURN(sCallback);
    hidl_string nmeaString;
    nmeaString.setToExternal(nmea, length);
    check(callback->gnssNmeaCb(timestamp, nmeaString), __func__);
}

void Gnss::setCapabilitiesCb(uint32_t capabilities) {
    CALLBACK_OR_RETURN(sCallback);
    check(callback->gnssSetCapabilitesCb(capabilities), __func__);
}

void Gnss::setCapabilitiesCb_2_0(uint32_t capabilities) {
    CALLBACK_OR_RETURN(sCallback_2_0);
    check(callback->gnssSetCapabilitiesCb_2_0(capabilities), __func__);
}

void Gnss::requestUtcTimeCb() {
    CALLBACK_OR_RETURN(sCallback);
    check(callback->gnssRequestTimeCb(), __func__);
}

void Gnss::setSystemInfoCb(const ::GnssSystemInfo* info) {
    CALLBACK_OR_RETURN(sCallback);
    VALID_OR_RETURN(info);
    check(callback->gnssSetSystemInfoCb({.yearOfHw = info->year_of_hw}), __func__);
}

void Gnss::requestLocationCb_1_1(bool independentFromGnss, bool /*isUserEmergency*/) {
    CALLBACK_OR_RETURN(sCallback_1_1);
    check(callback->gnssRequestLocationCb(independentFromGnss), __func__);
}

void Gnss::requestLocationCb_2_0(bool independentFromGnss, bool isUserEmergency) {
    CALLBACK_OR_RETURN(sCallback_2_0);
    check(callback->gnssRequestLocationCb_2_0(independentFromGnss, isUserEmergency), __func__);
}

void Gnss::acquireWakelockCb() {
    setWakelock(sWakelockHeldGnss, true);
}

void Gnss::releaseWakelockCb() {
    setWakelock(sWakelockHeldGnss, false);
}

void Gnss::acquireWakelockFused() {
    setWakelock(sWakelockHeldFused, true);
}

void Gnss::releaseWakelockFused() {
    setWakelock(sWakelockHeldFused, false);
}

void Gnss::setWakelock(bool& held, bool value) {
    // Track the state of the last request - in case the wake lock in the layer above is reference
    // counted.
    static bool sWakelockHeld = false;

    std::lock_guard<std::mutex> lock(sWakelockMutex);
    held = value;
    CALLBACK_OR_RETURN(sCallback);
    if (sWakelockHeldGnss || sWakelockHeldFused) {
        if (sWakelockHeld) return;
        sWakelockHeld = true;
        check(callback->gnssAcquireWakelockCb(), __func__);
    } else {
        // To avoid burning power, always release, even if logic got here with sWakelock false
        // which it shouldn't, unless underlying *.h implementation makes duplicate requests.
        if (!sWakelockHeld) ALOGW("%s: GNSS HAL Wakelock released, duplicate request", __func__);
        sWakelockHeld = false;
        check(callback->gnssReleaseWakelockCb(), __func__);
    }
}

// ---- The client ----

bool Gnss::setCommonCallback(const sp<V1_0::IGnssCallback>& callback) {
    IFACE_OR_RETURN(false);
    if (callback == nullptr) {
        ALOGE("%s: Null callback ignored", __func__);
        return false;
    }
    if (auto old = sCallback.get(); old != nullptr) {
        ALOGW("%s called more than once. System is likely restarted or from vts", __func__);
        old->unlinkToDeath(mDeathRecipient).isOk();  // it may be dead already
    }
    sCallback.set(callback);
    check(callback->linkToDeath(mDeathRecipient, 0 /*cookie*/), __func__);
    return mIface->init(&sCallbacks.base) == 0;
}

Return<bool> Gnss::setCallback(const sp<V1_0::IGnssCallback>& callback) {
    resetCallbacks();
    return setCommonCallback(callback);
}

Return<bool> Gnss::setCallback_1_1(const sp<V1_1::IGnssCallback>& callback) {
    if (callback == nullptr) {
        ALOGE("%s: Null callback ignored", __func__);
        return false;
    }
    sCallback_1_1.set(callback);
    resetCallbacks();
    sCallbacks.request_location_cb = requestLocationCb_1_1;
    setCommonCallback(callback);
    // As in the stock library the name is sent, and true returned, also if gps.default.so did not start.
    check(callback->gnssNameCb(kName), __func__);
    return true;
}

Return<bool> Gnss::setCallback_2_0(const sp<V2_0::IGnssCallback>& callback) {
    if (callback == nullptr) {
        ALOGE("%s: Null callback ignored", __func__);
        return false;
    }
    sCallback_2_0.set(callback);
    resetCallbacks();
    sCallbacks.base.location_cb = locationCb_2_0;
    sCallbacks.base.set_capabilities_cb = setCapabilitiesCb_2_0;
    sCallbacks.base.gnss_sv_status_cb = gnssSvStatusCb_2_0;
    sCallbacks.request_location_cb = requestLocationCb_2_0;
    sCallbacks.nfw_notify_cb = GnssVisibilityControl::nfwNotifyCb;
    sCallbacks.is_in_emergency_session_cb = GnssVisibilityControl::isInEmergencySessionCb;
    setCommonCallback(callback);
    check(callback->gnssNameCb(kName), __func__);
    return true;
}

void Gnss::GnssHidlDeathRecipient::serviceDied(uint64_t /*cookie*/, const wp<hidl::base::V1_0::IBase>& /*who*/) {
    mGnss->handleHidlDeath();
}

void Gnss::handleHidlDeath() {
    ALOGW("GNSS service noticed HIDL death. Stopping all GNSS operations.");

    // commands down to the HAL implementation
    stop();  // stop ongoing GPS tracking
    sp<GnssMeasurement> measurement;
    sp<GnssNavigationMessage> navigationMessage;
    sp<GnssBatching> batching;
    {
        std::lock_guard<std::mutex> lock(mExtensionMutex);
        measurement = mMeasurement;
        navigationMessage = mNavigationMessage;
        batching = mBatching;
    }
    if (measurement != nullptr) measurement->close();
    if (navigationMessage != nullptr) navigationMessage->close();
    if (batching != nullptr) {
        batching->stop();
        batching->cleanup();
    }
    cleanup();

    /*
     * This has died, so close it off in case (race condition) callbacks happen
     * before HAL processes above messages.
     */
    sCallback.set(nullptr);
    sCallback_1_1.set(nullptr);
    sCallback_2_0.set(nullptr);
}

// ---- Commands ----

Return<bool> Gnss::start() {
    IFACE_OR_RETURN(false);
    return mIface->start() == 0;
}

Return<bool> Gnss::stop() {
    IFACE_OR_RETURN(false);
    return mIface->stop() == 0;
}

Return<void> Gnss::cleanup() {
    IFACE_OR_RETURN(Void());
    mIface->cleanup();
    return Void();
}

Return<bool> Gnss::injectLocation(double latitudeDegrees, double longitudeDegrees, float accuracyMeters) {
    IFACE_OR_RETURN(false);
    return mIface->inject_location(latitudeDegrees, longitudeDegrees, accuracyMeters) == 0;
}

Return<bool> Gnss::injectTime(int64_t timeMs, int64_t timeReferenceMs, int32_t uncertaintyMs) {
    IFACE_OR_RETURN(false);
    return mIface->inject_time(timeMs, timeReferenceMs, uncertaintyMs) == 0;
}

Return<void> Gnss::deleteAidingData(V1_0::IGnss::GnssAidingData aidingDataFlags) {
    IFACE_OR_RETURN(Void());
    mIface->delete_aiding_data(static_cast<GpsAidingData>(aidingDataFlags));
    return Void();
}

Return<bool> Gnss::setPositionMode(V1_0::IGnss::GnssPositionMode mode, V1_0::IGnss::GnssPositionRecurrence recurrence,
                                   uint32_t minIntervalMs, uint32_t preferredAccuracyMeters, uint32_t preferredTimeMs) {
    return setPositionMode_1_1(mode, recurrence, minIntervalMs, preferredAccuracyMeters, preferredTimeMs, false /* lowPowerMode */);
}

Return<bool> Gnss::setPositionMode_1_1(V1_0::IGnss::GnssPositionMode mode, V1_0::IGnss::GnssPositionRecurrence recurrence,
                                       uint32_t minIntervalMs, uint32_t preferredAccuracyMeters, uint32_t preferredTimeMs,
                                       bool lowPowerMode) {
    IFACE_OR_RETURN(false);
    auto setMode = reinterpret_cast<s9::SetPositionMode>(mIface->set_position_mode);
    return setMode(static_cast<GpsPositionMode>(mode), static_cast<GpsPositionRecurrence>(recurrence), minIntervalMs,
                   preferredAccuracyMeters, preferredTimeMs, lowPowerMode) == 0;
}

Return<bool> Gnss::injectBestLocation(const V1_0::GnssLocation& location) {
    constexpr uint16_t kNeeded = V1_0::GnssLocationFlags::HAS_LAT_LONG | V1_0::GnssLocationFlags::HAS_HORIZONTAL_ACCURACY;
    if ((location.gnssLocationFlags & kNeeded) == kNeeded) {
        // The interface has no way to say that gps.default.so did not want it: stock returns true too.
        injectLocation(location.latitudeDegrees, location.longitudeDegrees, location.horizontalAccuracyMeters);
    }
    return true;
}

Return<bool> Gnss::injectBestLocation_2_0(const V2_0::GnssLocation& location) {
    return injectBestLocation(location.v1_0);
}

// ---- Extensions ----

const void* Gnss::getExtension(const char* name, const char* function) {
    IFACE_OR_RETURN(nullptr);
    const void* iface = mIface->get_extension(name);
    if (iface == nullptr) ALOGE("%s: %s interface is not implemented by HAL", function, name);
    return iface;
}

template <class T, class Iface, class... Args>
sp<T> Gnss::extension(sp<T>& member, const char* name, const char* function, Args... args) {
    std::lock_guard<std::mutex> lock(mExtensionMutex);
    if (member == nullptr) {
        if (auto* iface = static_cast<const Iface*>(getExtension(name, function)); iface != nullptr) member = new T(iface, args...);
    }
    return member;
}

sp<GnssBatching> Gnss::batching() {
    IFACE_OR_RETURN(nullptr);
    std::lock_guard<std::mutex> lock(mExtensionMutex);
    if (mBatching != nullptr) return mBatching;

    const hw_module_t* module = nullptr;
    int err = hw_get_module(FUSED_LOCATION_HARDWARE_MODULE_ID, &module);
    if (err != 0 || module == nullptr || module->methods == nullptr) {
        ALOGE("%s: no flp module: %d", __func__, err);
        return nullptr;
    }
    hw_device_t* device = nullptr;
    err = module->methods->open(module, FUSED_LOCATION_HARDWARE_MODULE_ID, &device);
    if (err != 0) {
        ALOGE("%s: flpDevice open failed: %d", __func__, err);
        return nullptr;
    }
    auto* flpDevice = reinterpret_cast<flp_device_t*>(device);
    auto* iface = flpDevice->get_flp_interface(flpDevice);
    if (iface == nullptr) {
        ALOGE("%s: GnssBatching interface is not implemented by HAL", __func__);
        return nullptr;
    }
    mBatching = new GnssBatching(iface);
    return mBatching;
}

sp<GnssConfiguration> Gnss::configuration(const char* function) {
    return extension<GnssConfiguration, GnssConfigurationInterface>(mConfiguration, GNSS_CONFIGURATION_INTERFACE, function, false);
}

sp<GnssConfiguration> Gnss::configuration_2_0(const char* function) {
    return extension<GnssConfiguration, GnssConfigurationInterface>(mConfiguration_2_0, GNSS_CONFIGURATION_INTERFACE, function, true);
}

Return<sp<V1_0::IAGnssRil>> Gnss::getExtensionAGnssRil() {
    return extension<AGnssRil, AGpsRilInterface>(mAGnssRil, AGPS_RIL_INTERFACE, __func__);
}

Return<sp<V2_0::IAGnssRil>> Gnss::getExtensionAGnssRil_2_0() {
    return extension<AGnssRil, AGpsRilInterface>(mAGnssRil, AGPS_RIL_INTERFACE, __func__);
}

Return<sp<V1_0::IGnssGeofencing>> Gnss::getExtensionGnssGeofencing() {
    return extension<GnssGeofencing, GpsGeofencingInterface>(mGeofencing, GPS_GEOFENCING_INTERFACE, __func__);
}

Return<sp<V1_0::IAGnss>> Gnss::getExtensionAGnss() {
    return extension<AGnss, AGpsInterface>(mAGnss, AGPS_INTERFACE, __func__);
}

Return<sp<V2_0::IAGnss>> Gnss::getExtensionAGnss_2_0() {
    return extension<AGnss_2_0, AGpsInterface>(mAGnss_2_0, AGPS_INTERFACE, __func__);
}

Return<sp<V1_0::IGnssNi>> Gnss::getExtensionGnssNi() {
    return nullptr;  // like the stock library, although gps.default.so has "gps-ni"
}

Return<sp<V1_0::IGnssMeasurement>> Gnss::getExtensionGnssMeasurement() {
    return extension<GnssMeasurement, GpsMeasurementInterface>(mMeasurement, GPS_MEASUREMENT_INTERFACE, __func__);
}

Return<sp<V1_1::IGnssMeasurement>> Gnss::getExtensionGnssMeasurement_1_1() {
    return extension<GnssMeasurement, GpsMeasurementInterface>(mMeasurement, GPS_MEASUREMENT_INTERFACE, __func__);
}

Return<sp<V2_0::IGnssMeasurement>> Gnss::getExtensionGnssMeasurement_2_0() {
    return extension<GnssMeasurement, GpsMeasurementInterface>(mMeasurement, GPS_MEASUREMENT_INTERFACE, __func__);
}

Return<sp<V1_0::IGnssNavigationMessage>> Gnss::getExtensionGnssNavigationMessage() {
    return extension<GnssNavigationMessage, GpsNavigationMessageInterface>(mNavigationMessage, GPS_NAVIGATION_MESSAGE_INTERFACE,
                                                                           __func__);
}

Return<sp<V1_0::IGnssXtra>> Gnss::getExtensionXtra() {
    return extension<GnssXtra, GpsXtraInterface>(mXtra, GPS_XTRA_INTERFACE, __func__);
}

Return<sp<V1_0::IGnssConfiguration>> Gnss::getExtensionGnssConfiguration() {
    return configuration(__func__);
}

Return<sp<V1_1::IGnssConfiguration>> Gnss::getExtensionGnssConfiguration_1_1() {
    return configuration(__func__);
}

Return<sp<V2_0::IGnssConfiguration>> Gnss::getExtensionGnssConfiguration_2_0() {
    return configuration_2_0(__func__);
}

Return<sp<V1_0::IGnssDebug>> Gnss::getExtensionGnssDebug() {
    return extension<GnssDebug, GpsDebugInterface>(mDebug, GPS_DEBUG_INTERFACE, __func__);
}

Return<sp<V2_0::IGnssDebug>> Gnss::getExtensionGnssDebug_2_0() {
    return extension<GnssDebug, GpsDebugInterface>(mDebug, GPS_DEBUG_INTERFACE, __func__);
}

Return<sp<V1_0::IGnssBatching>> Gnss::getExtensionGnssBatching() {
    return batching();
}

Return<sp<V2_0::IGnssBatching>> Gnss::getExtensionGnssBatching_2_0() {
    return batching();
}

Return<sp<measurement_corrections::V1_0::IMeasurementCorrections>> Gnss::getExtensionMeasurementCorrections() {
    return nullptr;  // gps.default.so has nothing like it
}

Return<sp<visibility_control::V1_0::IGnssVisibilityControl>> Gnss::getExtensionVisibilityControl() {
    std::lock_guard<std::mutex> lock(mExtensionMutex);
    if (mVisibilityControl == nullptr) {
        mVisibilityControl = new GnssVisibilityControl([this](const hidl_vec<hidl_string>& proxyApps) {
            auto config = configuration_2_0("enableNfwLocationAccess");
            return config != nullptr && config->setVisibilityControlApps(proxyApps);
        });
    }
    return mVisibilityControl;
}

}  // namespace s9impl
}  // namespace gnss
}  // namespace hardware
}  // namespace android

// The entry point for getService(getStub = true) and for gnss_service.
extern "C" __attribute__((visibility("default"))) android::hardware::gnss::V2_0::IGnss* HIDL_FETCH_IGnss(const char* /* name */) {
    using android::hardware::gnss::s9impl::Gnss;
    static Gnss* const sGnss = [] {
        auto* gnss = new Gnss();
        gnss->incStrong(gnss);  // it stays for as long as the process
        return gnss;
    }();
    return sGnss;
}
