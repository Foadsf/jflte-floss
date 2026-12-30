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

#include "GnssBatching.h"

#include <vector>

#include "Gnss.h"  // for wakelock consolidation

namespace android {
namespace hardware {
namespace gnss {
namespace s9impl {

// Numbers 0-3 were used in earlier implementations - using 4 to be distinct to the HAL
static constexpr int kClientId = 4;
// Tech. mask of GNSS, and sensor aiding, for legacy HAL to fit with GnssBatching API
static constexpr uint32_t kSources = FLP_TECH_MASK_GNSS | FLP_TECH_MASK_SENSORS;
// Putting a cap to avoid possible memory issues.  Unlikely values this high are supported.
static constexpr int32_t kMaxLocationsPerBatch = 1000;

Callback<V1_0::IGnssBatchingCallback> GnssBatching::sCallback;
Callback<V2_0::IGnssBatchingCallback> GnssBatching::sCallback_2_0;
bool GnssBatching::sFlpSupportsBatching = false;

FlpCallbacks GnssBatching::sCallbacks = {.size = sizeof(FlpCallbacks),
                                         .location_cb = locationCb,
                                         .acquire_wakelock_cb = Gnss::acquireWakelockFused,
                                         .release_wakelock_cb = Gnss::releaseWakelockFused,
                                         .set_thread_event_cb = setThreadEventCb,
                                         .flp_capabilities_cb = flpCapabilitiesCb,
                                         .flp_status_cb = flpStatusCb};
FlpCallbacks GnssBatching::sCallbacks_2_0 = {.size = sizeof(FlpCallbacks),
                                             .location_cb = locationCb_2_0,
                                             .acquire_wakelock_cb = Gnss::acquireWakelockFused,
                                             .release_wakelock_cb = Gnss::releaseWakelockFused,
                                             .set_thread_event_cb = setThreadEventCb,
                                             .flp_capabilities_cb = flpCapabilitiesCb,
                                             .flp_status_cb = flpStatusCb};

static std::vector<V1_0::GnssLocation> convertBatch(int32_t locationsCount, FlpLocation** locations) {
    if (locationsCount > kMaxLocationsPerBatch) {
        ALOGW("%s: Unexpected high location count: %d set to %d", __func__, locationsCount, kMaxLocationsPerBatch);
        locationsCount = kMaxLocationsPerBatch;
    }
    std::vector<V1_0::GnssLocation> gnssLocations;
    for (int32_t i = 0; i < locationsCount; i++) {
        const auto* location = reinterpret_cast<const s9::BatchedLocation*>(locations[i]);
        if (location == nullptr) {
            ALOGE("%s: Null location at slot: %d of %d, skipping", __func__, i, locationsCount);
        } else if ((location->sources_used & ~kSources) != 0) {
            ALOGE("%s: Unrequested location type %d at slot: %d of %d, skipping", __func__, location->sources_used, i,
                  locationsCount);
        } else {
            gnssLocations.push_back(convertToGnssLocation(location));
        }
    }
    return gnssLocations;
}

void GnssBatching::locationCb(int32_t locationsCount, FlpLocation** locations) {
    auto callback = sCallback.get();
    if (callback == nullptr || locations == nullptr) {
        ALOGE("%s: no callback or no locations", __func__);
        return;
    }
    check(callback->gnssLocationBatchCb(convertBatch(locationsCount, locations)), __func__);
}

void GnssBatching::locationCb_2_0(int32_t locationsCount, FlpLocation** locations) {
    auto callback = sCallback_2_0.get();
    if (callback == nullptr || locations == nullptr) {
        ALOGE("%s: no callback or no locations", __func__);
        return;
    }
    std::vector<V2_0::GnssLocation> gnssLocations;
    for (const auto& location : convertBatch(locationsCount, locations)) {
        // They are older than the call, by an unknown time, so there is no elapsedRealtime.
        gnssLocations.push_back({.v1_0 = location, .elapsedRealtime = {}});
    }
    check(callback->gnssLocationBatchCb(gnssLocations), __func__);
}

// this can just return success, because threads are now set up on demand in the jni layer
int GnssBatching::setThreadEventCb(ThreadEvent /*event*/) {
    return FLP_RESULT_SUCCESS;
}

void GnssBatching::flpCapabilitiesCb(int capabilities) {
    ALOGD("%s capabilities %d", __func__, capabilities);
    // once callback is received and capabilities high enough, we know version is
    // high enough for flush()
    if (capabilities & CAPABILITY_GNSS) sFlpSupportsBatching = true;
}

void GnssBatching::flpStatusCb(int32_t status) {
    ALOGD("%s not forwarding status: %d", __func__, status);
}

// Methods from ::android::hardware::gnss::V1_0::IGnssBatching follow.
Return<bool> GnssBatching::init(const sp<V1_0::IGnssBatchingCallback>& callback) {
    sCallback.set(callback);
    return mIface->init(&sCallbacks) == 0;
}

Return<uint16_t> GnssBatching::getBatchSize() {
    return static_cast<uint16_t>(mIface->get_batch_size());
}

Return<bool> GnssBatching::start(const V1_0::IGnssBatching::Options& options) {
    if (!sFlpSupportsBatching) {
        ALOGE("%s: Flp batching interface not supported, no capabilities callback received", __func__);
        return false;
    }

    FlpBatchOptions optionsHw = {};
    // Legacy code used 9999 mW for High accuracy, and 21 mW for balanced.
    // New GNSS API just expects reasonable GNSS chipset behavior - do something efficient
    // given the interval.  This 100 mW limit should be quite sufficient (esp. given legacy code
    // implementations may not even use this value.)
    optionsHw.max_power_allocation_mW = 100;
    optionsHw.sources_to_use = kSources;
    if (options.flags & V1_0::IGnssBatching::Flag::WAKEUP_ON_FIFO_FULL) optionsHw.flags |= FLP_BATCH_WAKEUP_ON_FIFO_FULL;
    optionsHw.period_ns = options.periodNanos;
    optionsHw.smallest_displacement_meters = 0;  // Zero offset - just use time interval
    return mIface->start_batching(kClientId, &optionsHw) == FLP_RESULT_SUCCESS;
}

Return<void> GnssBatching::flush() {
    mIface->flush_batched_locations();
    return Void();
}

Return<bool> GnssBatching::stop() {
    return mIface->stop_batching(kClientId) == FLP_RESULT_SUCCESS;
}

Return<void> GnssBatching::cleanup() {
    mIface->cleanup();
    return Void();
}

// Methods from ::android::hardware::gnss::V2_0::IGnssBatching follow.
Return<bool> GnssBatching::init_2_0(const sp<V2_0::IGnssBatchingCallback>& callback) {
    sCallback_2_0.set(callback);
    return mIface->init(&sCallbacks_2_0) == 0;
}

}  // namespace s9impl
}  // namespace gnss
}  // namespace hardware
}  // namespace android
