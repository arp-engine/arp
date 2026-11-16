#pragma once

#include "rhi/gpu_device.h"

#include <cassert>
#include <cstdio>
#include <limits>

namespace arp::test {

// Native buffer allocatedSize can round large requests while small requests
// remain byte exact. Share real, ledger-observed pressure across Metal tests;
// never infer the allocation quantum or replace native resources with a lease.
class MetalGpuBudgetPressureFixture final {
public:
    MetalGpuBudgetPressureFixture(rhi::GpuDevice& device, std::uint64_t bytes)
    {
        buffers_.reserve(std::numeric_limits<std::uint64_t>::digits + 1u);
        const auto baseline = device.memoryStats().allocatedBytes;
        const auto target = baseline + bytes;
        assert(target >= baseline && target <= device.memoryStats().budgetCapacityBytes);
        while (device.memoryStats().allocatedBytes < target) {
            const auto before = device.memoryStats().allocatedBytes;
            const auto remaining = target - before;
            auto requested = remaining;
            for (;;) {
                auto created = device.createBuffer({"MetalExactBudgetPressure",
                    requested,
                    rhi::ResourceUsage::StorageBuffer,
                    rhi::MemoryUsage::CpuToGpu,
                    rhi::ResourceState::ShaderRead});
                if (created) {
                    auto buffer = std::move(created).takeValue();
                    const auto after = device.memoryStats().allocatedBytes;
                    assert(after > before);
                    if (after <= target) {
                        assert(buffers_.size() < buffers_.capacity());
                        buffers_.push_back(std::move(buffer));
                        break;
                    }
                    buffer.reset();
                } else if (created.status().diagnosticIdView()
                    != "RHI-ORIGINAL-REGISTRATION-CANDIDATE-MISSING") {
                    std::fprintf(stderr, "Metal pressure: %s\n", created.status().diagnosticId());
                    assert(false);
                }
                assert(device.memoryStats().allocatedBytes == before && requested > 1u);
                requested /= 2u;
            }
        }
        assert(device.memoryStats().allocatedBytes == target);
    }

    explicit operator bool() const noexcept { return !buffers_.empty(); }

    void reset() noexcept { buffers_.clear(); }

private:
    core::pmr::Vector<core::UniquePtr<rhi::GpuBuffer>> buffers_{&core::defaultCpuMemoryResource()};
};

} // namespace arp::test
