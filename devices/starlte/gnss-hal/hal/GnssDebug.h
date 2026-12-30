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

#include <android/hardware/gnss/2.0/IGnssDebug.h>

#include "GnssUtils.h"

namespace android {
namespace hardware {
namespace gnss {
namespace s9impl {

// Also used as the 1.0 interface.
class GnssDebug : public V2_0::IGnssDebug {
  public:
    explicit GnssDebug(const GpsDebugInterface* iface) : mIface(iface) {}

    Return<void> getDebugData(V1_0::IGnssDebug::getDebugData_cb _hidl_cb) override;
    Return<void> getDebugData_2_0(getDebugData_2_0_cb _hidl_cb) override;

  private:
    // Fills everything but the constellations of 2.0.
    V1_0::IGnssDebug::DebugData readInternalState();

    const GpsDebugInterface* const mIface;
};

}  // namespace s9impl
}  // namespace gnss
}  // namespace hardware
}  // namespace android
