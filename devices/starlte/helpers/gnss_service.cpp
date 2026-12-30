// SPDX-License-Identifier: Apache-2.0
/*
 * Free GNSS service for the Galaxy S9: puts Android's standard GNSS 2.0 interface on the binder. The stock one also served
 * Samsung's own copy of the interface, which only Samsung's apps use.
 *
 * The classes are declared by hand, with just what is called, because the NDK has no HIDL headers.
 */
#include <android/log.h>
#include <stddef.h>
#include <stdint.h>
#include <string>
#define LOG(...) __android_log_print(ANDROID_LOG_ERROR, "gnss-service", __VA_ARGS__)

namespace android {
template <class T> struct sp { T *p; ~sp() {} };    // never released: the service lives as long as the process
namespace hardware {
void configureRpcThreadpool(size_t threads, bool callerJoins);
void joinRpcThreadpool();
namespace gnss { namespace V2_0 {
struct IGnss {
    static sp<IGnss> getService(const std::string &name, bool passthrough);
    int32_t registerAsService(const std::string &name);
};
} }
} }

int main() {
    using android::hardware::gnss::V2_0::IGnss;
    android::hardware::configureRpcThreadpool(2, true);
    android::sp<IGnss> gnss = IGnss::getService("default", true);
    if (!gnss.p) { LOG("cannot load android.hardware.gnss@2.0-impl"); return 1; }
    if (int32_t e = gnss.p->registerAsService("default")) { LOG("cannot register: %d", e); return 1; }
    android::hardware::joinRpcThreadpool();
    return 1;
}
