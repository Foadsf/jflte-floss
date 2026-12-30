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

#include <android/hardware/gnss/1.0/types.h>
#include <android/hardware/gnss/2.0/types.h>
#include <log/log.h>
#include <pthread.h>
#include <utils/StrongPointer.h>

#include "LegacyGps.h"

namespace android {
namespace hardware {
namespace gnss {
namespace s9impl {

V1_0::GnssLocation convertToGnssLocation(const GpsLocation* location);
V1_0::GnssLocation convertToGnssLocation(const s9::BatchedLocation* location);

// The time since boot at which data that arrives now was measured.
V2_0::ElapsedRealtime elapsedRealtime();

// The C interface wants its threads to be started by us.
pthread_t createThread(const char* name, void (*start)(void*), void* arg);

// The framework's callback object: set from binder threads, used from the threads of gps.default.so.
template <class T>
class Callback {
  public:
    sp<T> get() {
        std::lock_guard<std::mutex> lock(mMutex);
        return mCallback;
    }
    void set(const sp<T>& callback) {
        sp<T> old;  // released after the mutex
        std::lock_guard<std::mutex> lock(mMutex);
        old = mCallback;
        mCallback = callback;
    }

  private:
    std::mutex mMutex;
    sp<T> mCallback;
};

template <class Ret>
void check(const Ret& ret, const char* function) {
    if (!ret.isOk()) ALOGE("%s: Unable to invoke callback", function);
}

}  // namespace s9impl
}  // namespace gnss
}  // namespace hardware
}  // namespace android
