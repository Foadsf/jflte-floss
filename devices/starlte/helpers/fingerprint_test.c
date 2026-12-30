// SPDX-License-Identifier: Apache-2.0
/*
 * Factory tests of the fingerprint sensor. libbauthserver links one such library per sensor maker (Egis, Goodix, Qualcomm,
 * Synaptics) and calls it only for the sensor test and noise measurement commands of Samsung's service menu, which no
 * LineageOS program sends. Reading fingerprints does not go through here. One source, -DTEST_NAME per library.
 */
#include <android/log.h>
__attribute__((visibility("default"))) int TEST_NAME(void) {
    __android_log_print(ANDROID_LOG_WARN, "fingerprint", "factory sensor test is not available");
    return 1;
}
