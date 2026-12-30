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

#include <android/hardware/gnss/2.0/IGnssBatching.h>

#include "GnssUtils.h"

namespace android {
namespace hardware {
namespace gnss {
namespace s9impl {

// Also used as the 1.0 interface. The S9 has no "flp" module, so the framework never gets this object there.
class GnssBatching : public V2_0::IGnssBatching {
  public:
    explicit GnssBatching(const FlpLocationInterface* iface) : mIface(iface) {}

    Return<bool> init(const sp<V1_0::IGnssBatchingCallback>& callback) override;
    Return<uint16_t> getBatchSize() override;
    Return<bool> start(const V1_0::IGnssBatching::Options& options) override;
    Return<void> flush() override;
    Return<bool> stop() override;
    Return<void> cleanup() override;
    Return<bool> init_2_0(const sp<V2_0::IGnssBatchingCallback>& callback) override;

  private:
    static void locationCb(int32_t locationsCount, FlpLocation** locations);
    static void locationCb_2_0(int32_t locationsCount, FlpLocation** locations);
    static int setThreadEventCb(ThreadEvent event);
    static void flpCapabilitiesCb(int capabilities);
    static void flpStatusCb(int32_t status);

    static Callback<V1_0::IGnssBatchingCallback> sCallback;
    static Callback<V2_0::IGnssBatchingCallback> sCallback_2_0;
    static FlpCallbacks sCallbacks;
    static FlpCallbacks sCallbacks_2_0;
    static bool sFlpSupportsBatching;
    const FlpLocationInterface* const mIface;
};

}  // namespace s9impl
}  // namespace gnss
}  // namespace hardware
}  // namespace android
