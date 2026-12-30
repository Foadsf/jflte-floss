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
#define LOG_TAG "Gnss@2.0"

#include "GnssVisibilityControl.h"

namespace android {
namespace hardware {
namespace gnss {
namespace s9impl {

Callback<GnssVisibilityControl::IGnssVisibilityControlCallback> GnssVisibilityControl::sCallback;

void GnssVisibilityControl::nfwNotifyCb(const s9::NfwNotification& notification) {
    using NfwNotification = IGnssVisibilityControlCallback::NfwNotification;
    auto callback = sCallback.get();
    if (callback == nullptr) {
        ALOGE("%s: callback not available", __func__);
        return;
    }
    NfwNotification nfwNotification = {
            .proxyAppPackageName = notification.proxyAppPackageName,
            .protocolStack = static_cast<IGnssVisibilityControlCallback::NfwProtocolStack>(notification.protocolStack),
            .otherProtocolStackName = notification.otherProtocolStackName,
            .requestor = static_cast<IGnssVisibilityControlCallback::NfwRequestor>(notification.requestor),
            .requestorId = notification.requestorId,
            .responseType = static_cast<IGnssVisibilityControlCallback::NfwResponseType>(notification.responseType),
            .inEmergencyMode = notification.inEmergencyMode,
            .isCachedLocation = notification.isCachedLocation};
    check(callback->nfwNotifyCb(nfwNotification), __func__);
}

bool GnssVisibilityControl::isInEmergencySessionCb() {
    auto callback = sCallback.get();
    if (callback == nullptr) {
        ALOGE("%s: callback not available", __func__);
        return false;
    }
    auto ret = callback->isInEmergencySession();
    check(ret, __func__);
    return ret.withDefault(false);
}

// Methods from ::android::hardware::gnss::visibility_control::V1_0::IGnssVisibilityControl follow.
Return<bool> GnssVisibilityControl::enableNfwLocationAccess(const hidl_vec<hidl_string>& proxyApps) {
    return mSetApps(proxyApps);
}

Return<bool> GnssVisibilityControl::setCallback(const sp<IGnssVisibilityControlCallback>& callback) {
    sCallback.set(callback);
    return true;
}

}  // namespace s9impl
}  // namespace gnss
}  // namespace hardware
}  // namespace android
