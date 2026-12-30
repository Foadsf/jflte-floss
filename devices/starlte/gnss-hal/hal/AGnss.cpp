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

#include "AGnss.h"

#include <netinet/in.h>
#include <string.h>

namespace android {
namespace hardware {
namespace gnss {
namespace s9impl {

Callback<V1_0::IAGnssCallback> AGnss::sCallback;
Callback<V2_0::IAGnssCallback> AGnss_2_0::sCallback;
AGpsCallbacks AGnss::sCallbacks = {.status_cb = statusCb, .create_thread_cb = createThread};
AGpsCallbacks AGnss_2_0::sCallbacks = {.status_cb = statusCb, .create_thread_cb = createThread};

static bool isValid(const AGpsStatus* status, const char* function) {
    if (status == nullptr) {
        ALOGE("AGNSS status is invalid");
        return false;
    }
    // Unlike AOSP's code, no older and smaller versions of the struct are accepted.
    if (status->size != sizeof(AGpsStatus)) {
        ALOGE("%s: Invalid size for AGPS Status", function);
        return false;
    }
    return true;
}

void AGnss::statusCb(AGpsStatus* status) {
    auto callback = sCallback.get();
    if (callback == nullptr) {
        ALOGE("%s: AGNSS Callback Interface configured incorrectly", __func__);
        return;
    }
    if (!isValid(status, __func__)) return;

    auto type = static_cast<V1_0::IAGnssCallback::AGnssType>(status->type);
    auto value = static_cast<V1_0::IAGnssCallback::AGnssStatusValue>(status->status);
    switch (status->addr.ss_family) {
        case AF_INET: {
            auto* in = reinterpret_cast<struct sockaddr_in*>(&status->addr);
            check(callback->agnssStatusIpV4Cb({.type = type, .status = value, .ipV4Addr = in->sin_addr.s_addr}), __func__);
            break;
        }
        case AF_INET6: {
            auto* in6 = reinterpret_cast<struct sockaddr_in6*>(&status->addr);
            V1_0::IAGnssCallback::AGnssStatusIpV6 statusV6;
            statusV6.type = type;
            statusV6.status = value;
            memcpy(&statusV6.ipV6Addr[0], in6->sin6_addr.s6_addr, statusV6.ipV6Addr.size());
            check(callback->agnssStatusIpV6Cb(statusV6), __func__);
            break;
        }
        default:
            ALOGE("Invalid ss_family found: %d", status->addr.ss_family);
    }
}

void AGnss_2_0::statusCb(AGpsStatus* status) {
    auto callback = sCallback.get();
    if (callback == nullptr) {
        ALOGE("%s: AGNSS Callback Interface configured incorrectly", __func__);
        return;
    }
    if (!isValid(status, __func__)) return;
    check(callback->agnssStatusCb(static_cast<V2_0::IAGnssCallback::AGnssType>(status->type),
                                  static_cast<V2_0::IAGnssCallback::AGnssStatusValue>(status->status)),
          __func__);
}

// Methods from ::android::hardware::gnss::V1_0::IAGnss follow.
Return<void> AGnss::setCallback(const sp<V1_0::IAGnssCallback>& callback) {
    sCallback.set(callback);
    mIface->init(&sCallbacks);
    return Void();
}

Return<bool> AGnss::dataConnClosed() {
    return mIface->data_conn_closed() == 0;
}

Return<bool> AGnss::dataConnFailed() {
    return mIface->data_conn_failed() == 0;
}

Return<bool> AGnss::setServer(V1_0::IAGnssCallback::AGnssType type, const hidl_string& hostname, int32_t port) {
    return mIface->set_server(static_cast<AGpsType>(type), hostname.c_str(), port) == 0;
}

Return<bool> AGnss::dataConnOpen(const hidl_string& apn, V1_0::IAGnss::ApnIpType apnIpType) {
    auto open = reinterpret_cast<s9::DataConnOpen>(mIface->data_conn_open_with_apn_ip_type);
    return open(apn.c_str(), static_cast<::ApnIpType>(apnIpType), 0 /* network unknown */) == 0;
}

// Methods from ::android::hardware::gnss::V2_0::IAGnss follow.
Return<void> AGnss_2_0::setCallback(const sp<V2_0::IAGnssCallback>& callback) {
    sCallback.set(callback);
    mIface->init(&sCallbacks);
    return Void();
}

Return<bool> AGnss_2_0::dataConnClosed() {
    return mIface->data_conn_closed() == 0;
}

Return<bool> AGnss_2_0::dataConnFailed() {
    return mIface->data_conn_failed() == 0;
}

Return<bool> AGnss_2_0::setServer(V2_0::IAGnssCallback::AGnssType type, const hidl_string& hostname, int32_t port) {
    return mIface->set_server(static_cast<AGpsType>(type), hostname.c_str(), port) == 0;
}

Return<bool> AGnss_2_0::dataConnOpen(uint64_t networkHandle, const hidl_string& apn, V2_0::IAGnss::ApnIpType apnIpType) {
    auto open = reinterpret_cast<s9::DataConnOpen>(mIface->data_conn_open_with_apn_ip_type);
    return open(apn.c_str(), static_cast<::ApnIpType>(apnIpType), networkHandle) == 0;
}

}  // namespace s9impl
}  // namespace gnss
}  // namespace hardware
}  // namespace android
