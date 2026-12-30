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

#include <string>

#include <android/hardware/gnss/2.0/IGnssConfiguration.h>

#include "GnssUtils.h"

namespace android {
namespace hardware {
namespace gnss {
namespace s9impl {

// Settings go to gps.default.so as "KEY=value" lines. Also used as the 1.0 and the 1.1 interface, by an object of its own.
class GnssConfiguration : public V2_0::IGnssConfiguration {
  public:
    GnssConfiguration(const GnssConfigurationInterface* iface, bool is_2_0) : mIface(iface), mIs_2_0(is_2_0) {}

    Return<bool> setSuplEs(bool enabled) override;
    Return<bool> setSuplVersion(uint32_t version) override;
    Return<bool> setSuplMode(uint8_t mode) override;
    Return<bool> setGpsLock(uint8_t lock) override;
    Return<bool> setLppProfile(uint8_t lppProfile) override;
    Return<bool> setGlonassPositioningProtocol(uint8_t protocol) override;
    Return<bool> setEmergencySuplPdn(bool enable) override;
    Return<bool> setBlacklist(const hidl_vec<V1_1::IGnssConfiguration::BlacklistedSource>& blacklist) override;
    Return<bool> setEsExtensionSec(uint32_t emergencyExtensionSeconds) override;

    // The apps that are told when somebody else asks for the position. Part of IGnssVisibilityControl.
    bool setVisibilityControlApps(const hidl_vec<hidl_string>& proxyApps);

  private:
    bool set(const char* key, const std::string& value);
    bool set(const char* key, uint32_t value) { return set(key, std::to_string(value)); }

    const GnssConfigurationInterface* const mIface;
    const bool mIs_2_0;
};

}  // namespace s9impl
}  // namespace gnss
}  // namespace hardware
}  // namespace android
