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

#include "AGnssRil.h"

namespace android {
namespace hardware {
namespace gnss {
namespace s9impl {

Callback<V1_0::IAGnssRilCallback> AGnssRil::sCallback;
AGpsRilCallbacks AGnssRil::sCallbacks = {
        .request_setid = requestSetId, .request_refloc = requestRefLoc, .create_thread_cb = createThread};

void AGnssRil::requestSetId(uint32_t flags) {
    auto callback = sCallback.get();
    if (callback == nullptr) {
        ALOGE("%s: AGNSSRil Callback Interface configured incorrectly", __func__);
        return;
    }
    check(callback->requestSetIdCb(flags), __func__);
}

void AGnssRil::requestRefLoc(uint32_t /*flags*/) {
    auto callback = sCallback.get();
    if (callback == nullptr) {
        ALOGE("%s: AGNSSRil Callback Interface configured incorrectly", __func__);
        return;
    }
    check(callback->requestRefLocCb(), __func__);
}

// Methods from ::android::hardware::gnss::V1_0::IAGnssRil follow.
Return<void> AGnssRil::setCallback(const sp<V1_0::IAGnssRilCallback>& callback) {
    sCallback.set(callback);
    mIface->init(&sCallbacks);
    return Void();
}

Return<void> AGnssRil::setRefLocation(const V1_0::IAGnssRil::AGnssRefLocation& agnssReflocation) {
    const auto& cell = agnssReflocation.cellID;
    AGpsRefLocation refLocation = {};
    refLocation.type = static_cast<uint16_t>(agnssReflocation.type);
    refLocation.u.cellID = {.type = static_cast<uint16_t>(cell.type),
                            .mcc = cell.mcc,
                            .mnc = cell.mnc,
                            .lac = cell.lac,
                            .cid = cell.cid,
                            .tac = cell.tac,
                            .pcid = cell.pcid};
    mIface->set_ref_location(&refLocation, sizeof(refLocation));
    return Void();
}

Return<bool> AGnssRil::setSetId(V1_0::IAGnssRil::SetIDType type, const hidl_string& setid) {
    mIface->set_set_id(static_cast<uint16_t>(type), setid.c_str());
    return true;
}

Return<bool> AGnssRil::updateNetworkState(bool connected, V1_0::IAGnssRil::NetworkType type, bool roaming) {
    mIface->update_network_state(connected, static_cast<int>(type), roaming, nullptr /* extra_info */);
    return true;
}

Return<bool> AGnssRil::updateNetworkAvailability(bool available, const hidl_string& apn) {
    mIface->update_network_availability(available, apn.c_str());
    return true;
}

// Methods from ::android::hardware::gnss::V2_0::IAGnssRil follow.
Return<bool> AGnssRil::updateNetworkState_2_0(const V2_0::IAGnssRil::NetworkAttributes& attributes) {
    reinterpret_cast<const s9::RilInterface*>(mIface)->update_network_state_2_0(
            attributes.networkHandle, attributes.isConnected, static_cast<uint16_t>(attributes.capabilities),
            attributes.apn.c_str());
    return true;
}

}  // namespace s9impl
}  // namespace gnss
}  // namespace hardware
}  // namespace android
