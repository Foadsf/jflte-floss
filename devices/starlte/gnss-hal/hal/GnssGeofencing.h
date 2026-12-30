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

#include <android/hardware/gnss/1.0/IGnssGeofencing.h>

#include "GnssUtils.h"

namespace android {
namespace hardware {
namespace gnss {
namespace s9impl {

class GnssGeofencing : public V1_0::IGnssGeofencing {
  public:
    explicit GnssGeofencing(const GpsGeofencingInterface* iface) : mIface(iface) {}

    Return<void> setCallback(const sp<V1_0::IGnssGeofenceCallback>& callback) override;
    Return<void> addGeofence(int32_t geofenceId, double latitudeDegrees, double longitudeDegrees, double radiusMeters,
                             V1_0::IGnssGeofenceCallback::GeofenceTransition lastTransition, int32_t monitorTransitions,
                             uint32_t notificationResponsivenessMs, uint32_t unknownTimerMs) override;
    Return<void> pauseGeofence(int32_t geofenceId) override;
    Return<void> resumeGeofence(int32_t geofenceId, int32_t monitorTransitions) override;
    Return<void> removeGeofence(int32_t geofenceId) override;

  private:
    static void transitionCb(int32_t geofenceId, GpsLocation* location, int32_t transition, GpsUtcTime timestamp);
    static void statusCb(int32_t status, GpsLocation* lastLocation);
    static void addCb(int32_t geofenceId, int32_t status);
    static void removeCb(int32_t geofenceId, int32_t status);
    static void pauseCb(int32_t geofenceId, int32_t status);
    static void resumeCb(int32_t geofenceId, int32_t status);

    static Callback<V1_0::IGnssGeofenceCallback> sCallback;
    static GpsGeofenceCallbacks sCallbacks;
    const GpsGeofencingInterface* const mIface;
};

}  // namespace s9impl
}  // namespace gnss
}  // namespace hardware
}  // namespace android
