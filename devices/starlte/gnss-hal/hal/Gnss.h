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
#pragma once

#include <mutex>

#include <android/hardware/gnss/2.0/IGnss.h>

#include "AGnss.h"
#include "AGnssRil.h"
#include "GnssBatching.h"
#include "GnssConfiguration.h"
#include "GnssDebug.h"
#include "GnssGeofencing.h"
#include "GnssMeasurement.h"
#include "GnssNavigationMessage.h"
#include "GnssUtils.h"
#include "GnssVisibilityControl.h"
#include "GnssXtra.h"

namespace android {
namespace hardware {
namespace gnss {
namespace s9impl {

/*
 * IGnss on top of the C interface of gps.default.so. There is one object of this class; the C callbacks have no
 * argument that could tell objects apart. Every client uses it, whether it wants version 1.0, 1.1 or 2.0.
 */
class Gnss : public V2_0::IGnss {
  public:
    Gnss();

    // Methods from ::android::hardware::gnss::V1_0::IGnss follow.
    Return<bool> setCallback(const sp<V1_0::IGnssCallback>& callback) override;
    Return<bool> start() override;
    Return<bool> stop() override;
    Return<void> cleanup() override;
    Return<bool> injectLocation(double latitudeDegrees, double longitudeDegrees, float accuracyMeters) override;
    Return<bool> injectTime(int64_t timeMs, int64_t timeReferenceMs, int32_t uncertaintyMs) override;
    Return<void> deleteAidingData(V1_0::IGnss::GnssAidingData aidingDataFlags) override;
    Return<bool> setPositionMode(V1_0::IGnss::GnssPositionMode mode, V1_0::IGnss::GnssPositionRecurrence recurrence,
                                 uint32_t minIntervalMs, uint32_t preferredAccuracyMeters, uint32_t preferredTimeMs) override;
    Return<sp<V1_0::IAGnssRil>> getExtensionAGnssRil() override;
    Return<sp<V1_0::IGnssGeofencing>> getExtensionGnssGeofencing() override;
    Return<sp<V1_0::IAGnss>> getExtensionAGnss() override;
    Return<sp<V1_0::IGnssNi>> getExtensionGnssNi() override;
    Return<sp<V1_0::IGnssMeasurement>> getExtensionGnssMeasurement() override;
    Return<sp<V1_0::IGnssNavigationMessage>> getExtensionGnssNavigationMessage() override;
    Return<sp<V1_0::IGnssXtra>> getExtensionXtra() override;
    Return<sp<V1_0::IGnssConfiguration>> getExtensionGnssConfiguration() override;
    Return<sp<V1_0::IGnssDebug>> getExtensionGnssDebug() override;
    Return<sp<V1_0::IGnssBatching>> getExtensionGnssBatching() override;

    // Methods from ::android::hardware::gnss::V1_1::IGnss follow.
    Return<bool> setCallback_1_1(const sp<V1_1::IGnssCallback>& callback) override;
    Return<bool> setPositionMode_1_1(V1_0::IGnss::GnssPositionMode mode, V1_0::IGnss::GnssPositionRecurrence recurrence,
                                     uint32_t minIntervalMs, uint32_t preferredAccuracyMeters, uint32_t preferredTimeMs,
                                     bool lowPowerMode) override;
    Return<sp<V1_1::IGnssConfiguration>> getExtensionGnssConfiguration_1_1() override;
    Return<sp<V1_1::IGnssMeasurement>> getExtensionGnssMeasurement_1_1() override;
    Return<bool> injectBestLocation(const V1_0::GnssLocation& location) override;

    // Methods from ::android::hardware::gnss::V2_0::IGnss follow.
    Return<bool> setCallback_2_0(const sp<V2_0::IGnssCallback>& callback) override;
    Return<sp<V2_0::IGnssConfiguration>> getExtensionGnssConfiguration_2_0() override;
    Return<sp<V2_0::IGnssDebug>> getExtensionGnssDebug_2_0() override;
    Return<sp<V2_0::IAGnss>> getExtensionAGnss_2_0() override;
    Return<sp<V2_0::IAGnssRil>> getExtensionAGnssRil_2_0() override;
    Return<sp<V2_0::IGnssMeasurement>> getExtensionGnssMeasurement_2_0() override;
    Return<sp<measurement_corrections::V1_0::IMeasurementCorrections>> getExtensionMeasurementCorrections() override;
    Return<sp<visibility_control::V1_0::IGnssVisibilityControl>> getExtensionVisibilityControl() override;
    Return<sp<V2_0::IGnssBatching>> getExtensionGnssBatching_2_0() override;
    Return<bool> injectBestLocation_2_0(const V2_0::GnssLocation& location) override;

