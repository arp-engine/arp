#include "core/memory/cpu_allocator.h"
#include "renderer/rhi_production_frame.h"
#include "rhi/backends/null/null_backend.h"
#include "tests/fixtures/capability_override_device.h"
#include "tests/fixtures/submission_outcome_queue.h"

#include <cassert>
#include <cstdio>
#include <string>
#include <string_view>

namespace {

arp::renderer::RendererRhiDrawPlanDesc makeMinimalScenePass()
{
    arp::renderer::RendererRhiDrawPlanDesc pass;
    pass.name = "MinimalProductionScene";
    pass.workKind = arp::renderer::RendererRhiWorkKind::Scene;
    pass.frameSlot = 1;
    pass.drawCommandCount = 2;
    // Explicit plan records for the clear sample's two authored visual roles
    // (18-vertex scene object and 6-vertex sprite). Counts alone are rejected.
    pass.drawCommands.push_back({18, 1, 0, 0, 0});
    pass.drawCommands.push_back({6, 1, 0, 0, 0});
    // SceneRuntimeDemoPushConstants in shaders/samples/clear.slang is float4.
    pass.pushConstantSizeBytes = 16;
    pass.pipelinePushConstantCapacityBytes = 16;
    pass.pipelineLayoutName = "MinimalProductionPipelineLayout";
    pass.expectedPipelineLayoutName = "MinimalProductionPipelineLayout";
    pass.descriptorSetCount = 1;
    pass.descriptorLayoutNameCount = 1;
    pass.descriptorLayoutNames[0] = "MinimalProductionFrameSet";
    pass.requiredMaterialResourceCount = 1;
    pass.materialResourceCount = 1;
    return pass;
}

arp::renderer::RendererRhiFramePlanDesc makeMinimalProductionFrame()
{
    arp::renderer::RendererRhiFramePlanDesc frame;
    frame.frameSlot = 1;
    frame.drawPlans.push_back(makeMinimalScenePass());
    return frame;
}

void submissionDispositionAndCompletion()
{
    using namespace arp;
    for (bool accepted : {false, true}) {
        auto inner = rhi::createNullDevice();
        tests::CapabilityOverrideDevice device(*inner, nullptr);
        tests::SubmissionOutcomeQueue queue(inner->queue());
        queue.reject = !accepted;
        queue.failAfterAcceptance = accepted;
        device.overrideQueue(&queue);
        renderer::RendererRhiProductionFramePath path;
        assert(path.prepare(makeMinimalProductionFrame(), device).success);
        const auto before = queue.submitCount();
        const auto report = path.submit(device);
        assert(!report.success && report.rhiCommandEncoded);
        assert(report.rhiQueueSubmitted == accepted);
        assert(queue.submitCount() == before + (accepted ? 1u : 0u));
        assert(bool(report.completion) == accepted);
        assert((report.submittedCommandCount > 0u) == accepted);
        assert(report.diagnostics
            == (accepted ? "test-post-submit-report-failed" : "test-submit-rejected"));
        if (accepted) {
            assert(report.completion->kind() == rhi::GpuCompletionKind::Validator);
            assert(report.completion->completed());
        }
    }
}

void preparationPreservesResourceFailure()
{
    using namespace arp;
    auto inner = rhi::createNullDevice();
    tests::CapabilityOverrideDevice device(*inner, nullptr);
    device.failBufferCreation("RendererRhiProductionFrameFrameConstants");
    renderer::RendererRhiProductionFramePath path;
    const auto report = path.prepare(makeMinimalProductionFrame(), device);
    assert(!report.success && !report.rhiResourceCreated);
    assert(report.diagnostics == "TEST-BUFFER-CREATE-FAILED");
    assert(device.bufferCreateAttempts() == 1u && !device.queue().submitCount());
}

void recordingReservationsRejectBeforeSubmit()
{
    using namespace arp;
    auto inner = rhi::createNullDevice();
    tests::CapabilityOverrideDevice device(*inner, nullptr);
    renderer::RendererRhiProductionFramePath path;
    assert(path.prepare(makeMinimalProductionFrame(), device).success);
    device.limitCommandRecording(0u, {});
    const auto commands = path.submit(device);
    assert(!commands.success && commands.diagnostics == "RHI-RECORDING-COMMAND-CAPACITY");
    assert(!commands.rhiQueueSubmitted && !commands.completion);
    device.limitCommandRecording({}, 0u);
    const auto owners = path.submit(device);
    assert(!owners.success && owners.diagnostics == "RHI-RECORDING-RESOURCE-OWNER-CAPACITY");
    assert(!owners.rhiQueueSubmitted && !owners.completion);
    assert(inner->queue().submitCount() == 0u);
    device.limitCommandRecording({}, {});
    const auto retry = path.submit(device);
    assert(retry.success && retry.completion && inner->queue().submitCount() == 1u);
}

void recordingStopsAtStaleDescriptors()
{
    using namespace arp;

    class Device final : public tests::CapabilityOverrideDevice {
    public:
        explicit Device(rhi::GpuDevice& inner)
            : CapabilityOverrideDevice(inner, nullptr), inner_(inner)
        {}

        rhi::DescriptorArena* arena = nullptr;

    private:
        rhi::Result<core::UniquePtr<rhi::DescriptorArena>> executeDescriptorArenaCreation(
            const rhi::DescriptorArenaDesc& desc) override
        {
            auto result = inner_.createDescriptorArena(desc);
            if (result)
                arena = result.value().get();
            return result;
        }

        rhi::GpuDevice& inner_;
    };

    auto inner = rhi::createNullDevice();
    Device device(*inner);
    renderer::RendererRhiProductionFramePath path;
    assert(path.prepare(makeMinimalProductionFrame(), device).success && device.arena);
    device.arena->reset().requireSuccess();
    const auto submissions = device.queue().submitCount();
    const auto report = path.submit(device);
    assert(!report.success && !report.rhiQueueSubmitted && !report.completion);
    assert(!report.drawCommandCount && !report.renderPassCount && !report.submittedCommandCount);
    assert(device.queue().submitCount() == submissions);
    assert(report.diagnostics == "descriptor set bind rejected after descriptor arena reset");

    device.failCommandEncoderCreation(true);
    const auto creation = path.submit(device);
    assert(!creation.success && creation.diagnostics == "TEST-COMMAND-ENCODER-CREATE");
    assert(!creation.rhiQueueSubmitted && !creation.completion);
}

} // namespace

