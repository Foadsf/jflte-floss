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

#include <android/hardware/gnss/1.0/IAGnss.h>
#include <android/hardware/gnss/2.0/IAGnss.h>

#include "GnssUtils.h"

namespace android {
namespace hardware {
namespace gnss {
namespace s9impl {

// Assisted GNSS: tells the framework when a data connection to a SUPL server is needed, and gps.default.so when there is one.
// The 1.0 and the 2.0 interface are not related to each other. Each has its own callback.
class AGnss : public V1_0::IAGnss {
  public:
    explicit AGnss(const AGpsInterface* iface) : mIface(iface) {}

    Return<void> setCallback(const sp<V1_0::IAGnssCallback>& callback) override;
    Return<bool> dataConnClosed() override;
    Return<bool> dataConnFailed() override;
    Return<bool> dataConnOpen(const hidl_string& apn, V1_0::IAGnss::ApnIpType apnIpType) override;
    Return<bool> setServer(V1_0::IAGnssCallback::AGnssType type, const hidl_string& hostname, int32_t port) override;

  private:
    static void statusCb(AGpsStatus* status);

    static Callback<V1_0::IAGnssCallback> sCallback;
    static AGpsCallbacks sCallbacks;
    const AGpsInterface* const mIface;
};

class AGnss_2_0 : public V2_0::IAGnss {
  public:
    explicit AGnss_2_0(const AGpsInterface* iface) : mIface(iface) {}

    Return<void> setCallback(const sp<V2_0::IAGnssCallback>& callback) override;
    Return<bool> dataConnClosed() override;
    Return<bool> dataConnFailed() override;
    Return<bool> dataConnOpen(uint64_t networkHandle, const hidl_string& apn, V2_0::IAGnss::ApnIpType apnIpType) override;
    Return<bool> setServer(V2_0::IAGnssCallback::AGnssType type, const hidl_string& hostname, int32_t port) override;

  private:
    static void statusCb(AGpsStatus* status);

    static Callback<V2_0::IAGnssCallback> sCallback;
    static AGpsCallbacks sCallbacks;
    const AGpsInterface* const mIface;
};

}  // namespace s9impl
}  // namespace gnss
}  // namespace hardware
}  // namespace android
