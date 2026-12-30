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

#include "GnssNavigationMessage.h"

namespace android {
namespace hardware {
namespace gnss {
namespace s9impl {

using V1_0::IGnssNavigationMessageCallback;

Callback<IGnssNavigationMessageCallback> GnssNavigationMessage::sCallback;
GpsNavigationMessageCallbacks GnssNavigationMessage::sCallbacks = {.size = sizeof(GpsNavigationMessageCallbacks),
                                                                   .navigation_message_callback = nullptr,
                                                                   .gnss_navigation_message_callback = messageCb};

// gps.default.so also sends messages of SBAS, QZSS and NavIC satellites, for which the interface has no type.
static IGnssNavigationMessageCallback::GnssNavigationMessageType convertType(int16_t type) {
    constexpr int16_t kSbas = 0x0201, kQzssL1ca = 0x0401, kIrnssL5ca = 0x0701;
    if (type == kSbas || type == kQzssL1ca || type == kIrnssL5ca) type = 0;
    return static_cast<IGnssNavigationMessageCallback::GnssNavigationMessageType>(type);
}

void GnssNavigationMessage::messageCb(::GnssNavigationMessage* message) {
    auto callback = sCallback.get();
    if (callback == nullptr) {
        ALOGE("%s: GnssNavigation Message Callback Interface configured incorrectly", __func__);
        return;
    }
    if (message == nullptr) {
        ALOGE("%s, received invalid GnssNavigationMessage from GNSS HAL", __func__);
        return;
    }

    IGnssNavigationMessageCallback::GnssNavigationMessage navigationMsg;
    navigationMsg.svid = message->svid;
    navigationMsg.type = convertType(message->type);
    navigationMsg.status = message->status;
    navigationMsg.messageId = message->message_id;
    navigationMsg.submessageId = message->submessage_id;
    navigationMsg.data.setToExternal(message->data, message->data_length);
    check(callback->gnssNavigationMessageCb(navigationMsg), __func__);
}

// Methods from ::android::hardware::gnss::V1_0::IGnssNavigationMessage follow.
Return<GnssNavigationMessage::GnssNavigationMessageStatus> GnssNavigationMessage::setCallback(
        const sp<IGnssNavigationMessageCallback>& callback) {
    sCallback.set(callback);
    return static_cast<GnssNavigationMessageStatus>(mIface->init(&sCallbacks));
}

Return<void> GnssNavigationMessage::close() {
    mIface->close();
    return Void();
}

}  // namespace s9impl
}  // namespace gnss
}  // namespace hardware
}  // namespace android