int main()
{
    recordingReservationsRejectBeforeSubmit();
    using namespace arp::renderer;
    using namespace arp::rhi;

    auto device = createNullDevice();
    assert(device);

    RendererRhiProductionFramePath path({
        "MinimalProductionRendererPath",
        {640, 360, 1},
        TextureFormat::Bgra8Unorm,
        {2, 4, 4, 2},
        8,
    });

    const auto prepared = path.prepare(makeMinimalProductionFrame(), *device);
    if (!prepared.success)
        std::fprintf(stderr, "Production frame preparation: %s\n", prepared.diagnostics.c_str());
    assert(prepared.success);
    assert(prepared.productionRendererPath);
    assert(prepared.usedRhiGpuDevice);
    assert(prepared.rendererFramePlanAccepted);
    assert(prepared.rhiResourceCreated);
    assert(prepared.rhiPipelineCreated);
    assert(prepared.rhiDescriptorCreated);
    assert(prepared.rhiDescriptorWritten);
    assert(prepared.shaderPackageValidated);
    assert(!prepared.removedModuleRouteUsed);
    assert(!prepared.nativeHandleExposedToUpperLayer);

    const auto submitted = path.submit(*device);
    assert(submitted.success);
    assert(submitted.productionRendererPath);
    assert(submitted.usedRhiGpuDevice);
    assert(submitted.resourcesPreparedBeforeSubmit);
    assert(submitted.pipelinePreparedBeforeSubmit);
    assert(submitted.descriptorsPreparedBeforeSubmit);
    assert(!submitted.pipelineCreatedDuringSubmit);
    assert(!submitted.resourceAllocatedDuringSubmit);
    assert(submitted.rhiCommandEncoded);
    assert(submitted.rhiQueueSubmitted);
    assert(!submitted.removedModuleRouteUsed);
    assert(!submitted.nativeHandleExposedToUpperLayer);
    assert(submitted.renderPassCount == 1u);
    assert(submitted.drawCommandCount == 2u);
    assert(submitted.submittedCommandCount >= 6u);
    assert(submitted.completion && submitted.completion->completed());

    RendererRhiProductionFramePath unpreparedPath;
    const auto unprepared = unpreparedPath.submit(*device);
    assert(!unprepared.success);
    assert(
        unprepared.diagnostics == "renderer RHI production frame requires an owned color target");
    assert(!unprepared.removedModuleRouteUsed);

    submissionDispositionAndCompletion();
    preparationPreservesResourceFailure();
    recordingStopsAtStaleDescriptors();
    return 0;
}
