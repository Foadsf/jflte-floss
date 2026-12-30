// SPDX-License-Identifier: Apache-2.0
/*
 * vulkan.mali.so: Android's Vulkan loader opens this name and looks up HMI, which is in libGLES_mali.so. This file only
 * has to depend on that library; the reference keeps the linker from dropping the dependency. The driver itself is ARM's.
 */
extern int vkAcquireImageANDROID(void *, unsigned long long, int, unsigned long long, unsigned long long);
__attribute__((visibility("default"))) void *vulkan_mali_driver(void) { return (void *)vkAcquireImageANDROID; }
