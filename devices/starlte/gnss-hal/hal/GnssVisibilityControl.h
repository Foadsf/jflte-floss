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
 * Galaxy S9: written for this library, in the style of AOSP hardware/interfaces/gnss/1.0/default (see NOTES.md).
 */
#pragma once

#include <functional>

#include <android/hardware/gnss/visibility_control/1.0/IGnssVisibilityControl.h>

#include "GnssUtils.h"

namespace android {
namespace hardware {
namespace gnss {
namespace s9impl {

// Tells the framework about position requests that do not come from the phone.
class GnssVisibilityControl : public visibility_control::V1_0::IGnssVisibilityControl {
  public:
    using IGnssVisibilityControlCallback = visibility_control::V1_0::IGnssVisibilityControlCallback;
    using SetApps = std::function<bool(const hidl_vec<hidl_string>& proxyApps)>;

    explicit GnssVisibilityControl(SetApps setApps) : mSetApps(std::move(setApps)) {}

    Return<bool> enableNfwLocationAccess(const hidl_vec<hidl_string>& proxyApps) override;
    Return<bool> setCallback(const sp<IGnssVisibilityControlCallback>& callback) override;

    // These two are part of the callbacks that gps.default.so gets with its main interface.
    static void nfwNotifyCb(const s9::NfwNotification& notification);
    static bool isInEmergencySessionCb();

  private:
    static Callback<IGnssVisibilityControlCallback> sCallback;
    const SetApps mSetApps;
};

}  // namespace s9impl
}  // namespace gnss
}  // namespace hardware
}  // namespace android
