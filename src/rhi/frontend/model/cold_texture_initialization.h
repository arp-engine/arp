#pragma once
#include "core/container/array_view.h"
#include "rhi/gpu_resource_types.h"

namespace arp::rhi {
// ColdTextureInitialization/1. A complete, private, single-mip RGBA8 image is
// published only after the native upload and its validation have completed.
// The call may cooperatively suspend; it is never a frame recording operation.
struct ColdTextureInitialization {
    std::uint32_t contractVersion = 0;
    std::uint32_t bytesPerRow = 0;
    std::uint64_t maxSourceBytes = 0;
    core::ArrayView<std::uint8_t> pixels;
};

} // namespace arp::rhi
