#pragma once

#include "rhi/backends/vulkan/vulkan_backend_objects.h"
#include "rhi/frontend/memory/memory_shutdown_drain.h"

#include <cassert>
#include <chrono>
#include <cstring>

namespace arp::tests {
using namespace rhi;
using namespace rhi_vulkan;

// Queue a real ordered transfer behind an unsignaled native timeline. The
// following upload must stay pending; release the gate before any assertion
// about observations to keep a failing fixture from stranding native work.
struct VulkanTransferGate {
    core::UniquePtr<GpuBuffer> source, destination;
    core::UniquePtr<GpuTimelineSemaphore> timeline;
    core::UniquePtr<CommandBuffer> commands;

    explicit VulkanTransferGate(GpuDevice& device)
    {
        source = device
                     .createBuffer({"IndexUpload.Gate.Source",
                         4u,
                         ResourceUsage::CopySrc,
                         MemoryUsage::CpuToGpu,
                         ResourceState::CopySrc})
                     .takeValue();
        destination = device
                          .createBuffer({"IndexUpload.Gate.Destination",
                              4u,
                              ResourceUsage::CopyDst,
                              MemoryUsage::GpuOnly,
                              ResourceState::CopyDst})
                          .takeValue();
        const std::uint32_t zero = 0u;
        assert(device.writeBuffer(*source, &zero, sizeof(zero)));
        auto encoder = device.createCommandEncoder({"IndexUpload.Gate"}).takeValue();
        auto pass = encoder->beginTransferPass({"IndexUpload.Gate"}).takeValue();
        assert(pass->copyBufferToBuffer({source->id(), destination->id(), 0u, 0u, 4u}));
        assert(pass->end());
        pass.reset();
        commands = encoder->finish().takeValue();
        timeline = device.createTimelineSemaphore(0u).takeValue();
        const auto result = device.queue().submit(*commands, timeline.get(), 1u, nullptr, 0u);
        assert(result.accepted() && result.success);
    }

    void release() { timeline->signal(1u).requireSuccess(); }
};

inline void drainTransferFixture(GpuDevice& device)
{
    semantics::ShutdownDrainRequest request;
    request.deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    assert(device.drainForShutdown(request).completed());
}

inline void verifyTransferFixtureBytes(GpuDevice& device,
    GpuBuffer& buffer,
    core::ArrayView<std::uint8_t> expected,
    ResourceAccess previousAccess = ResourceAccess::IndexRead)
{
    auto readback = device
                        .createBuffer({"IndexUpload.Readback",
                            expected.size(),
                            ResourceUsage::CopyDst,
                            MemoryUsage::GpuToCpu,
                            ResourceState::CopyDst})
                        .takeValue();
    auto encoder = device.createCommandEncoder({"IndexUpload.Readback"}).takeValue();
    ResourceBarrierDesc barrier;
    barrier.resource = buffer.id();
    barrier.before = ResourceState::ShaderRead;
    barrier.after = ResourceState::CopySrc;
    barrier.sourceStages = PipelineStage::VertexInput;
    barrier.destinationStages = PipelineStage::Transfer;
    barrier.sourceAccess = previousAccess;
    barrier.destinationAccess = ResourceAccess::TransferRead;
    assert(encoder->transition(buffer, barrier));
    auto pass = encoder->beginTransferPass({"IndexUpload.Readback"}).takeValue();
    assert(pass->copyBufferToBuffer({buffer.id(), readback->id(), 0u, 0u, expected.size()}));
    assert(pass->end());
    pass.reset();
    auto commands = encoder->finish().takeValue();
    const auto submitted = device.queue().submit(*commands);
    assert(submitted.success);
    drainTransferFixture(device);
    assert(submitted.completion()->completed());
    core::pmr::String diagnostic;
    const auto native = vulkanRhiNativePayload(*readback);
    assert(native && native->backendInvalidateMappedRead(0u, expected.size(), diagnostic));
    assert(std::memcmp(native->backendMappedData(), expected.data(), expected.size()) == 0);
}

} // namespace arp::tests
