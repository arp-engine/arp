#pragma once

#include "rhi/gpu_device.h"

#include <cassert>
#include <string_view>
#include <type_traits>

namespace arp::tests {

static_assert(std::is_same_v<decltype(&rhi::GpuDevice::prepareTextureForPoolReuse),
    rhi::Status (rhi::GpuDevice::*)(rhi::GpuTexture&)>);
static_assert(std::is_same_v<decltype(&rhi::GpuDevice::prepareBufferForPoolReuse),
    rhi::Status (rhi::GpuDevice::*)(rhi::GpuBuffer&)>);

// Reporting/identity only: newly created resources are never submitted. This
// fixture cannot prove native completion or authorize recycling in-flight work.
class PoolReuseResultFixture final {
public:
    class CopiedBuffer final : public rhi::GpuBuffer {
    public:
        explicit CopiedBuffer(const rhi::GpuBuffer& source) : source_(source) {}

        rhi::GpuResourceId id() const override { return source_.id(); }

        const rhi::BufferDesc& desc() const override { return source_.desc(); }

        const rhi::ResourceAllocation& allocation() const override { return source_.allocation(); }

        rhi::ResourceState state() const override { return source_.state(); }

    private:
        const rhi::GpuBuffer& source_;
    };

    class CopiedTexture final : public rhi::GpuTexture {
    public:
        explicit CopiedTexture(const rhi::GpuTexture& source) : source_(source) {}

        rhi::GpuResourceId id() const override { return source_.id(); }

        const rhi::TextureDesc& desc() const override { return source_.desc(); }

        const rhi::ResourceAllocation& allocation() const override { return source_.allocation(); }

        rhi::ResourceState state() const override { return source_.state(); }

        rhi::ResourceState subresourceState(
            const rhi::TextureSubresourceRange& range) const override
        {
            return source_.subresourceState(range);
        }

    private:
        const rhi::GpuTexture& source_;
    };

public:
    static void verify(
        rhi::GpuDevice& device, rhi::GpuDevice& foreign, bool stateControlAvailable = true)
    {
        using namespace rhi;
        const BufferDesc bufferDesc{"PoolReuseIdentity",
            256u,
            ResourceUsage::CopyDst,
            MemoryUsage::GpuOnly,
            ResourceState::Undefined};
        const TextureDesc textureDesc{"PoolReuseIdentity",
            {2u, 2u, 1u},
            TextureFormat::Rgba8Unorm,
            TextureUsage::Sampled | TextureUsage::CopyDst,
            MemoryUsage::GpuOnly,
            ResourceState::Undefined};
        auto buffer = device.createBuffer(bufferDesc).takeValue();
        auto texture = device.createTexture(textureDesc).takeValue();
        auto otherBuffer = foreign.createBuffer(bufferDesc).takeValue();
        auto otherTexture = foreign.createTexture(textureDesc).takeValue();
        assert(buffer && texture && otherBuffer && otherTexture);
        CopiedBuffer copiedBuffer(*buffer);
        CopiedTexture copiedTexture(*texture);
        auto retained = Status::success();
        const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
        for (unsigned i = 0u; i < 10000u; ++i) {
            const auto bufferStatus = device.prepareBufferForPoolReuse(*buffer);
            const auto textureStatus = device.prepareTextureForPoolReuse(*texture);
            if (stateControlAvailable) {
                assert(bufferStatus.ok() && textureStatus.ok());
            } else {
                assert(!bufferStatus
                    && std::string_view(bufferStatus.diagnosticId())
                        == "RHI-ORIGINAL-BUFFER-STATE-SOURCE-MISSING");
                assert(!textureStatus
                    && std::string_view(textureStatus.diagnosticId())
                        == "RHI-ORIGINAL-TEXTURE-STATE-SOURCE-MISSING");
            }
            for (auto* rejected : {otherBuffer.get(), static_cast<GpuBuffer*>(&copiedBuffer)}) {
                retained = device.prepareBufferForPoolReuse(*rejected);
                assert(!retained
                    && std::string_view(retained.diagnosticId())
                        == "RHI-POOL-REUSE-BUFFER-BACKEND-MISMATCH");
                assert(rejected->state() == ResourceState::Undefined);
            }
            for (auto* rejected : {otherTexture.get(), static_cast<GpuTexture*>(&copiedTexture)}) {
                retained = device.prepareTextureForPoolReuse(*rejected);
                assert(!retained
                    && std::string_view(retained.diagnosticId())
                        == "RHI-POOL-REUSE-TEXTURE-BACKEND-MISMATCH");
                assert(rejected->state() == ResourceState::Undefined);
            }
        }
        assert(core::defaultCpuAllocator().stats().allocationCount == allocations);
        texture.reset();
        otherTexture.reset();
        assert(
            std::string_view(retained.diagnosticId()) == "RHI-POOL-REUSE-TEXTURE-BACKEND-MISMATCH");
    }
};
} // namespace arp::tests
