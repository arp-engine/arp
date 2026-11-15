#pragma once
#include "rhi/gpu_device.h"

namespace arp::tests {
// Observes the production submission credential; never manufactures completion.
inline rhi::SubmitResult submitWithCompletion(rhi::GpuQueue& queue,
    const rhi::CommandBuffer& commands,
    std::shared_ptr<const rhi::GpuCompletion>& completion)
{
    auto result = queue.submit(commands);
    completion = result.completion();
    return result;
}

inline rhi::SubmitResult submitWithCompletion(rhi::GpuQueue& queue,
    const rhi::CommandBuffer& commands,
    rhi::GpuTimelineSemaphore* wait,
    std::uint64_t value,
    rhi::GpuTimelineSemaphore* signal,
    std::uint64_t signalValue,
    std::shared_ptr<const rhi::GpuCompletion>& completion)
{
    auto result = queue.submit(commands, wait, value, signal, signalValue, nullptr);
    completion = result.completion();
    return result;
}
} // namespace arp::tests
