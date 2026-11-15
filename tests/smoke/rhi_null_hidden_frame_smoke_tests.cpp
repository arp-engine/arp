#include "../fixtures/capability_override_device.h"
#include "../fixtures/generated_shader_package_fixture.h"
#include "../fixtures/original_command_typed_source_contract_fixture.h"
#include "../fixtures/original_whole_descriptor_write_fixture.h"
#include "rhi/backends/null/null_backend.h"
#include "rhi/gpu_swapchain.h"
#include "tests/fixtures/null_hidden_frame_fixture.h"

#include <array>
#include <cassert>
#include <cstdio>
#include <string>

#if defined(NDEBUG)
#error "Null hidden-frame smoke tests require active assertions"
#endif

namespace arp::test {
void verifyNullHiddenFrameContracts0();
void verifyNullHiddenFrameContracts1();
void verifyNullHiddenFrameContracts2();
void verifyNullHiddenFrameContracts3();
void verifyNullHiddenFrameContracts4();
} // namespace arp::test

int main()
{
    arp::test::verifyNullHiddenFrameContracts0();
    arp::test::verifyNullHiddenFrameContracts1();
    arp::test::verifyNullHiddenFrameContracts2();
    arp::test::verifyNullHiddenFrameContracts3();
    arp::test::verifyNullHiddenFrameContracts4();
    using namespace arp::rhi;
    {
        auto validator = createNullDevice();
        assert(validator);
        OriginalTargetMemoryIntervalObservation out;
        out.minimumBindingBytes = UINT64_MAX;
        out.stageMask = UINT32_MAX;
        const auto* id = validator->diagnoseOriginalTargetMemoryBufferInterval({1u, true},
            std::shared_ptr<ComputePipeline>{},
            std::shared_ptr<const OriginalCommandBufferLease>{},
            0u,
            0u,
            {2u, 0u, 4u},
            0u,
            out);
        assert(id && arp::core::StringView(id) == "RHI-ORIGINAL-TARGET-INTERVAL-NULL-VALIDATOR-ONLY"
            && !out.minimumBindingBytes && !out.stageMask && !out.range.sizeBytes);
    }

    arp::test::OriginalCommandTypedSourceContractFixture::verifyContract();
#if !defined(__EMSCRIPTEN__)
    arp::test::OriginalPipelineFullDefinitionFixture::verifyHost();
#endif
    arp::test::OriginalCommandTypedSourceContractFixture::verifyOriginalResources([]() {
        return createNullDevice();
    });

    auto device = createNullDevice();
    assert(device);
    arp::test::OriginalWholeDescriptorWriteFixture::verifyValidator(*device);
    {
        auto foreignDevice = createNullDevice();
        auto surface =
            device->createSwapchain({"BoundedSwapchain", {16u, 16u}, TextureFormat::Rgba8Unorm, 2u})
                .takeValue();
        const auto acquired = surface->acquireNextFrame();
        auto image = surface->acquiredImage(acquired);
        assert(image.success && image.texture);
        CommandEncoderDesc recording{"SwapchainOwnership"};
        recording.maxResourceOwners = 1u;
        auto foreign = foreignDevice->createCommandEncoder(recording).takeValue();
        assert(!foreign
                ->transition(
                    *image.texture, ResourceState::Undefined, ResourceState::ColorAttachment)
                .ok());
        auto local = device->createCommandEncoder(recording).takeValue();
        assert(local
                ->transition(
                    *image.texture, ResourceState::Undefined, ResourceState::ColorAttachment)
                .ok());
        local.reset();
        assert(image.texture->state() == ResourceState::Undefined);
        assert(surface->discardFrame(acquired).success);
    }

    const auto smokePackage = test::GeneratedShaderPackageFixture::nullHiddenFrame();
    const arp::test::NullHiddenFrameSmokeConfig config{
        "NullHiddenFrameSmoke", {320, 180}, TextureFormat::Bgra8Unorm, 2u, &smokePackage};
    {
        // Existing proxy forwards real Null work; failures must stop the runner
        // before later factories/commands, and release unpublished resources.
        auto inner = createNullDevice();
        arp::tests::CapabilityOverrideDevice failing(*inner, nullptr);
        arp::test::NullHiddenFrameFixture negative(failing);
        const auto allocated = inner->memoryStats().allocatedBytes;
        for (const auto label : std::array<std::string_view, 5>{"NullHiddenFrameSmokePipeline",
                 "NullHiddenFrameSmokeDescriptorArena",
                 "NullHiddenFrameSmokeFrameConstants",
                 "NullHiddenFrameSmokeIndices",
                 "NullHiddenFrameSmoke"}) {
            failing.failObjectCreation(label);
            const auto refused = negative.run(config);
            assert(!refused.success && refused.submittedFrameCount == 0u);
            assert(refused.diagnostics == "TEST-OBJECT-CREATE-FAILED");
            assert(!failing.objectCreationsAfterFailure()
                && inner->memoryStats().allocatedBytes == allocated
                && !inner->queue().submitCount());
            failing.failObjectCreation({});
        }
        failing.failCommandEncoderCreation(true);
        const auto encoderRefused = negative.run(config);
        assert(!encoderRefused.success
            && encoderRefused.diagnostics == "TEST-COMMAND-ENCODER-CREATE"
            && !inner->queue().submitCount());
        failing.failCommandEncoderCreation(false);
        using Point = arp::tests::CommandRecordFailure::Point;
        for (const auto point : {Point::RenderPipeline,
                 Point::RenderDescriptor,
                 Point::RenderPushConstants,
                 Point::Draw,
                 Point::RenderEnd}) {
            failing.failComputeRecording("HiddenBackbuffer", point);
            const auto refused = negative.run(config);
            assert(!refused.success && refused.submittedFrameCount == 0u);
            assert(failing.computeRecordingFailureStats().targetMatched
                && failing.computeRecordingFailureStats().failed && !inner->queue().submitCount());
            assert(inner->memoryStats().allocatedBytes == allocated);
        }
        failing.clearComputeRecordingFailure();
        const auto recovered = negative.run(config);
        assert(recovered.success && recovered.submittedFrameCount == 2u);
        assert(inner->memoryStats().allocatedBytes == allocated);
    }
    arp::test::NullHiddenFrameFixture runner(*device);
    const auto report = runner.run(config);

    if (!report.success) {
        std::fprintf(stderr, "Null hidden-frame smoke failed: %s\n", report.diagnostics.c_str());
        for (const auto& frame : report.frames) {
            std::fprintf(stderr,
                "  frame %llu: %s\n",
                static_cast<unsigned long long>(frame.frameSerial),
                frame.diagnostics.c_str());
        }
        return 1;
    }
    assert(report.backend == Backend::Null);
    assert(report.swapchainImageCount == 2u);
    assert(report.maxFramesInFlight == 2u);
    assert(report.frames.size() == 2u);
    assert(report.submittedFrameCount == 2u);
    assert(report.totalSubmittedCommandCount > 0u);
    assert(report.descriptorCompletenessValidated);
    assert(report.backendFallbacksHiddenFromUpperLayer);
    assert(!report.nativeHandleExposedToUpperLayer);
    assert(report.resourceStats.logicalFrameSlots == 2u);
    assert(report.resourceStats.transientResourceCount == 0u);
    assert(report.resourceStats.pendingDestroyCount == 0u);
    assert(report.resourceStats.backendFallbacksHiddenFromUpperLayer);
    assert(!report.resourceStats.nativeHandleExposedToUpperLayer);

    const RhiFrameContractValidator frameValidator({2});
    RenderOutputDesc output;
    output.color.label = "NullHiddenFrameSmokeBackbuffer";
    output.color.target = {9001};
    output.color.extent = {320, 180};
    output.color.format = TextureFormat::Bgra8Unorm;
    output.color.finalState = ResourceState::Present;
    output.presentFormat = TextureFormat::Bgra8Unorm;
    assert(frameValidator.validateRenderOutput(output).success);

    for (const auto& frame : report.frames) {
        assert(frame.frameSlot < 2u);
        assert(frame.submittedCommandCount > 0u);
        assert(frame.presentSucceeded);
        assert(frame.releaseStats.releasedCount == 1u);
        assert(frame.releaseStats.releasedBytes > 0u);
        assert(frame.diagnostics.empty());

        AcquiredFrame acquired;
        acquired.success = true;
        acquired.frameSerial = frame.frameSerial;
        acquired.frameIndex = frame.frameSlot;
        acquired.status = AcquireStatus::Acquired;
        assert(frameValidator.validateAcquireResult(acquired).success);

        PresentResult present;
        present.success = frame.presentSucceeded;
        present.frameSerial = frame.frameSerial;
        present.frameIndex = frame.frameSlot;
        present.status = PresentStatus::Presented;
        assert(frameValidator.validatePresentResult(acquired, present).success);

        SwapchainImageRef swapchainImage;
        swapchainImage.image = {9001 + frame.frameSlot};
        swapchainImage.imageIndex = frame.frameSlot;
        swapchainImage.frameSerial = frame.frameSerial;
        swapchainImage.extent = {320, 180};
        swapchainImage.format = TextureFormat::Bgra8Unorm;
        swapchainImage.state = ResourceState::Present;
        assert(frameValidator.validateSwapchainImage(swapchainImage).success);
    }

    return 0;
}
