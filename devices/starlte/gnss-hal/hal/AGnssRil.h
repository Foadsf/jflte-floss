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

#include <android/hardware/gnss/2.0/IAGnssRil.h>

#include "GnssUtils.h"

namespace android {
namespace hardware {
namespace gnss {
namespace s9impl {

// What the modem and the network state contribute to assisted GNSS. Also used as the 1.0 interface.
class AGnssRil : public V2_0::IAGnssRil {
  public:
    explicit AGnssRil(const AGpsRilInterface* iface) : mIface(iface) {}

    Return<void> setCallback(const sp<V1_0::IAGnssRilCallback>& callback) override;
    Return<void> setRefLocation(const V1_0::IAGnssRil::AGnssRefLocation& agnssReflocation) override;
    Return<bool> setSetId(V1_0::IAGnssRil::SetIDType type, const hidl_string& setid) override;
    Return<bool> updateNetworkState(bool connected, V1_0::IAGnssRil::NetworkType type, bool roaming) override;
    Return<bool> updateNetworkAvailability(bool available, const hidl_string& apn) override;
    Return<bool> updateNetworkState_2_0(const V2_0::IAGnssRil::NetworkAttributes& attributes) override;

  private:
    static void requestSetId(uint32_t flags);
    static void requestRefLoc(uint32_t flags);

    static Callback<V1_0::IAGnssRilCallback> sCallback;
    static AGpsRilCallbacks sCallbacks;
    const AGpsRilInterface* const mIface;
};

}  // namespace s9impl
}  // namespace gnss
}  // namespace hardware
}  // namespace android
