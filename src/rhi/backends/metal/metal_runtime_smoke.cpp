#include "rhi/backends/metal/metal_runtime_smoke.h"

#include "core/diagnostics/diagnostic_builder.h"
#include "core/memory/cpu_allocator.h"
#include "rhi/backends/metal/metal_backend_objects.h"
#include "rhi/backends/metal/metal_native_runtime.h"

#include <array>
#include <cstring>
#include <utility>

namespace arp::rhi_metal {

namespace {

std::uint64_t hashBytes(const std::uint8_t* bytes, std::size_t count)
{
    std::uint64_t hash = 1469598103934665603ull;
    for (std::size_t index = 0; index < count; ++index) {
        hash ^= bytes[index];
        hash *= 1099511628211ull;
    }
    return hash == 0u ? 1u : hash;
}

MetalRhiAppleRuntimeSmokeReport failSmoke(
    MetalRhiAppleRuntimeSmokeReport report, std::string_view diagnostics)
{
    report.diagnostics.assign(diagnostics.data(), diagnostics.size());
    return report;
}

} // namespace

MetalRhiAppleRuntimeSmokeReport runMetalRhiAppleRuntimeSmoke(
    const MetalRhiAppleRuntimeSmokeDesc& desc)
{
    MetalRhiAppleRuntimeSmokeReport report;
    const auto runtime = describeMetalRhiNativeRuntimeBoundary();
    report.runtimeAvailable = runtime.runtimeAvailableOnThisPlatform;
    if (!report.runtimeAvailable) {
        report.diagnosticOnly = true;
        report.appleRuntimeHashPlatformGap = true;
        report.diagnostics = runtime.diagnostics.empty()
            ? "Metal RHI Apple runtime smoke requires an Apple Metal runtime"
            : runtime.diagnostics;
        arp::core::appendDiagnostic(report.diagnostics,
            "Metal screenshot/hash capture is a platform gap until Apple runtime is available");
        return report;
    }

    auto created = createMetalRhiDevice(desc.deviceDesc);
    if (!created) {
        return failSmoke(report, created.status().diagnosticIdView());
    }
    auto device = std::move(created).takeValue();
    report.publicDevicePathExercised = true;

    auto bufferCreation0 = device->createBuffer({
        "MetalRuntimeSmokeSource",
        256,
        rhi::ResourceUsage::CopySrc | rhi::ResourceUsage::CopyDst,
        rhi::MemoryUsage::CpuToGpu,
        rhi::ResourceState::CopySrc,
    });
    if (!bufferCreation0)
        return failSmoke(report, bufferCreation0.status().diagnosticIdView());
    auto source = std::move(bufferCreation0).takeValue();
    auto bufferCreation1 = device->createBuffer({
        "MetalRuntimeSmokeDestination",
        256,
        rhi::ResourceUsage::CopyDst | rhi::ResourceUsage::CopySrc,
        rhi::MemoryUsage::GpuToCpu,
        rhi::ResourceState::CopyDst,
    });
    if (!bufferCreation1)
        return failSmoke(report, bufferCreation1.status().diagnosticIdView());
    auto destination = std::move(bufferCreation1).takeValue();
    auto bufferCreation2 = device->createBuffer({
        "MetalRuntimeSmokeTextureReadback",
        2048,
        rhi::ResourceUsage::CopyDst,
        rhi::MemoryUsage::GpuToCpu,
        rhi::ResourceState::CopyDst,
    });
    if (!bufferCreation2)
        return failSmoke(report, bufferCreation2.status().diagnosticIdView());
    auto textureReadbackBuffer = std::move(bufferCreation2).takeValue();
    auto textureCreation0 = device->createTexture({
        "MetalRuntimeSmokeColor",
        {4, 4, 1},
        desc.colorFormat,
        rhi::TextureUsage::Sampled | rhi::TextureUsage::RenderAttachment
            | rhi::TextureUsage::CopySrc | rhi::TextureUsage::CopyDst,
        rhi::MemoryUsage::GpuOnly,
        rhi::ResourceState::CopyDst,
    });
    if (!textureCreation0)
        return failSmoke(report, textureCreation0.status().diagnosticIdView());
    auto texture = std::move(textureCreation0).takeValue();
    auto viewCreation = device->createTextureView(*texture,
        {
            "MetalRuntimeSmokeColorView",
            desc.colorFormat,
            rhi::TextureUsage::Sampled | rhi::TextureUsage::CopySrc | rhi::TextureUsage::CopyDst,
            rhi::TextureViewDimension::Texture2D,
            0,
            1,
            0,
            1,
            rhi::TextureAspect::Color,
        });
    if (!viewCreation)
        return failSmoke(report, viewCreation.status().diagnosticIdView());
    auto textureView = std::move(viewCreation).takeValue();
    auto samplerCreation = device->createSampler({
        "MetalRuntimeSmokeSampler",
        rhi::SamplerFilter::Linear,
        rhi::SamplerFilter::Linear,
        rhi::SamplerAddressMode::ClampToEdge,
        rhi::SamplerAddressMode::ClampToEdge,
        rhi::SamplerAddressMode::ClampToEdge,
    });
    if (!samplerCreation)
        return failSmoke(report, samplerCreation.status().diagnosticId());
    auto sampler = std::move(samplerCreation).takeValue();

    const auto sourcePayload = inspectMetalRhiNativePayload(*source);
    const auto destinationPayload = inspectMetalRhiNativePayload(*destination);
    const auto texturePayload = inspectMetalRhiNativePayload(*texture);
    const auto viewPayload = inspectMetalRhiNativePayload(*textureView);
    const auto samplerPayload = inspectMetalRhiNativePayload(*sampler);
    report.nativeBufferCreated =
        sourcePayload.nativeRuntimeBacked && destinationPayload.nativeRuntimeBacked;
    report.nativeTextureCreated = texturePayload.nativeRuntimeBacked;
    report.nativeTextureViewCreated = viewPayload.nativeRuntimeBacked;
    report.nativeSamplerCreated = samplerPayload.nativeRuntimeBacked;
    report.nativeResourceStatsObserved = report.nativeBufferCreated
        && inspectMetalRhiNativePayload(*textureReadbackBuffer).nativeRuntimeBacked
        && report.nativeTextureCreated && report.nativeTextureViewCreated
        && report.nativeSamplerCreated;
    report.nativeHandleExposedToUpperLayer = sourcePayload.nativeHandleExposedToUpperLayer
        || destinationPayload.nativeHandleExposedToUpperLayer
        || texturePayload.nativeHandleExposedToUpperLayer
        || viewPayload.nativeHandleExposedToUpperLayer
        || samplerPayload.nativeHandleExposedToUpperLayer;
    if (!report.nativeResourceStatsObserved) {
        return failSmoke(report, "Metal RHI Apple runtime smoke did not observe native resources");
    }

    std::array<std::uint8_t, 128> sourceBytes{};
    for (std::size_t index = 0; index < sourceBytes.size(); ++index) {
        sourceBytes[index] = static_cast<std::uint8_t>(index);
    }
    const auto wroteSource = device->writeBuffer(*source, sourceBytes.data(), sourceBytes.size());
    if (!wroteSource.ok()) {
        return failSmoke(report, wroteSource.diagnosticId());
    }
    std::array<std::uint8_t, 1024> textureBytes{};
    for (std::uint32_t row = 0; row < 4u; ++row) {
        for (std::uint32_t column = 0; column < 4u; ++column) {
            const auto offset =
                static_cast<std::size_t>(row) * 256u + static_cast<std::size_t>(column) * 4u;
            textureBytes[offset + 0u] = static_cast<std::uint8_t>(column * 17u);
            textureBytes[offset + 1u] = static_cast<std::uint8_t>(row * 31u);
            textureBytes[offset + 2u] = 0x7fu;
            textureBytes[offset + 3u] = 0xffu;
        }
    }

    rhi::CommandEncoderDesc recording{"MetalRuntimeSmokeCommands"};
    recording.maxStagingUploads = 1u;
    // Buffer-copy pair, texture/staging pair, and texture-view/readback trio.
    recording.maxResourceOwners = 2u + 2u + 3u;
    recording.maxStagingUploadMetadataBytes =
        rhi::CommandEncoderDesc::stagingUploadMetadataBytesRequired(recording.maxStagingUploads);
    auto objectCreation0 = device->createCommandEncoder(recording);
    if (!objectCreation0)
        return failSmoke(report, objectCreation0.status().diagnosticIdView());
    auto encoder = std::move(objectCreation0).takeValue();
    auto transfer = encoder->beginTransferPass({"MetalRuntimeSmokeBlit"});
    if (!transfer)
        return failSmoke(report, transfer.status().diagnosticIdView());
    const auto copied = transfer.value()->copyBufferToBuffer({
        source->id(),
        destination->id(),
        0,
        0,
        128,
    });
    if (!copied.ok())
        return failSmoke(report, copied.status().diagnosticIdView());
    const auto uploaded = transfer.value()->uploadTexture({
        "MetalRuntimeSmokeTextureUpload",
        textureView->id(),
        {4u, 4u, 1u},
        {0u, 0u, 0u},
        desc.colorFormat,
        256u,
        4u,
        0u,
        0u,
        {0u, 1u, 0u, 1u, rhi::TextureAspect::Color},
        {},
        textureBytes.data(),
        static_cast<std::uint32_t>(textureBytes.size()),
        rhi::StagingIntent::Upload,
        true,
    });
    if (!uploaded.ok())
        return failSmoke(report, uploaded.status().diagnosticIdView());
    const auto textureCopied = transfer.value()->copyTextureToBuffer({
        textureView->id(),
        textureReadbackBuffer->id(),
        {0u, 1u, 0u, 1u, rhi::TextureAspect::Color},
        512u,
        256u,
        4u,
        {4u, 4u, 1u},
    });
    if (!textureCopied.ok())
        return failSmoke(report, textureCopied.status().diagnosticIdView());
    const auto ended = transfer.value()->end();
    if (!ended.ok())
        return failSmoke(report, ended.status().diagnosticIdView());
    auto commands = encoder->finish();
    if (!commands) {
        return failSmoke(report,
            arp::core::pmr::String(
                commands.status().diagnosticIdView(), &arp::core::defaultCpuMemoryResource()));
    }
    if (desc.exerciseNativeSync) {
        auto objectCreation1 = device->createTimelineSemaphore();
        if (!objectCreation1)
            return failSmoke(report, objectCreation1.status().diagnosticIdView());
        auto timeline = std::move(objectCreation1).takeValue();
        report.nativeSyncPayloadCreated = true;

        const auto submitted =
            device->queue().submit(*commands.value(), nullptr, 0u, timeline.get(), 1u, nullptr);
        if (!submitted.success) {
            return failSmoke(report, submitted.diagnostics);
        }
        report.nativeSyncSignalSubmitObserved = true;
        if (const auto waited = timeline->hostWait(1u, 1'000'000'000u); !waited)
            return failSmoke(report, waited.diagnosticIdView());
        auto observed1 = timeline->getValue();
        if (!observed1)
            return failSmoke(report, observed1.status().diagnosticIdView());
        report.nativeSyncCompletedValue = std::move(observed1).takeValue();
        report.nativeSyncHostWaitObserved = report.nativeSyncCompletedValue >= 1u;
        if (!report.nativeSyncHostWaitObserved) {
            return failSmoke(
                report, "Metal RHI Apple runtime smoke native sync signal host wait timed out");
        }

        rhi::CommandEncoderDesc syncRecording{"MetalRuntimeSmokeSyncWaitCommands"};
        syncRecording.maxResourceOwners = 2u; // Source and destination buffer.
        auto objectCreation2 = device->createCommandEncoder(syncRecording);
        if (!objectCreation2)
            return failSmoke(report, objectCreation2.status().diagnosticIdView());
        auto syncEncoder = std::move(objectCreation2).takeValue();
        auto syncTransfer = syncEncoder->beginTransferPass({"MetalRuntimeSmokeSyncWaitBlit"});
        if (!syncTransfer)
            return failSmoke(report, syncTransfer.status().diagnosticIdView());
        const auto syncCopied = syncTransfer.value()->copyBufferToBuffer({
            source->id(),
            destination->id(),
            0,
            0,
            64,
        });
        if (!syncCopied.ok())
            return failSmoke(report, syncCopied.status().diagnosticIdView());
        const auto syncEnded = syncTransfer.value()->end();
        if (!syncEnded.ok())
            return failSmoke(report, syncEnded.status().diagnosticIdView());
        auto syncCommands = syncEncoder->finish();
        if (!syncCommands) {
            return failSmoke(report,
                arp::core::pmr::String(syncCommands.status().diagnosticIdView(),
                    &arp::core::defaultCpuMemoryResource()));
        }
        const auto chainedSubmit = device->queue().submit(
            *syncCommands.value(), timeline.get(), 1u, timeline.get(), 2u, nullptr);
        if (!chainedSubmit.success) {
            return failSmoke(report, chainedSubmit.diagnostics);
        }
        report.nativeSyncWaitSubmitObserved = true;
        if (const auto waited = timeline->hostWait(2u, 1'000'000'000u); !waited)
            return failSmoke(report, waited.diagnosticIdView());
        auto observed2 = timeline->getValue();
        if (!observed2)
            return failSmoke(report, observed2.status().diagnosticIdView());
        report.nativeSyncCompletedValue = std::move(observed2).takeValue();
        report.nativeSyncHostWaitObserved = report.nativeSyncCompletedValue >= 2u;
        if (!report.nativeSyncHostWaitObserved) {
            return failSmoke(
                report, "Metal RHI Apple runtime smoke native sync chained host wait timed out");
        }
    } else {
        const auto submitted = device->queue().submit(*commands.value());
        if (!submitted.success) {
            return failSmoke(report, submitted.diagnostics);
        }
    }
    device->waitIdle();

    std::array<std::uint8_t, 128> destinationBytes{};
    std::array<std::uint8_t, 1024> textureReadbackBytes{};
    std::pmr::string readbackDiagnostics;
    const bool bufferReadback = readMetalRhiNativeBuffer(metalRhiNativePayloadFor(*destination),
        destinationBytes.data(),
        destinationBytes.size(),
        0u,
        destination->desc().sizeBytes,
        readbackDiagnostics);
    if (!bufferReadback) {
        return failSmoke(report, readbackDiagnostics);
    }
    const bool textureReadback =
        readMetalRhiNativeBuffer(metalRhiNativePayloadFor(*textureReadbackBuffer),
            textureReadbackBytes.data(),
            textureReadbackBytes.size(),
            512u,
            textureReadbackBuffer->desc().sizeBytes,
            readbackDiagnostics);
    if (!textureReadback) {
        return failSmoke(report, readbackDiagnostics);
    }
    report.nativeBufferReadbackObserved =
        std::memcmp(destinationBytes.data(), sourceBytes.data(), sourceBytes.size()) == 0;
    report.nativeTextureReadbackObserved = true;
    for (std::uint32_t row = 0; row < 4u && report.nativeTextureReadbackObserved; ++row) {
        for (std::uint32_t column = 0; column < 4u; ++column) {
            const auto offset =
                static_cast<std::size_t>(row) * 256u + static_cast<std::size_t>(column) * 4u;
            if (std::memcmp(textureReadbackBytes.data() + offset, textureBytes.data() + offset, 4u)
                != 0) {
                report.nativeTextureReadbackObserved = false;
                break;
            }
        }
    }
    report.deterministicReadbackHash =
        hashBytes(textureReadbackBytes.data(), textureReadbackBytes.size());
    if (!report.nativeBufferReadbackObserved || !report.nativeTextureReadbackObserved) {
        return failSmoke(report, "Metal RHI Apple runtime smoke readback checksum mismatch");
    }

    const auto commandStats = inspectMetalRhiNativeCommandStats(*commands.value());
    report.nativeCommandBufferCreated = commandStats.nativeCommandBufferCreated;
    report.nativeBlitEncoderCreated = commandStats.nativeBlitEncoderCreated;
    report.nativeBlitCopyEncoded = commandStats.nativeBlitCopyEncoded;
    report.nativeCommandBufferFinished = commandStats.nativeCommandBufferFinished;
    report.nativeCommandStatsObserved = commandStats.nativeRuntimeBacked
        && report.nativeCommandBufferCreated && report.nativeBlitEncoderCreated
        && report.nativeBlitCopyEncoded && report.nativeCommandBufferFinished;
    report.nativeHandleExposedToUpperLayer =
        report.nativeHandleExposedToUpperLayer || commandStats.nativeHandleExposedToUpperLayer;

    const auto queueStats = inspectMetalRhiNativeQueueStats(device->queue());
    report.queueSubmitCount = queueStats.nativeQueueSubmitCount;
    report.nativeQueueSubmitObserved =
        queueStats.nativeRuntimeBacked && queueStats.nativeQueueSubmitCount >= 1u;
    report.nativeHandleExposedToUpperLayer =
        report.nativeHandleExposedToUpperLayer || queueStats.nativeHandleExposedToUpperLayer;

    auto objectCreation3 = device->createSwapchain({
        desc.surfaceName,
        desc.extent,
        desc.colorFormat,
        2,
    });
    if (!objectCreation3)
        return failSmoke(report, objectCreation3.status().diagnosticIdView());
    auto swapchain = std::move(objectCreation3).takeValue();
    auto frame = swapchain->acquireNextFrame();
    const auto presented = frame.success
        ? swapchain->present(frame)
        : rhi::makePresentFailureResult(
              "Metal runtime smoke present skipped because acquire failed",
              frame.frameSerial,
              frame.frameIndex);
    const auto resized = desc.exerciseResize
        ? swapchain->resize({desc.extent.width + 1u, desc.extent.height + 1u})
        : rhi::SwapchainLifecycleResult{true, "", true, true, false, false, desc.extent};
    const auto layerLost = desc.exerciseLifecycle
        ? swapchain->setSurfaceAvailable(false)
        : rhi::SwapchainLifecycleResult{true, "", true, true, false, false, desc.extent};

    const auto swapchainStats = inspectMetalRhiNativeSwapchainStats(*device);
    report.nativeDrawableAcquireObserved =
        frame.success && swapchainStats.nativeDrawableAcquireCount >= 1u;
    report.nativeDrawablePresentObserved =
        presented.success && swapchainStats.nativeDrawablePresentCount >= 1u;
    report.nativeResizeObserved =
        resized.success && (!desc.exerciseResize || swapchainStats.nativeResizeCount >= 1u);
    report.nativeLifecycleObserved = layerLost.success
        && (!desc.exerciseLifecycle
            || (layerLost.releaseSurfaceResources && !layerLost.acquireAllowed
                && swapchainStats.layerLossCount >= 1u && swapchainStats.backgroundPauseCount >= 1u
                && swapchainStats.memoryWarningCount >= 1u));
    report.boundedFrameSlotCount = swapchainStats.boundedFrameSlotCount;
    report.nativeHandleExposedToUpperLayer =
        report.nativeHandleExposedToUpperLayer || swapchainStats.nativeHandleExposedToUpperLayer;

    report.success = report.publicDevicePathExercised && report.nativeResourceStatsObserved
        && report.nativeBufferReadbackObserved && report.nativeTextureReadbackObserved
        && report.nativeCommandStatsObserved && report.nativeQueueSubmitObserved
        && (!desc.exerciseNativeSync
            || (report.nativeSyncPayloadCreated && report.nativeSyncSignalSubmitObserved
                && report.nativeSyncWaitSubmitObserved && report.nativeSyncHostWaitObserved))
        && report.nativeDrawableAcquireObserved && report.nativeDrawablePresentObserved
        && report.nativeResizeObserved && report.nativeLifecycleObserved
        && report.boundedFrameSlotCount == 2u && !report.nativeHandleExposedToUpperLayer;
    if (!report.success && report.diagnostics.empty()) {
        report.diagnostics = "Metal RHI Apple runtime smoke did not observe all native telemetry";
    }
    // Present telemetry is not an observation of rendered output pixels.
    return report;
}

} // namespace arp::rhi_metal
