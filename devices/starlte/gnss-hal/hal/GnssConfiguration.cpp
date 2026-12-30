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

#include "GnssConfiguration.h"

namespace android {
namespace hardware {
namespace gnss {
namespace s9impl {

bool GnssConfiguration::set(const char* key, const std::string& value) {
    std::string config = std::string(key) + "=" + value + "\n";
    mIface->configuration_update(config.c_str(), config.size());
    return true;
}

// Methods from ::android::hardware::gnss::V1_0::IGnssConfiguration follow.
Return<bool> GnssConfiguration::setSuplEs(bool enabled) {
    if (mIs_2_0) return false;  // deprecated in 2.0: the framework decides itself
    return set("SUPL_ES", enabled);
}

Return<bool> GnssConfiguration::setSuplVersion(uint32_t version) {
    return set("SUPL_VER", version);
}

Return<bool> GnssConfiguration::setSuplMode(uint8_t mode) {
    return set("SUPL_MODE", mode);
}

Return<bool> GnssConfiguration::setLppProfile(uint8_t lppProfile) {
    return set("LPP_PROFILE", lppProfile);
}

Return<bool> GnssConfiguration::setGlonassPositioningProtocol(uint8_t protocol) {
    return set("A_GLONASS_POS_PROTOCOL_SELECT", protocol);
}

Return<bool> GnssConfiguration::setGpsLock(uint8_t lock) {
    if (mIs_2_0) return false;  // deprecated in 2.0: replaced by IGnssVisibilityControl
    return set("GPS_LOCK", lock);
}

Return<bool> GnssConfiguration::setEmergencySuplPdn(bool enabled) {
    return set("USE_EMERGENCY_PDN_FOR_EMERGENCY_SUPL", enabled);
}

// Methods from ::android::hardware::gnss::V1_1::IGnssConfiguration follow.
Return<bool> GnssConfiguration::setBlacklist(const hidl_vec<V1_1::IGnssConfiguration::BlacklistedSource>& blacklist) {
    static const char* const kNames[] = {"UNK", "GPS", "SBA", "GLN", "QZS", "BDS", "GAL"};
    std::string value;
    for (const auto& source : blacklist) {
        auto constellation = static_cast<size_t>(source.constellation);
        if (!value.empty()) value += ",";
        value += constellation < std::size(kNames) ? kNames[constellation] : "UND";
        value += "-" + std::to_string(source.svid);
    }
    return set("BLACK_LIST", value);
}

// Methods from ::android::hardware::gnss::V2_0::IGnssConfiguration follow.
Return<bool> GnssConfiguration::setEsExtensionSec(uint32_t emergencyExtensionSeconds) {
    return set("EMERGENCY_EXTENSION_SEC", emergencyExtensionSeconds);
}

bool GnssConfiguration::setVisibilityControlApps(const hidl_vec<hidl_string>& proxyApps) {
    std::string value;
    for (size_t i = 0; i < proxyApps.size(); i++) {
        if (i > 0) value += ",";
        value += proxyApps[i].c_str();
    }
    return set("VIS_CTRL_PROXY_APPS", value);
}

}  // namespace s9impl
}  // namespace gnss
}  // namespace hardware
}  // namespace android
