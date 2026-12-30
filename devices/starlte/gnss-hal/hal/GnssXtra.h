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

#include <android/hardware/gnss/1.0/IGnssXtra.h>

#include "GnssUtils.h"

namespace android {
namespace hardware {
namespace gnss {
namespace s9impl {

// Orbit predictions that the framework downloads.
class GnssXtra : public V1_0::IGnssXtra {
  public:
    explicit GnssXtra(const GpsXtraInterface* iface) : mIface(iface) {}

    Return<bool> setCallback(const sp<V1_0::IGnssXtraCallback>& callback) override;
    Return<bool> injectXtraData(const hidl_string& xtraData) override;

  private:
    static void downloadRequestCb();

    static Callback<V1_0::IGnssXtraCallback> sCallback;
    static GpsXtraCallbacks sCallbacks;
    const GpsXtraInterface* const mIface;
};

}  // namespace s9impl
}  // namespace gnss
}  // namespace hardware
}  // namespace android
