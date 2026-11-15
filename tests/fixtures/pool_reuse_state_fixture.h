#pragma once

#include "rhi/gpu_device.h"

#include <cassert>
#include <string_view>

namespace arp::tests {

// Uses backend logical state writers only. No native submission/completion is
// synthesized: the caller must separately validate native custody.
class PoolReuseStateFixture final {
    static void refused(const rhi::Status& status, const char* expected)
    {
        assert(!status && std::string_view(status.diagnosticId()) == expected);
    }

public:
    template <class TextureTransition>
    static void verifyDepthStencil(rhi::GpuDevice& device, TextureTransition&& transition)
    {
        using namespace rhi;
        TextureDesc desc{"PoolAspects",
            {4u, 4u, 1u},
            TextureFormat::Depth24Stencil8,
            TextureUsage::RenderAttachment | TextureUsage::CopyDst,
            MemoryUsage::GpuOnly,
            ResourceState::Undefined};
        auto texture = device.createTexture(desc).takeValue();
        assert(texture && device.prepareTextureForPoolReuse(*texture).ok());
        auto depth = defaultTextureSubresourceRange(desc);
        auto stencil = depth;
        stencil.aspect = TextureAspect::Stencil;
        assert(
            transition(*texture, depth, ResourceState::Undefined, ResourceState::CopyDst, nullptr)
                .ok());
        refused(
            device.prepareTextureForPoolReuse(*texture), "RHI-ORIGINAL-TEXTURE-STATE-NONUNIFORM");
        assert(
            transition(*texture, stencil, ResourceState::Undefined, ResourceState::CopyDst, nullptr)
                .ok());
        refused(device.prepareTextureForPoolReuse(*texture),
            "RHI-POOL-REUSE-TEXTURE-ASPECT-NORMALIZATION-UNSUPPORTED");
        assert(texture->subresourceState(depth) == ResourceState::CopyDst
            && texture->subresourceState(stencil) == ResourceState::CopyDst);
        assert(
            transition(*texture, depth, ResourceState::CopyDst, ResourceState::Undefined, nullptr)
                .ok());
        assert(
            transition(*texture, stencil, ResourceState::CopyDst, ResourceState::Undefined, nullptr)
                .ok());
        assert(device.prepareTextureForPoolReuse(*texture).ok());
    }

    template <class BufferTransition, class TextureTransition>
    static void verify(rhi::GpuDevice& device,
        BufferTransition&& transitionBuffer,
        TextureTransition&& transitionTexture)
    {
        using namespace rhi;
        using S = ResourceState;
        auto buffer = device
                          .createBuffer({"PoolState",
                              256u,
                              ResourceUsage::CopySrc | ResourceUsage::CopyDst,
                              MemoryUsage::GpuOnly,
                              S::CopyDst})
                          .takeValue();
        TextureDesc desc{"PoolState",
            {4u, 4u, 1u},
            TextureFormat::Rgba8Unorm,
            TextureUsage::Sampled | TextureUsage::CopySrc | TextureUsage::CopyDst,
            MemoryUsage::GpuOnly,
            S::Undefined};
        desc.mipLevelCount = 2u;
        auto texture = device.createTexture(desc).takeValue();
        assert(buffer && texture);
        const auto whole = defaultTextureSubresourceRange(desc);
        const TextureSubresourceRange part{0u, 1u, 0u, 1u, TextureAspect::Color};
        core::MutationJournal bufferJournal, textureJournal;
        assert(transitionBuffer(*buffer, S::CopyDst, S::Undefined, &bufferJournal).ok());
        assert(transitionTexture(*texture, whole, S::Undefined, S::CopyDst, nullptr).ok());
        assert(transitionTexture(*texture, whole, S::CopyDst, S::Undefined, &textureJournal).ok());
        assert(buffer->state() == S::Undefined && texture->state() == S::Undefined);
        auto quota = core::makeShared<core::CpuMemoryQuota>(1u);
        core::CpuMemoryQuotaLease full(quota, quota->limitBytes());
        assert(full.charged());
        const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
        {
            core::CpuMemoryQuotaScope scope(quota);
            for (unsigned i = 0u; i < 10000u; ++i) {
                refused(
                    device.prepareBufferForPoolReuse(*buffer), "RHI-ORIGINAL-BUFFER-STATE-PENDING");
                refused(device.prepareTextureForPoolReuse(*texture),
                    "RHI-ORIGINAL-TEXTURE-STATE-PENDING");
            }
        }
        assert(!bufferJournal.empty() && !textureJournal.empty());
        assert(core::defaultCpuAllocator().stats().allocationCount == allocations);
        bufferJournal.rollback();
        textureJournal.rollback();
        assert(buffer->state() == S::CopyDst && texture->state() == S::CopyDst);
        assert(device.prepareBufferForPoolReuse(*buffer).ok());
        assert(device.prepareTextureForPoolReuse(*texture).ok());
        assert(buffer->state() == S::Undefined && texture->state() == S::Undefined);
        assert(transitionTexture(*texture, part, S::Undefined, S::CopyDst, nullptr).ok());
        const auto nonuniformAllocations = core::defaultCpuAllocator().stats().allocationCount;
        for (unsigned i = 0u; i < 10000u; ++i)
            refused(device.prepareTextureForPoolReuse(*texture),
                "RHI-ORIGINAL-TEXTURE-STATE-NONUNIFORM");
        assert(texture->subresourceState(part) == S::CopyDst);
        assert(core::defaultCpuAllocator().stats().allocationCount == nonuniformAllocations);
        assert(transitionTexture(*texture, part, S::CopyDst, S::Undefined, nullptr).ok());
        assert(device.prepareTextureForPoolReuse(*texture).ok());
    }
};
} // namespace arp::tests
