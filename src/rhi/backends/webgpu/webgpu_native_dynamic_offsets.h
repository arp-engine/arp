#pragma once

#include <cstdint>

namespace arp::rhi_webgpu {

// Descriptor/push-constant validation bounds count before this ABI bridge.
// JS copies the exact offsets into fixed storage consumed by setBindGroup.
// False is an invocation failure, never a completion receipt.
bool setWebGpuBindGroupFixed(void* pass,
    std::uint32_t groupIndex,
    void* group,
    std::uint32_t count,
    const std::uint32_t* offsets) noexcept;

} // namespace arp::rhi_webgpu
