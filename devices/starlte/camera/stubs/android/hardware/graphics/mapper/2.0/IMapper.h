// SPDX-License-Identifier: Apache-2.0
// The few types of the generated HIDL interface graphics.mapper@2.0 that the camera code uses.
// Layout and names follow hardware/interfaces/graphics/mapper/2.0/IMapper.hal; the calls are in libGrallocWrapper.
#pragma once
#include <stdint.h>
#include <utils/RefBase.h>
namespace android { namespace hardware {
namespace hidl_stub { struct IBase : virtual public RefBase {}; }
struct hidl_handle;
template <class T> struct hidl_vec { alignas(8) char opaque[16]; };   // T* with 8-byte slot, uint32_t size, bool owns
namespace graphics { namespace common { namespace V1_0 { enum class BufferUsage : uint64_t {}; enum class PixelFormat : int32_t {}; } } }
namespace graphics { namespace mapper { namespace V2_0 {
enum class Error : int32_t { NONE = 0, BAD_DESCRIPTOR = 1, BAD_BUFFER = 2, BAD_VALUE = 3, NO_RESOURCES = 5, UNSUPPORTED = 7 };
typedef hidl_vec<uint32_t> BufferDescriptor;
struct YCbCrLayout { void *y, *cb, *cr; uint32_t yStride, cStride, chromaStep; };
struct IMapper : public hidl_stub::IBase {
    struct Rect { int32_t left, top, width, height; };
    struct BufferDescriptorInfo { uint32_t width, height, layerCount; common::V1_0::PixelFormat format; uint64_t usage; };
};
} } } } }
