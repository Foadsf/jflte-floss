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

#include "GnssDebug.h"

#include <algorithm>

namespace android {
namespace hardware {
namespace gnss {
namespace s9impl {

V1_0::IGnssDebug::DebugData GnssDebug::readInternalState() {
    V1_0::IGnssDebug::DebugData data = {};
    // Larger than the struct and of the same size as in the stock library: gps.default.so is told how much space there is.
    union {
        s9::InternalState state;
        char buffer[2048];
    } u = {};
    if (mIface->get_internal_state(u.buffer, sizeof(u.buffer) - 1) < sizeof(u.state)) return data;

    const auto& state = u.state;
    if (state.positionValid) {
        data.position = {.valid = true,
                         .latitudeDegrees = state.latitudeDegrees,
                         .longitudeDegrees = state.longitudeDegrees,
                         .altitudeMeters = state.altitudeMeters,
                         .speedMetersPerSec = state.speedMetersPerSec,
                         .bearingDegrees = state.bearingDegrees,
                         .horizontalAccuracyMeters = state.horizontalAccuracyMeters,
                         .verticalAccuracyMeters = state.verticalAccuracyMeters,
                         .speedAccuracyMetersPerSecond = state.speedAccuracyMetersPerSecond,
                         .bearingAccuracyDegrees = state.bearingAccuracyDegrees,
                         .ageSeconds = state.ageSeconds};
    }
    data.time = {.timeEstimate = state.timeEstimate,
                 .timeUncertaintyNs = state.timeUncertaintyNs,
                 .frequencyUncertaintyNsPerSec = state.frequencyUncertaintyNsPerSec};
    data.satelliteDataArray.resize(std::min<size_t>(state.satelliteCount, std::size(state.satellites)));
    for (size_t i = 0; i < data.satelliteDataArray.size(); i++) {
        const auto& satellite = state.satellites[i];
        data.satelliteDataArray[i] = {
                .svid = satellite.svid,
                .constellation = static_cast<V1_0::GnssConstellationType>(satellite.constellation),
                .ephemerisType = static_cast<V1_0::IGnssDebug::SatelliteEphemerisType>(satellite.ephemerisType),
                .ephemerisSource = static_cast<V1_0::IGnssDebug::SatelliteEphemerisSource>(satellite.ephemerisSource),
                .ephemerisHealth = static_cast<V1_0::IGnssDebug::SatelliteEphemerisHealth>(satellite.ephemerisHealth),
                .ephemerisAgeSeconds = satellite.ephemerisAgeSeconds,
                .serverPredictionIsAvailable = satellite.serverPredictionIsAvailable,
                .serverPredictionAgeSeconds = satellite.serverPredictionAgeSeconds};
    }
    if (state.text != nullptr) ALOGD("Gnss Debug Data: %s", state.text);
    return data;
}

// Methods from ::android::hardware::gnss::V1_0::IGnssDebug follow.
Return<void> GnssDebug::getDebugData(V1_0::IGnssDebug::getDebugData_cb _hidl_cb) {
    _hidl_cb(readInternalState());
    return Void();
}

// Methods from ::android::hardware::gnss::V2_0::IGnssDebug follow.
Return<void> GnssDebug::getDebugData_2_0(getDebugData_2_0_cb _hidl_cb) {
    auto data = readInternalState();
    V2_0::IGnssDebug::DebugData data_2_0 = {.position = data.position, .time = data.time, .satelliteDataArray = {}};
    data_2_0.satelliteDataArray.resize(data.satelliteDataArray.size());
    for (size_t i = 0; i < data.satelliteDataArray.size(); i++) {
        const auto& satellite = data.satelliteDataArray[i];
        data_2_0.satelliteDataArray[i] = {
                .v1_0 = satellite, .constellation = static_cast<V2_0::GnssConstellationType>(satellite.constellation)};
    }
    _hidl_cb(data_2_0);
    return Void();
}

}  // namespace s9impl
}  // namespace gnss
}  // namespace hardware
}  // namespace android
