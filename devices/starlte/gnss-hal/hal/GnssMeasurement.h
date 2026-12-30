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

#include <mutex>

#include <android/hardware/gnss/2.0/IGnssMeasurement.h>

#include "GnssUtils.h"

namespace android {
namespace hardware {
namespace gnss {
namespace s9impl {

// Raw measurements. Also used as the 1.0 and the 1.1 interface; one client of any version at a time.
class GnssMeasurement : public V2_0::IGnssMeasurement {
  public:
    explicit GnssMeasurement(const GpsMeasurementInterface* iface) : mIface(iface) {}

    Return<GnssMeasurementStatus> setCallback(const sp<V1_0::IGnssMeasurementCallback>& callback) override;
    Return<void> close() override;
    Return<GnssMeasurementStatus> setCallback_1_1(const sp<V1_1::IGnssMeasurementCallback>& callback,
                                                  bool enableFullTracking) override;
    Return<GnssMeasurementStatus> setCallback_2_0(const sp<V2_0::IGnssMeasurementCallback>& callback,
                                                  bool enableFullTracking) override;

  private:
    static void gpsMeasurementCb(GpsData* data);
    static void gnssMeasurementCb(GnssData* data);
    static void gnssMeasurementCb_1_1(GnssData* data);
    static void gnssMeasurementCb_2_0(GnssData* data);

    // Stores the callback and starts gps.default.so, unless a client is there already.
    template <class T, class Init>
    GnssMeasurementStatus start(sp<T>& target, const sp<T>& callback, const char* function, Init init);

    // Held while a callback runs, so that none runs any more when close() returns. Recursive, so that a callback may call close().
    static std::recursive_mutex sMutex;
    static sp<V1_0::IGnssMeasurementCallback> sCallback;
    static sp<V1_1::IGnssMeasurementCallback> sCallback_1_1;
    static sp<V2_0::IGnssMeasurementCallback> sCallback_2_0;
    static GpsMeasurementCallbacks sCallbacks;
    static GpsMeasurementCallbacks sCallbacks_1_1;
    static GpsMeasurementCallbacks sCallbacks_2_0;
    const GpsMeasurementInterface* const mIface;
};

}  // namespace s9impl
}  // namespace gnss
}  // namespace hardware
}  // namespace android
