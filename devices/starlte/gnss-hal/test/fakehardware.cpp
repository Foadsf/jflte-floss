// SPDX-License-Identifier: Apache-2.0
// Takes the place of libhardware.so in the test process, so that no real HAL module gets loaded.
#include <hardware/hardware.h>

extern "C" {
int (*fake_hw_get_module)(const char* id, const struct hw_module_t** module) = nullptr;

int hw_get_module(const char* id, const struct hw_module_t** module) {
    return fake_hw_get_module != nullptr ? fake_hw_get_module(id, module) : -2;
}

int hw_get_module_by_class(const char* id, const char* /*inst*/, const struct hw_module_t** module) {
    return hw_get_module(id, module);
}
}
