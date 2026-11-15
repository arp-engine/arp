#pragma once

#include "rhi/backends/null/dummy_sync.h"
#include "rhi/conformance/clear_workload.h"
#include "rhi/gpu_device.h"

#include <cassert>
#include <cstdio>

namespace arp::tests {
// Workload organization only. Every command and completion is produced by the
// device's normal public factory/queue with the caller's explicit profile.
class ConformanceClearFixture final {
public:
    static rhi::RenderPassDesc passDescription(
        const rhi::GpuTexture& texture, const rhi::ConformanceClearFrame& frame)
    {
        rhi::RenderPassDesc pass;
        rhi::RenderPassColorAttachmentDesc color;
        color.target = texture.id();
        color.format = texture.desc().format;
        color.loadOp = rhi::LoadOp::Clear;
        color.storeOp = rhi::StoreOp::Store;
        color.clearColor = frame.clearColor();
        pass.colorAttachments.push_back(color);
        return pass;
    }

    static core::UniquePtr<rhi::CommandBuffer> record(rhi::GpuDevice& device,
        rhi::GpuTexture& texture,
        const rhi::ConformanceClearFrame& frame,
        const rhi::CommandEncoderDesc& profile,
        rhi::StoreOp storeOp = rhi::StoreOp::Store)
    {
        auto recording = profile;
        if (!recording.prototypeBatch && !recording.maxResourceOwners)
            recording.maxResourceOwners = 1u; // The acquired color texture.
        auto encoder = device.createCommandEncoder(recording).takeValue();
        assert(encoder);
        encoder->transition(texture, texture.state(), rhi::ResourceState::ColorAttachment)
            .status()
            .requireSuccess();
        auto desc = passDescription(texture, frame);
        desc.colorAttachments[0].storeOp = storeOp;
        auto pass = encoder->beginRenderPass(desc).takeValue();
        pass->end().status().requireSuccess();
        encoder
            ->transition(texture, rhi::ResourceState::ColorAttachment, rhi::ResourceState::Present)
            .status()
            .requireSuccess();
        auto commands = encoder->finish().takeValue();
        assert(!encoder->finish());
        return commands;
    }

    static void completeAcquiredFrame(rhi::GpuDevice& device,
        rhi::Swapchain& surface,
        const rhi::AcquiredFrame& acquired,
        rhi::GpuTexture& texture,
        const rhi::ConformanceClearFrame& frame,
        const rhi::CommandEncoderDesc& profile)
    {
        auto commands = record(device, texture, frame, profile);
        const auto submitted = device.queue().submit(*commands);
        assert(submitted.accepted() && submitted.completion());
        submitted.status().requireSuccess();
        submitted.completion()->wait().requireSuccess();
        assert(surface.present(acquired, {submitted.completion()}).success);
    }

    static void verify(rhi::GpuDevice& device,
        rhi::Swapchain& surface,
        const rhi::ConformanceClearWorkload& workload,
        const rhi::CommandEncoderDesc& profile = {})
    {
        // These are real recording failures, independent of the authored color.
        // The former color/store-op oracle is intentionally not a device gate.
        const auto acquired = surface.acquireNextFrame();
        assert(acquired.success);
        auto image = surface.acquiredImage(acquired);
        assert(image.success && image.texture);
        assert(!surface.present(acquired).success);
        const auto state = image.texture->state();
        const auto before = device.queue().submitCount();
        for (unsigned fault = 0; fault < 4; ++fault) {
            auto recording = profile;
            if (!recording.prototypeBatch && !recording.maxResourceOwners)
                recording.maxResourceOwners = 1u; // The acquired color texture.
            auto encoder = device.createCommandEncoder(recording).takeValue();
            assert(encoder);
            if (fault == 0) {
                auto barrier = rhi::makeInferredResourceBarrier(image.texture->id(),
                    rhi::defaultTextureSubresourceRange(image.texture->desc()),
                    state,
                    rhi::ResourceState::ColorAttachment);
                barrier.destinationAccess = rhi::ResourceAccess::None;
                assert(!encoder->transition(*image.texture, barrier).ok());
            } else {
                encoder->transition(*image.texture, state, rhi::ResourceState::ColorAttachment)
                    .status()
                    .requireSuccess();
                auto passDesc = passDescription(*image.texture, workload.frames()[0]);
                if (fault == 1) {
                    // A plausible descriptor cannot substitute an unregistered resource.
                    passDesc.colorAttachments[0].target = {UINT64_MAX};
                    assert(!encoder->beginRenderPass(passDesc));
                } else {
                    auto pass = encoder->beginRenderPass(passDesc).takeValue();
                    if (fault == 2)
                        assert(!encoder->beginRenderPass(passDesc));
                    else
                        assert(!encoder->finish());
                    pass->end().status().requireSuccess();
                    assert(!pass->end());
                }
            }
            // No command buffer was submitted; native and shared state roll back.
        }
        assert(image.texture->state() == state && device.queue().submitCount() == before);
        auto commands = record(device, *image.texture, workload.frames()[0], profile);
        const auto pendingPresent = surface.present(acquired);
        assert(!pendingPresent.success && surface.isFrameAcquired(acquired));
        assert(pendingPresent.diagnostics
            == (device.backend() == rhi::Backend::Vulkan
                    ? "RHI-VULKAN-SWAPCHAIN-UNSUBMITTED-FRAME-RETAINED"
                    : "RHI-FRAME-PRESENT-STATE-PENDING"));
        rhi::DummyFence hostFence;
        hostFence.signal();
        const auto denied = device.queue().submit(*commands, &hostFence);
        assert(!denied.accepted() && !denied.completion() && !denied.ok());
        assert(device.queue().submitCount() == before);
        commands.reset();
        assert(image.texture->state() == state);
        assert(!surface.present(acquired).success);
        // Complete the real acquisition rather than presenting an unsubmitted
        // Vulkan image as a cancellation substitute.
        commands = record(device, *image.texture, workload.frames()[0], profile);
        const auto submitted = device.queue().submit(*commands);
        assert(submitted.accepted() && submitted.completion());
        submitted.status().requireSuccess();
        image.texture.reset();
        assert(surface.present(acquired, {submitted.completion()}).success);
        submitted.completion()->wait().requireSuccess();
        std::puts(
            "clearProductionNegatives: invalidBarrier forgedAttachment nestedPass activeFinish repeatedEnd repeatedFinish hostFence abandonedState pendingPresent releasedImageOwner");
    }
};
} // namespace arp::tests
