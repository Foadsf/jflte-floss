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

#include "GnssGeofencing.h"

namespace android {
namespace hardware {
namespace gnss {
namespace s9impl {

using V1_0::IGnssGeofenceCallback;
using GeofenceStatus = IGnssGeofenceCallback::GeofenceStatus;

Callback<IGnssGeofenceCallback> GnssGeofencing::sCallback;
GpsGeofenceCallbacks GnssGeofencing::sCallbacks = {.geofence_transition_callback = transitionCb,
                                                   .geofence_status_callback = statusCb,
                                                   .geofence_add_callback = addCb,
                                                   .geofence_remove_callback = removeCb,
                                                   .geofence_pause_callback = pauseCb,
                                                   .geofence_resume_callback = resumeCb,
                                                   .create_thread_cb = createThread};

#define CALLBACK_OR_RETURN()                                                                 \
    auto callback = sCallback.get();                                                         \
    if (callback == nullptr) {                                                               \
        ALOGE("%s: GNSS Geofence Callback Interface configured incorrectly", __func__);      \
        return;                                                                              \
    }

void GnssGeofencing::transitionCb(int32_t geofenceId, GpsLocation* location, int32_t transition, GpsUtcTime timestamp) {
    CALLBACK_OR_RETURN();
    if (location == nullptr) {
        ALOGE("%s : Invalid location from GNSS HAL", __func__);
        return;
    }
    check(callback->gnssGeofenceTransitionCb(geofenceId, convertToGnssLocation(location),
                                             static_cast<IGnssGeofenceCallback::GeofenceTransition>(transition), timestamp),
          __func__);
}

void GnssGeofencing::statusCb(int32_t status, GpsLocation* lastLocation) {
    CALLBACK_OR_RETURN();
    // Without a last location the framework gets one that is all zeros.
    check(callback->gnssGeofenceStatusCb(static_cast<IGnssGeofenceCallback::GeofenceAvailability>(status),
                                         convertToGnssLocation(lastLocation)),
          __func__);
}

void GnssGeofencing::addCb(int32_t geofenceId, int32_t status) {
    CALLBACK_OR_RETURN();
    check(callback->gnssGeofenceAddCb(geofenceId, static_cast<GeofenceStatus>(status)), __func__);
}

void GnssGeofencing::removeCb(int32_t geofenceId, int32_t status) {
    CALLBACK_OR_RETURN();
    check(callback->gnssGeofenceRemoveCb(geofenceId, static_cast<GeofenceStatus>(status)), __func__);
}

void GnssGeofencing::pauseCb(int32_t geofenceId, int32_t status) {
    CALLBACK_OR_RETURN();
    check(callback->gnssGeofencePauseCb(geofenceId, static_cast<GeofenceStatus>(status)), __func__);
}

void GnssGeofencing::resumeCb(int32_t geofenceId, int32_t status) {
    CALLBACK_OR_RETURN();
    check(callback->gnssGeofenceResumeCb(geofenceId, static_cast<GeofenceStatus>(status)), __func__);
}

// Methods from ::android::hardware::gnss::V1_0::IGnssGeofencing follow.
Return<void> GnssGeofencing::setCallback(const sp<IGnssGeofenceCallback>& callback) {
    sCallback.set(callback);
    mIface->init(&sCallbacks);
    return Void();
}

Return<void> GnssGeofencing::addGeofence(int32_t geofenceId, double latitudeDegrees, double longitudeDegrees, double radiusMeters,
                                         IGnssGeofenceCallback::GeofenceTransition lastTransition, int32_t monitorTransitions,
                                         uint32_t notificationResponsivenessMs, uint32_t unknownTimerMs) {
    mIface->add_geofence_area(geofenceId, latitudeDegrees, longitudeDegrees, radiusMeters, static_cast<int32_t>(lastTransition),
                              monitorTransitions, notificationResponsivenessMs, unknownTimerMs);
    return Void();
}

Return<void> GnssGeofencing::pauseGeofence(int32_t geofenceId) {
    mIface->pause_geofence(geofenceId);
    return Void();
}

Return<void> GnssGeofencing::resumeGeofence(int32_t geofenceId, int32_t monitorTransitions) {
    mIface->resume_geofence(geofenceId, monitorTransitions);
    return Void();
}

Return<void> GnssGeofencing::removeGeofence(int32_t geofenceId) {
    mIface->remove_geofence_area(geofenceId);
    return Void();
}

}  // namespace s9impl
}  // namespace gnss
}  // namespace hardware
}  // namespace android
