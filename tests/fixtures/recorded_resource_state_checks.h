#pragma once

#include "rhi/gpu_device.h"

#include <cassert>
#include <string_view>
#include <utility>

namespace arp::tests {

inline void checkRecordedResourceStates(rhi::GpuDevice& device, bool waitForCompletion = true)
{
    using namespace rhi;
    auto buffer = device
                      .createBuffer({"StateRollback.Buffer",
                          64u,
                          ResourceUsage::CopySrc | ResourceUsage::CopyDst,
                          MemoryUsage::GpuOnly,
                          ResourceState::Undefined})
                      .takeValue();
    TextureDesc desc{"StateRollback.Texture",
        {4u, 4u, 1u},
        TextureFormat::Rgba8Unorm,
        TextureUsage::CopySrc | TextureUsage::CopyDst | TextureUsage::Sampled,
        MemoryUsage::GpuOnly,
        ResourceState::Undefined};
    desc.mipLevelCount = 2u;
    auto texture = device.createTexture(desc).takeValue();
    assert(buffer && texture);
    const TextureSubresourceRange mip0{0u, 1u, 0u, 1u, TextureAspect::Color};
    const TextureSubresourceRange mip1{1u, 1u, 0u, 1u, TextureAspect::Color};
    {
        auto encoder = device.createCommandEncoder({"StateRollback.Abandoned"}).takeValue();
        assert(encoder->transition(*buffer, buffer->state(), ResourceState::CopyDst).ok());
        assert(encoder->transition(*buffer, buffer->state(), ResourceState::CopySrc).ok());
        assert(encoder->transition(*texture, mip0, ResourceState::Undefined, ResourceState::CopyDst)
                .ok());
        assert(texture->subresourceState(mip0) == ResourceState::CopyDst);
        assert(texture->subresourceState(mip1) == ResourceState::Undefined);
    }
    assert(buffer->state() == ResourceState::Undefined);
    assert(texture->subresourceState(mip0) == ResourceState::Undefined);
    assert(texture->subresourceState(mip1) == ResourceState::Undefined);
    {
        auto first = device.createCommandEncoder({"StateRollback.First"}).takeValue();
        assert(first->transition(*buffer, buffer->state(), ResourceState::CopyDst).ok());
        auto second = device.createCommandEncoder({"StateRollback.Conflict"}).takeValue();
        const auto conflict = second->transition(*buffer, buffer->state(), ResourceState::CopySrc);
        assert(!conflict.ok()
            && conflict.status().diagnosticIdView() == "RHI-RESOURCE-STATE-RECORDING-CONFLICT");
        second.reset();
        assert(buffer->state() == ResourceState::CopyDst);
    }
    assert(buffer->state() == ResourceState::Undefined);
    {
        auto encoder = device.createCommandEncoder({"StateRollback.Finished"}).takeValue();
        assert(encoder->transition(*buffer, buffer->state(), ResourceState::CopyDst).ok());
        auto commands = encoder->finish();
        assert(commands);
        const auto afterFinish =
            encoder->transition(*buffer, ResourceState::CopyDst, ResourceState::CopySrc);
        assert(!afterFinish.ok() && !afterFinish.status().diagnosticIdView().empty());
        assert(encoder->recordedCommandCount() == commands.value()->commandCount());
        assert(buffer->state() == ResourceState::CopyDst);
        const auto textureAfterFinish =
            encoder->transition(*texture, mip0, ResourceState::Undefined, ResourceState::CopyDst);
        assert(!textureAfterFinish.ok() && !textureAfterFinish.status().diagnosticIdView().empty());
        assert(texture->subresourceState(mip0) == ResourceState::Undefined);
        encoder.reset();
        assert(buffer->state() == ResourceState::CopyDst);
        std::move(commands).takeValue().reset();
        assert(buffer->state() == ResourceState::Undefined);
    }
    {
        auto encoder = device.createCommandEncoder({"StateRollback.Accepted"}).takeValue();
        assert(encoder->transition(*buffer, buffer->state(), ResourceState::CopyDst).ok());
        assert(encoder->transition(*texture, mip0, ResourceState::Undefined, ResourceState::CopyDst)
                .ok());
        auto commands = encoder->finish();
        assert(commands && device.queue().submit(*commands.value()).accepted());
        std::move(commands).takeValue().reset();
        encoder.reset();
        assert(buffer->state() == ResourceState::CopyDst);
        assert(texture->subresourceState(mip0) == ResourceState::CopyDst);
        if (waitForCompletion)
            device.waitIdle();
    }
    {
        auto encoder = device.createCommandEncoder({"StateRollback.Retry"}).takeValue();
        assert(
            encoder->transition(*texture, mip0, ResourceState::CopyDst, ResourceState::ShaderRead)
                .ok());
        assert(encoder->transition(*texture, mip1, ResourceState::Undefined, ResourceState::CopyDst)
                .ok());
    }
    assert(texture->subresourceState(mip0) == ResourceState::CopyDst);
    assert(texture->subresourceState(mip1) == ResourceState::Undefined);
    {
        auto encoder = device.createCommandEncoder({"StateRollback.ResourceDestroyed"}).takeValue();
        assert(encoder->transition(*buffer, buffer->state(), ResourceState::CopySrc).ok());
        buffer.reset(); // The journal must detach the dead CPU wrapper.
    }
}

} // namespace arp::tests
