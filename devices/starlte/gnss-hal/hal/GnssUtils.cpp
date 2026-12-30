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

#include "GnssUtils.h"

#include <memory>

#include <utils/SystemClock.h>

namespace android {
namespace hardware {
namespace gnss {
namespace s9impl {

V1_0::GnssLocation convertToGnssLocation(const GpsLocation* legacy) {
    V1_0::GnssLocation gnssLocation = {};
    if (legacy != nullptr) {
        const auto* location = reinterpret_cast<const s9::Location*>(legacy);
        gnssLocation = {
                // All eight flags of GnssLocationFlags are used; the upper half has no meaning.
                .gnssLocationFlags = static_cast<uint16_t>(legacy->flags & 0xff),
                .latitudeDegrees = legacy->latitude,
                .longitudeDegrees = legacy->longitude,
                .altitudeMeters = legacy->altitude,
                .speedMetersPerSec = legacy->speed,
                .bearingDegrees = legacy->bearing,
                .horizontalAccuracyMeters = legacy->accuracy,
                .verticalAccuracyMeters = static_cast<float>(location->verticalAccuracyMeters),
                .speedAccuracyMetersPerSecond = static_cast<float>(location->speedAccuracyMetersPerSecond),
                .bearingAccuracyDegrees = static_cast<float>(location->bearingAccuracyDegrees),
                .timestamp = legacy->timestamp};
    }
    return gnssLocation;
}

V1_0::GnssLocation convertToGnssLocation(const s9::BatchedLocation* location) {
    V1_0::GnssLocation gnssLocation = {};
    if (location != nullptr) {
        gnssLocation = {.gnssLocationFlags = static_cast<uint16_t>(location->flags & 0xff),
                        .latitudeDegrees = location->latitude,
                        .longitudeDegrees = location->longitude,
                        .altitudeMeters = location->altitude,
                        .speedMetersPerSec = location->speed,
                        .bearingDegrees = location->bearing,
                        .horizontalAccuracyMeters = location->accuracy,
                        .verticalAccuracyMeters = location->verticalAccuracyMeters,
                        .speedAccuracyMetersPerSecond = location->speedAccuracyMetersPerSecond,
                        .bearingAccuracyDegrees = location->bearingAccuracyDegrees,
                        .timestamp = location->timestamp};
    }
    return gnssLocation;
}

V2_0::ElapsedRealtime elapsedRealtime() {
    // gps.default.so does not say when it measured. The stock library assumes 0.1 s ago, give or take 0.2 s.
    constexpr int64_t kAgeNs = 100000000, kUncertaintyNs = 200000000;
    return {.flags = V2_0::ElapsedRealtimeFlags::HAS_TIMESTAMP_NS | V2_0::ElapsedRealtimeFlags::HAS_TIME_UNCERTAINTY_NS,
            .timestampNs = static_cast<uint64_t>(elapsedRealtimeNano() - kAgeNs),
            .timeUncertaintyNs = kUncertaintyNs};
}

namespace {

struct ThreadFuncArgs {
    void (*start)(void*);
    void* arg;
};

void* threadFunc(void* arg) {
    std::unique_ptr<ThreadFuncArgs> args(static_cast<ThreadFuncArgs*>(arg));
    args->start(args->arg);
    return nullptr;
}

}  // namespace

pthread_t createThread(const char* name, void (*start)(void*), void* arg) {
    pthread_t thread = 0;
    auto args = std::make_unique<ThreadFuncArgs>(ThreadFuncArgs{start, arg});
    if (pthread_create(&thread, nullptr, threadFunc, args.get()) != 0) {
        ALOGE("pthread creation unsuccessful");
        return 0;
    }
    args.release();
    pthread_setname_np(thread, name);
    return thread;
}

}  // namespace s9impl
}  // namespace gnss
}  // namespace hardware
}  // namespace android
