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

#include "GnssXtra.h"

#include <string>

namespace android {
namespace hardware {
namespace gnss {
namespace s9impl {

Callback<V1_0::IGnssXtraCallback> GnssXtra::sCallback;
GpsXtraCallbacks GnssXtra::sCallbacks = {.download_request_cb = downloadRequestCb, .create_thread_cb = createThread};

void GnssXtra::downloadRequestCb() {
    auto callback = sCallback.get();
    if (callback == nullptr) {
        ALOGE("%s: GNSS Callback Interface configured incorrectly", __func__);
        return;
    }
    check(callback->downloadRequestCb(), __func__);
}

// Methods from ::android::hardware::gnss::V1_0::IGnssXtra follow.
Return<bool> GnssXtra::setCallback(const sp<V1_0::IGnssXtraCallback>& callback) {
    sCallback.set(callback);
    return mIface->init(&sCallbacks) == 0;
}

Return<bool> GnssXtra::injectXtraData(const hidl_string& xtraData) {
    std::string data = xtraData;  // the C interface wants to be allowed to write to it
    return mIface->inject_xtra_data(&data[0], data.size()) == 0;
}

}  // namespace s9impl
}  // namespace gnss
}  // namespace hardware
}  // namespace android