    // For GnssBatching: both share one wakelock of the framework.
    static void acquireWakelockFused();
    static void releaseWakelockFused();

  private:
    /*
     * For handling system-server death while GNSS service lives on.
     */
    struct GnssHidlDeathRecipient : hidl_death_recipient {
        explicit GnssHidlDeathRecipient(Gnss* gnss) : mGnss(gnss) {}
        void serviceDied(uint64_t cookie, const wp<hidl::base::V1_0::IBase>& who) override;
        Gnss* const mGnss;  // never deleted
    };
    void handleHidlDeath();

    // The interface of gps.default.so with this name, or null.
    const void* getExtension(const char* name, const char* function);
    // Returns the object in member; makes it first if gps.default.so has the interface.
    template <class T, class Iface, class... Args>
    sp<T> extension(sp<T>& member, const char* name, const char* function, Args... args);
    sp<GnssBatching> batching();
    sp<GnssConfiguration> configuration(const char* function);
    sp<GnssConfiguration> configuration_2_0(const char* function);

    // The part that the three versions of setCallback() have in common.
    bool setCommonCallback(const sp<V1_0::IGnssCallback>& callback);
    // Fills the table of C callbacks with the functions of version 1.0.
    static void resetCallbacks();

    static void locationCb(GpsLocation* location);
    static void statusCb(GpsStatus* status);
    static void gpsSvStatusCb(GpsSvStatus* status);
    static void nmeaCb(GpsUtcTime timestamp, const char* nmea, int length);
    static void setCapabilitiesCb(uint32_t capabilities);
    static void acquireWakelockCb();
    static void releaseWakelockCb();
    static void requestUtcTimeCb();
    static void setSystemInfoCb(const ::GnssSystemInfo* info);
    static void gnssSvStatusCb(GnssSvStatus* status);
    static void requestLocationCb_1_1(bool independentFromGnss, bool isUserEmergency);
    static void locationCb_2_0(GpsLocation* location);
    static void setCapabilitiesCb_2_0(uint32_t capabilities);
    static void gnssSvStatusCb_2_0(GnssSvStatus* status);
    static void requestLocationCb_2_0(bool independentFromGnss, bool isUserEmergency);

    static void setWakelock(bool& held, bool value);

    static s9::Callbacks sCallbacks;
    // sCallback is always set when a client is there, the others in addition if it uses that version.
    static Callback<V1_0::IGnssCallback> sCallback;
    static Callback<V1_1::IGnssCallback> sCallback_1_1;
    static Callback<V2_0::IGnssCallback> sCallback_2_0;
    static std::mutex sWakelockMutex;
    static bool sWakelockHeldGnss;
    static bool sWakelockHeldFused;

    const GpsInterface* mIface = nullptr;
    const sp<GnssHidlDeathRecipient> mDeathRecipient;

    std::mutex mExtensionMutex;
    sp<AGnss> mAGnss;
    sp<AGnss_2_0> mAGnss_2_0;
    sp<AGnssRil> mAGnssRil;
    sp<GnssBatching> mBatching;
    sp<GnssConfiguration> mConfiguration;
    sp<GnssConfiguration> mConfiguration_2_0;
    sp<GnssDebug> mDebug;
    sp<GnssGeofencing> mGeofencing;
    sp<GnssMeasurement> mMeasurement;
    sp<GnssNavigationMessage> mNavigationMessage;
    sp<GnssVisibilityControl> mVisibilityControl;
    sp<GnssXtra> mXtra;
};

}  // namespace s9impl
}  // namespace gnss
}  // namespace hardware
}  // namespace android
