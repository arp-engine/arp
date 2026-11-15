#pragma once
#include <cstdint>

namespace arp::rhi_webgpu {
// Shared fixed-ArrayBuffer bridge. False means unknown native invocation,
// never completion or proven absence of work. Callers retain native owners.
bool writeWebGpuTextureFixed(std::uintptr_t queuePtr,
    std::uintptr_t texturePtr,
    std::uintptr_t dataPtr,
    std::uint32_t dataSize,
    std::uint32_t mipLevel,
    std::uint32_t originX,
    std::uint32_t originY,
    std::uint32_t originZ,
    std::uint32_t aspect,
    std::uint32_t bytesPerRow,
    std::uint32_t rowsPerImage,
    std::uint32_t width,
    std::uint32_t height,
    std::uint32_t depth) noexcept;
} // namespace arp::rhi_webgpu
