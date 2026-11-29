#include "rhi/backends/webgpu/webgpu_device.h"

#include "core/diagnostics/diagnostic_builder.h"
#include "core/memory/cpu_allocator.h"
#include "rhi/backends/null/dummy_sync.h"
#include "rhi/backends/webgpu/webgpu_allocator.h"
#include "rhi/backends/webgpu/webgpu_backend_objects.h"
#include "rhi/backends/webgpu/webgpu_native_cold_texture.h"
#include "rhi/backends/webgpu/webgpu_native_idle.h"
#include "rhi/backends/webgpu/webgpu_native_payloads.h"
#include "rhi/backends/webgpu/webgpu_native_runtime.h"
#include "rhi/backends/webgpu/webgpu_original_geometry_content.h"
#include "rhi/backends/webgpu/webgpu_original_observed_native_loss.h"
#include "rhi/backends/webgpu/webgpu_owned_texture_readback_context.h"
#include "rhi/backends/webgpu/webgpu_pipeline_preparation.h"
#include "rhi/backends/webgpu/webgpu_query_pool.h"
#include "rhi/backends/webgpu/webgpu_staging_upload_pool.h"
#include "rhi/backends/webgpu/webgpu_transfer_retention.h"
#include "rhi/frontend/command/command_recorded_state.h"
#include "rhi/frontend/device/device_validation.h"
#include "rhi/frontend/device/fallback_planner.h"
#include "rhi/frontend/memory/buffer_placement.h"
#include "rhi/frontend/memory/memory_physical_budget_ledger.h"
#include "rhi/frontend/memory/memory_shutdown_drain.h"
#include "rhi/frontend/pipeline/pipeline_lowering_input.h"
#include "rhi/frontend/resource/resource_device_validation.h"
#include "rhi/frontend/transfer/cold_texture_initialization.h"
#include "rhi/frontend/transfer/transfer_readback_borrowed_retirement.h"
#include "rhi/gpu_descriptors.h"
#include "rhi/gpu_extensions.h"
#include "rhi/gpu_pipeline.h"
#include "rhi/semantics/device_idle_lowering.h"
#include "rhi/semantics/native_backend_capabilities.h"
#include "rhi/semantics/native_pipeline_state_lowering.h"
#include "rhi/semantics/webgpu_canvas_lifecycle_bridge.h"

#include <iostream>
#include <limits>
#include <new>
#include <utility>

#if defined(__EMSCRIPTEN__)
#include <emscripten/emscripten.h>
#endif

namespace arp::rhi_webgpu {

namespace {

WebGpuPushConstantBudget resolvePushConstantBudget(const WebGpuRhiDeviceDesc& desc)
{
    WebGpuPushConstantBudget budget;
    budget.declaredWorkloadByteBudget = desc.pushConstantDeclaredWorkloadByteBudget != 0u
        ? desc.pushConstantDeclaredWorkloadByteBudget
        : desc.pushConstantUploadRingByteCapacity;
    budget.uniformOffsetAlignment = desc.runtimeProfile.limits.uniformBufferOffsetAlignment;
    if (budget.declaredWorkloadByteBudget == 0u || budget.uniformOffsetAlignment == 0u
        || (budget.uniformOffsetAlignment & (budget.uniformOffsetAlignment - 1u)) != 0u) {
        return budget;
    }
    const auto alignment = static_cast<std::uint64_t>(budget.uniformOffsetAlignment);
    const auto requested = static_cast<std::uint64_t>(budget.declaredWorkloadByteBudget);
    const auto rounded = (requested + alignment - 1u) & ~(alignment - 1u);
    if (rounded > std::numeric_limits<std::uint32_t>::max()) {
        budget.ringByteCapacity = 0u;
        return budget;
    }
    budget.ringByteCapacity = static_cast<std::uint32_t>(rounded);
    return budget;
}

bool isRuntimePromotedFromProbe(const WebGpuRhiDeviceDesc& desc)
{
    return desc.runtimeProfile.status == rhi::WebGpuRuntimeProfileStatus::PlatformValidated
        && desc.capabilityContract.queriedFromNativeDevice
        && desc.capabilityContract.queriedExtendedFeatures;
}

bool hasFeature(const rhi::semantics::NativeBackendCapabilityContract& contract,
    rhi::semantics::NativeBackendFeature feature)
{
    return rhi::semantics::hasNativeFeature(contract, feature);
}

bool hasResourceUsage(rhi::ResourceUsage usage, rhi::ResourceUsage flag)
{
    return static_cast<std::uint32_t>(usage & flag) != 0u;
}

bool hasTextureUsage(rhi::TextureUsage usage, rhi::TextureUsage flag)
{
    return static_cast<std::uint32_t>(usage & flag) != 0u;
}

bool validateWebGpuBufferCapability(const rhi::BufferDesc& desc,
    const rhi::semantics::NativeBackendCapabilityContract& contract,
    std::pmr::string& diagnostic)
{
    if (hasResourceUsage(desc.usage, rhi::ResourceUsage::StorageBuffer)
        && !hasFeature(contract, rhi::semantics::NativeBackendFeature::StorageBufferBinding)) {
        diagnostic = "WebGPU RHI storage-buffer creation requires "
                     "StorageBufferBinding capability";
        return false;
    }
    return true;
}

bool validateWebGpuTextureCapability(const rhi::TextureDesc& desc,
    const rhi::semantics::NativeBackendCapabilityContract& contract,
    std::pmr::string& diagnostic)
{
    const bool blockCompressed = desc.format == rhi::TextureFormat::Bc1Unorm
        || desc.format == rhi::TextureFormat::Bc3Unorm
        || desc.format == rhi::TextureFormat::Bc7Unorm
        || desc.format == rhi::TextureFormat::Bc7UnormSrgb;
    if (blockCompressed && hasTextureUsage(desc.usage, rhi::TextureUsage::Storage)) {
        diagnostic = "WebGPU RHI block-compressed textures cannot use "
                     "Storage usage";
        return false;
    }
    if (blockCompressed
        && !hasFeature(contract, rhi::semantics::NativeBackendFeature::TextureCompressionBc)) {
        diagnostic = "WebGPU RHI BC texture creation requires "
                     "TextureCompressionBc capability";
        return false;
    }
    if (!hasTextureUsage(desc.usage, rhi::TextureUsage::Storage)) {
        return true;
    }
    if (!hasFeature(contract, rhi::semantics::NativeBackendFeature::StorageTextureBinding)) {
        diagnostic = "WebGPU RHI storage-texture creation requires "
                     "StorageTextureBinding capability";
        return false;
    }
    if (desc.format == rhi::TextureFormat::Rg16Float
        && !hasFeature(contract, rhi::semantics::NativeBackendFeature::Rg16FloatStorageTexture)) {
        diagnostic = "WebGPU RHI Rg16Float storage-texture creation requires "
                     "Rg16FloatStorageTexture capability";
        return false;
    }
    if (desc.format == rhi::TextureFormat::Rgba16Float
        && !hasFeature(contract, rhi::semantics::NativeBackendFeature::Rgba16FloatStorageTexture)) {
        diagnostic = "WebGPU RHI Rgba16Float storage-texture creation requires "
                     "Rgba16FloatStorageTexture capability";
        return false;
    }
    return true;
}

bool validateWebGpuCapabilityContract(const WebGpuRhiDeviceDesc& desc, std::pmr::string& diagnostic)
{
    const auto& profile = desc.runtimeProfile;
    const auto& contract = desc.capabilityContract;
    const bool platformValidated =
        profile.status == rhi::WebGpuRuntimeProfileStatus::PlatformValidated;

    const auto expected = [platformValidated](bool profileFact) {
        return platformValidated && profileFact;
    };
    const auto requireExact =
        [&](rhi::semantics::NativeBackendFeature feature, bool profileFact, const char* label) {
            const bool contractFact = hasFeature(contract, feature);
            if (contractFact != expected(profileFact)) {
                diagnostic = "WebGPU RHI capability contract mismatch for ";
                diagnostic += label;
                return false;
            }
            return true;
        };

    if (!requireExact(rhi::semantics::NativeBackendFeature::ComputeDispatch,
            profile.optionalFeatures.computeDispatch,
            "ComputeDispatch")
        || !requireExact(rhi::semantics::NativeBackendFeature::StorageTextureBinding,
            profile.optionalFeatures.storageTextureBinding,
            "StorageTextureBinding")
        || !requireExact(rhi::semantics::NativeBackendFeature::Rg16FloatStorageTexture,
            profile.optionalFeatures.rg16FloatStorage,
            "Rg16FloatStorageTexture")
        || !requireExact(rhi::semantics::NativeBackendFeature::Rgba16FloatStorageTexture,
            profile.optionalFeatures.rgba16FloatStorage,
            "Rgba16FloatStorageTexture")
        || !requireExact(rhi::semantics::NativeBackendFeature::StorageBufferBinding,
            profile.optionalFeatures.storageBuffer,
            "StorageBufferBinding")
        || !requireExact(rhi::semantics::NativeBackendFeature::TextureCompressionBc,
            profile.optionalFeatures.textureCompressionBc,
            "TextureCompressionBc")
        || !requireExact(rhi::semantics::NativeBackendFeature::StructuredStorageBufferPair,
            profile.optionalFeatures.structuredStorageBufferPair,
            "StructuredStorageBufferPair")
        || !requireExact(rhi::semantics::NativeBackendFeature::TimestampQueries,
            profile.optionalFeatures.timestampQuery,
            "TimestampQueries")
        || !requireExact(rhi::semantics::NativeBackendFeature::IndirectDraw, true, "IndirectDraw")
        || !requireExact(
            rhi::semantics::NativeBackendFeature::DescriptorIndexing, false, "DescriptorIndexing")
        || !requireExact(rhi::semantics::NativeBackendFeature::SeparatePassSubpassInputAttachment,
            true,
            "SeparatePassSubpassInputAttachment")
        || !requireExact(
            rhi::semantics::NativeBackendFeature::RenderBundles, true, "RenderBundles")) {
        return false;
    }

    for (const auto feature : contract.optionalFeatures) {
        if (feature != rhi::semantics::NativeBackendFeature::TimestampQueries
            || !hasFeature(contract, feature)) {
            diagnostic = "WebGPU RHI capability contract contains an invalid "
                         "optional feature declaration";
            return false;
        }
    }

    for (const auto feature : contract.features) {
        const bool allowed = feature == rhi::semantics::NativeBackendFeature::RuntimeLimits
            || feature == rhi::semantics::NativeBackendFeature::OptionalRuntimeFeatures
            || feature == rhi::semantics::NativeBackendFeature::ComputeDispatch
            || feature == rhi::semantics::NativeBackendFeature::StorageTextureBinding
            || feature == rhi::semantics::NativeBackendFeature::Rg16FloatStorageTexture
            || feature == rhi::semantics::NativeBackendFeature::Rgba16FloatStorageTexture
            || feature == rhi::semantics::NativeBackendFeature::StorageBufferBinding
            || feature == rhi::semantics::NativeBackendFeature::TextureCompressionBc
            || feature == rhi::semantics::NativeBackendFeature::StructuredStorageBufferPair
            || feature == rhi::semantics::NativeBackendFeature::IndirectDraw
            || feature == rhi::semantics::NativeBackendFeature::DescriptorIndexing
            || feature == rhi::semantics::NativeBackendFeature::SeparatePassSubpassInputAttachment
            || feature == rhi::semantics::NativeBackendFeature::TimestampQueries
            || feature == rhi::semantics::NativeBackendFeature::RenderBundles;
        if (!allowed) {
            diagnostic = "WebGPU RHI capability contract contains unsupported "
                         "native feature";
            return false;
        }
    }
    return true;
}

void publishWebGpuDeviceDiagnostic(const char* kind, const char* detail)
{
#if defined(__EMSCRIPTEN__)
    EM_ASM(
        {
            // clang-format off
            if (typeof document !== 'undefined' && document.body) {
                document.body.dataset.woccWebgpuResourceDiagnostic =
                    UTF8ToString($0) + ':' + UTF8ToString($1);
            }
            // clang-format on
        },
        kind,
        detail);
#else
    (void)kind;
    (void)detail;
#endif
}

WebGpuRhiStagingUploadPoolDesc uploadStagingPoolDescFor(const WebGpuRhiDeviceDesc& desc)
{
    // Transfer staging has its own workload-owned bounded budget and must not
    // reuse the push-constant ring capacity. Zero remains zero: the backend
    // must not invent a transfer budget from policy defaults.
    WebGpuRhiStagingUploadPoolDesc pool{
        desc.label.empty() ? "WebGpuUploadStaging" : desc.label + "UploadStaging",
        desc.uploadStagingByteCapacity,
        // Upload row pitches and buffer offsets use the WebGPU 256-byte
        // alignment contract.
        256,
        true,
    };
    pool.metadata = desc.uploadStagingMetadata;
    return pool;
}

platform::PlatformLifecycleEvent platformEventFor(WebGpuRhiCanvasEvent event)
{
    switch (event) {
    case WebGpuRhiCanvasEvent::Resize:
        return platform::PlatformLifecycleEvent::Resize;
    case WebGpuRhiCanvasEvent::SurfaceLost:
        return platform::PlatformLifecycleEvent::SurfaceLost;
    case WebGpuRhiCanvasEvent::HiddenTab:
        return platform::PlatformLifecycleEvent::EnterBackground;
    case WebGpuRhiCanvasEvent::VisibleTab:
        return platform::PlatformLifecycleEvent::EnterForeground;
    }
    return platform::PlatformLifecycleEvent::Resize;
}

class WebGpuRhiQueue final : public rhi::GpuQueue {

public:
    rhi::GpuQueueRole role() const override { return rhi::GpuQueueRole::Graphics; }

    explicit WebGpuRhiQueue(std::shared_ptr<WebGpuNativeCommandStats> commandStats)
        : commandStats_(std::move(commandStats))
    {}

    rhi::SubmitResult executeSubmit(const rhi::CommandBuffer& commandBuffer) override
    {
        return executeSubmit(commandBuffer, nullptr, 0u, nullptr, 0u, nullptr);
    }

    rhi::SubmitResult executeSubmit(
        const rhi::CommandBuffer& commandBuffer, rhi::GpuFence* signalFence) override
    {
        return executeSubmit(commandBuffer, nullptr, 0u, nullptr, 0u, signalFence);
    }

    rhi::SubmitResult executeSubmit(const rhi::CommandBuffer& commandBuffer,
        rhi::GpuTimelineSemaphore* waitSemaphore,
        uint64_t waitValue,
        rhi::GpuTimelineSemaphore* signalSemaphore,
        uint64_t signalValue,
        rhi::GpuFence* signalFence) override
    {
        if (signalFence)
            return rhi::SubmitResult::rejected(
                rhi::Status::failure("RHI-WEBGPU-PUBLIC-FENCE-RESOURCE-GRAPH-UNAVAILABLE"));
        auto prototype = webGpuNativePayloadFor(commandBuffer);
        if (prototype && prototype->commandBatchPrepared()) {
            if (prototype->commandBatchSubmitted())
                return rhi::SubmitResult::rejected(
                    rhi::Status::failure("RHI-PROTOTYPE-BATCH-ONE-SHOT-SUBMISSION"), 0);
            if (waitSemaphore || signalSemaphore)
                return rhi::SubmitResult::rejected(
                    rhi::Status::failure("RHI-PROTOTYPE-BATCH-TIMELINE-UNSUPPORTED"), 0);
            core::pmr::String diagnostics;
            const bool success =
                prototype->submitCommandBatch(prototype, commandStats_, diagnostics);
            const bool accepted = prototype->commandBatchSubmitted();
            if (accepted) {
                ++submitCount_;
                markWebGpuRhiCommandBufferSubmitted(commandBuffer);
                if (!rhi::acceptRecordedCommandOwnership(commandBuffer))
                    return rhi::SubmitResult::accepted(prototype->commandBatchCompletion(),
                        commandBuffer.commandCount(),
                        rhi::Status::failure("RHI-PROTOTYPE-BATCH-RECORDED-OWNERSHIP"));
            }
            const auto status =
                success ? rhi::Status::success() : rhi::Status::failure(diagnostics);
            return accepted
                ? rhi::SubmitResult::accepted(
                      prototype->commandBatchCompletion(), commandBuffer.commandCount(), status)
                : rhi::SubmitResult::rejected(status, commandBuffer.commandCount());
        }
        // WebGPU core has no queue-side timeline wait/signal primitive. A
        // callback completion state cannot satisfy the L2 ordering contract;
        // reject both timeline directions before native submission.
        if (waitSemaphore || signalSemaphore) {
            (void)waitValue;
            (void)signalValue;
            return rhi::SubmitResult::rejected(
                rhi::Status::failure(
                    "WebGPU RHI timeline synchronization is unsupported by WebGPU core"),
                0);
        }
        // No original general command graph/envelope exists yet. Reject before
        // fence reset, native work or recorded ownership/counter mutation.
        return rhi::SubmitResult::rejected(
            rhi::Status::failure(webGpuGenericCompletionResourceGraphDiagnostic),
            commandBuffer.commandCount());
    }

    std::uint32_t submitCount() const override { return submitCount_; }

private:
    std::shared_ptr<WebGpuNativeCommandStats> commandStats_;
    std::uint32_t submitCount_ = 0;
};

class WebGpuTextureReadbackExtensionImpl final
    : public rhi::RetiredTextureReadbackExtension<rhi::Backend::WebGPU> {};

} // namespace

class WebGpuRhiDevice final : public rhi::GpuDevice, public rhi::ColdTextureInitializationBackend {
public:
    rhi::Result<core::UniquePtr<rhi::GpuTexture>> createPrivateColdTexture(
        const rhi::TextureDesc& desc, const rhi::ColdTextureInitialization& input) override
    {
        using Output = rhi::Result<core::UniquePtr<rhi::GpuTexture>>;
        core::UniquePtr<rhi::GpuTexture> texture;

        struct Creation {
            WebGpuRhiDevice& device;
            const rhi::TextureDesc& desc;
            core::UniquePtr<rhi::GpuTexture>& texture;
            rhi::Status status;
        } creation{*this, desc, texture};

        const auto* diagnostic = createAndInitializeWebGpuColdTexture(
            input,
            &creation,
            +[](void* context, WebGpuNativeTexturePayload*& result) noexcept -> const char* {
                auto& creation = *static_cast<Creation*>(context);
                try {
                    auto texture = creation.device.executeTextureCreation(creation.desc);
                    if (!texture) {
                        creation.status = texture.status();
                        return creation.status.diagnosticId();
                    }
                    auto published = creation.device.completeOriginalResourceCreation(
                        std::move(texture).takeValue());
                    if (!published) {
                        creation.status = published.status();
                        return creation.status.diagnosticId();
                    }
                    creation.texture = std::move(published).takeValue();
                    if (!creation.texture)
                        return "RHI-COLD-TEXTURE-CREATION";
                    const auto payload = webGpuNativePayloadFor(*creation.texture);
                    const auto registered = creation.device.registry_->find(creation.texture->id());
                    if (!payload || !registered || registered->texture != payload)
                        return "RHI-COLD-TEXTURE-ORIGINAL-RESOURCE";
                    result = payload.get();
                    return nullptr;
                } catch (...) {
                    return "RHI-COLD-TEXTURE-CREATION";
                }
            });
        if (!creation.status)
            return Output::failure(creation.status);
        if (diagnostic)
            return Output::failure(diagnostic);
        return texture ? Output::success(std::move(texture))
                       : Output::failure("RHI-COLD-TEXTURE-CREATION");
    }

    explicit WebGpuRhiDevice(WebGpuRhiDeviceDesc desc, bool hostDiagnostic = false)
        : rhi::GpuDevice(desc.diagnosticSink), desc_(std::move(desc)),
          hostDiagnostic_(hostDiagnostic),
          bundleLimits_(hostDiagnostic ? WebGpuNativeDeviceLimits{} : webGpuNativeDeviceLimits()),
          timingPayloadSupported_(!hostDiagnostic
              && rhi::semantics::hasExecutableOptionalNativeFeature(
                  desc_.capabilityContract, rhi::semantics::NativeBackendFeature::TimestampQueries)
              && webGpuNativeTimestampQuerySupported()),
          allocator_({
              desc_.label,
              desc_.memoryBudgetBytes,
              desc_.allowNativeHandleExposureToUpperLayers,
          }),
          commandStats_(arp::core::makeShared<WebGpuNativeCommandStats>()),
          swapchainStats_(arp::core::makeShared<WebGpuNativeSwapchainStats>()),
          stagingUploadPool_(
              arp::core::makeShared<WebGpuRhiStagingUploadPool>(uploadStagingPoolDescFor(desc_))),
          queue_(commandStats_), ownedTextureReadbackExtension_(registry_)
    {
        desc_.capabilityContract.pushConstantUploadRingBudgetBytes =
            resolvePushConstantBudget(desc_).ringByteCapacity;
        if (!hostDiagnostic_ && desc_.runtimeProfile.browserRuntime
            && webGpuNativeTimestampCommandPointFacts().supportsPassBoundaryTiming()) {
            commandStats_->passTiming = core::makeShared<WebGpuPassTimingPublication>();
            commandStats_->passTiming->latest.availability = rhi::GpuTimingAvailability::Pending;
            commandStats_->passTiming->latest.diagnostic = "WebGPU pass timing readback pending";
        }
        bindSubmissionQueue(queue_);
        publishCapabilities(discoverCapabilities());
    }

    ~WebGpuRhiDevice() override { closeOriginalDeviceLifetimeForShutdown(); }

    rhi::Backend backend() const override { return rhi::Backend::WebGPU; }

    void waitIdle() override
    {
#if defined(__EMSCRIPTEN__)
        const auto lowering = rhi::semantics::DeviceIdleLowering::lower(backend(), 2u);
        if (lowering.disposition
            != rhi::semantics::DeviceIdleLowering::Disposition::NativeCompletionRequired)
            throw core::DiagnosticError(lowering.diagnostic);
        const auto result = WebGpuNativeIdle::wait();
        if (result == WebGpuNativeIdle::Result::Completed)
            return;
        throw core::DiagnosticError(result == WebGpuNativeIdle::Result::Unavailable
                ? "RHI-WEBGPU-IDLE-COOPERATIVE-UNAVAILABLE"
                : "RHI-WEBGPU-IDLE-NATIVE-FAILED");
#else
        throw core::DiagnosticError(
            rhi::semantics::DeviceIdleLowering::lower(backend()).diagnostic);
#endif
    }

    rhi::semantics::ShutdownDrainReport drainForShutdown(
        const rhi::semantics::ShutdownDrainRequest& request) override
    {
        const auto started = std::chrono::steady_clock::now();
        if (!request.validAt(started)) {
            return rhi::semantics::rejectedShutdownDrainReport(
                backend(), started, request, started);
        }
        rhi::semantics::ShutdownDrainReport report;
        report.backend = backend();
#if defined(__EMSCRIPTEN__)
        const auto result = WebGpuNativeIdle::wait(request.deadline);
        if (result == WebGpuNativeIdle::Result::Completed) {
            report.outcome = rhi::semantics::ShutdownDrainOutcome::Equivalent;
            report.state = rhi::semantics::ShutdownDrainState::Completed;
        } else if (result == WebGpuNativeIdle::Result::DeadlineExpired) {
            report.state = rhi::semantics::ShutdownDrainState::DeadlineExpired;
            report.diagnosticId = rhi::semantics::kShutdownDrainDeadlineExpiredDiagnostic;
        } else {
            report.diagnosticId = result == WebGpuNativeIdle::Result::Unavailable
                ? "ARP-RHI-WEBGPU-SHUTDOWN-DRAIN-COOPERATIVE-UNAVAILABLE"
                : "ARP-RHI-WEBGPU-SHUTDOWN-DRAIN-NATIVE-FAILED";
        }
#else
        report.diagnosticId = "ARP-RHI-WEBGPU-SHUTDOWN-DRAIN-DEADLINE-UNSUPPORTED";
#endif
        rhi::semantics::finalizeShutdownDrainTiming(
            report, started, request, std::chrono::steady_clock::now());
        return report;
    }

    bool discoverTimestampQueriesSupported() const
    {
        return timingPayloadSupported_ && !backendDeviceLost();
    }

    bool discoverTransientAliasingSupported() const { return false; }

    bool backendDeviceLost() const noexcept override
    {
        return webGpuNativeDeviceLost()
            || (!hostDiagnostic_ && !originalLossSource_.matchesCurrentDevice());
    }

    rhi::DeviceCapabilities discoverCapabilities() const
    {
        auto caps =
            rhi::makeSharedDeviceCapabilities(rhi::Backend::WebGPU, "RHI WebGPU", desc_.label);
        const bool nativeAvailable = webGpuNativeDeviceAvailable() && !webGpuNativeDeviceLost();
        caps.explicitFeatures.ordinaryResourceOwnerReservation = false;
        caps.prototypeCommandBatch = webGpuNativePrototypeBatchCapabilities();
        caps.ownedGraphicsCommandBatch = webGpuNativeOwnedGraphicsBatchCapabilities();
        caps.ownedTransferCommandBatch = webGpuNativeOwnedTransferBatchCapabilities();
        caps.ownedGraphicsCommandBatch.bufferCopies = caps.ownedTransferCommandBatch.bufferCopies;
        // A writable profile can restrict the actual device; it cannot replace it.
        caps.core.graphics = nativeAvailable
            && desc_.runtimeProfile.requiredFeatures.sampledTextures
            && desc_.runtimeProfile.requiredFeatures.canvasSwapchain;
        // Compute is mandatory on a created WebGPU GPUDevice. Do not run the
        // cold shader/pipeline probe from this snapshot accessor.
        caps.core.compute =
            nativeAvailable && desc_.runtimeProfile.optionalFeatures.computeDispatch;
        caps.explicitFeatures.explicitBarriers = nativeAvailable; // Ordered equivalent.
        caps.memory.deviceLocal = nativeAvailable;                // GPU-only resource intent.
        caps.memory.hostVisible = nativeAvailable; // Upload/readback resource intent.
        caps.memory.hostVisibleDeviceLocalBuffers =
            false; // WebGPU exposes no physical placement guarantee.
        caps.explicitFeatures.pushConstants = false;
        // WebGPU has no native secondary command buffer API. The runtime
        // fallback plan exposes an explicit CPU replay mode; the raw native
        // capability remains false.
        caps.explicitFeatures.secondaryCommandBuffers = false;
        caps.swapchain.requestedImageCount = desc_.runtimeProfile.requestedSwapchainImageCount;
        caps.swapchain.maxFramesInFlight = desc_.runtimeProfile.logicalFrameSlots;
        // Generic queue submission has no original completion graph. Private
        // ordinary signal tickets do not implement the public fence contract.
        caps.features.nativeSync = false;
        caps.memory.transientAliasing = false;
        rhi::EngineFeatureRequirementSet requirements;
        requirements.logicalFrameSlots = 2;
        requirements.features = {
            {rhi::EngineFeature::PushConstants, {}},
            {rhi::EngineFeature::SecondaryCommandBuffer, {}},
            {rhi::EngineFeature::DescriptorTable, {}},
            {rhi::EngineFeature::TransientAliasing, {}},
            {rhi::EngineFeature::TimelineSync, {}},
            {rhi::EngineFeature::ComputeDispatch, {}},
            {rhi::EngineFeature::StorageTextureBinding, {}},
            {rhi::EngineFeature::NativeSync, {}},
            {rhi::EngineFeature::SubpassInputAttachment, {}},
            {rhi::EngineFeature::SubpassDepthInputAttachment, {}},
            {rhi::EngineFeature::Rg16FloatStorageTexture, {}},
            {rhi::EngineFeature::Rgba16FloatStorageTexture, {}},
            {rhi::EngineFeature::StorageBufferBinding, {}},
            {rhi::EngineFeature::StructuredStorageBufferPair, {}},
            {rhi::EngineFeature::IndirectDraw, {}},
        };
        auto plan =
            rhi::semantics::buildNativeEngineFallbackPlan(desc_.capabilityContract, requirements);
        plan.applyTo(caps);
        const auto& limits = desc_.runtimeProfile.limits;
        auto& compute = caps.computeResources;
        compute.sampledDepthTexture = desc_.runtimeProfile.requiredFeatures.sampledTextures
            && desc_.runtimeProfile.requiredFeatures.depthTestedIndexedDraw;
        compute.maxComputeWorkgroupInvocations = limits.maxComputeInvocationsPerWorkgroup;
        compute.maxComputeWorkgroupSizeX = limits.maxComputeWorkgroupSizeX;
        compute.maxComputeWorkgroupSizeY = limits.maxComputeWorkgroupSizeY;
        compute.maxComputeWorkgroupSizeZ = limits.maxComputeWorkgroupSizeZ;
        compute.maxComputeWorkgroupCountX = limits.maxComputeWorkgroupsPerDimension;
        compute.maxComputeWorkgroupCountY = limits.maxComputeWorkgroupsPerDimension;
        compute.maxComputeWorkgroupCountZ = limits.maxComputeWorkgroupsPerDimension;
        compute.maxUniformBufferBindingsPerStage = limits.maxUniformBuffersPerShaderStage;
        compute.maxUniformBufferBindingSizeBytes = limits.maxUniformBufferBindingSize;
        compute.maxSampledTextureBindingsPerStage = limits.maxSampledTexturesPerShaderStage;
        compute.maxTexture2DDimension = limits.maxTexture2DSize;
        compute.maxComputeWorkgroupMemoryBytes = limits.maxComputeWorkgroupStorageSize;
        compute.maxStorageBufferBindingsPerStage = limits.maxStorageBuffersPerShaderStage;
        compute.maxStorageBufferBindingSizeBytes = limits.maxStorageBufferBindingSize;
        const bool complete =
            desc_.runtimeProfile.status == rhi::WebGpuRuntimeProfileStatus::PlatformValidated
            && compute.sampledDepthTexture && caps.features.computeDispatch
            && caps.features.storageBufferBinding && compute.maxComputeWorkgroupInvocations != 0u
            && compute.maxComputeWorkgroupSizeX != 0u && compute.maxComputeWorkgroupSizeY != 0u
            && compute.maxComputeWorkgroupMemoryBytes != 0u
            && compute.maxStorageBufferBindingsPerStage != 0u
            && compute.maxStorageBufferBindingSizeBytes != 0u;
        compute.mode =
            complete ? rhi::CapabilityMode::Native : rhi::CapabilityMode::DiagnosticFailure;
        caps.features.timestampQueries = discoverTimestampQueriesSupported();
        caps.features.textureCompressionBc = hasFeature(
            desc_.capabilityContract, rhi::semantics::NativeBackendFeature::TextureCompressionBc);
        // R32SampledUpload/1 remains fail-closed until the browser/native
        // upload + unfiltered read payload has its own runtime evidence.
        caps.features.r32FloatSampledUpload = false;

        // Track A P2: push-constant lowering plan.
        {
            auto pcPlan = rhi::semantics::buildPushConstantLoweringPlan(
                rhi::Backend::WebGPU, desc_.capabilityContract);
            rhi::semantics::applyPushConstantLoweringPlan(caps, pcPlan);
        }

        caps.memory.transientAliasing = false;
        caps.features.transientAliasing = false;

        caps.features.computeDispatch = caps.features.computeDispatch && caps.core.compute;
        if (!nativeAvailable)
            rhi::revokeUnavailableNativeDeviceCapabilities(caps);
        rhi::synchronizeExecutionStatuses(caps);
        rhi::synchronizeQueryExecutionStatuses(caps);

        return caps;
    }

    rhi::MemoryStats memoryStats() const override
    {
        auto stats = allocator_.memoryStats();
        stats.backendFallbacksHiddenFromUpperLayer = true;
        return stats;
    }

    rhi::semantics::PhysicalBudgetLedgerReport physicalBudgetLedger() const override
    {
        rhi::semantics::PhysicalBudgetLedgerReport report;
        report.backend = backend();

        const auto memory = memoryStats();
        if (memory.budgetCapacityBytes != 0u) {
            report.category(rhi::semantics::PhysicalBudgetCategory::ResourceAllocation) =
                rhi::semantics::observedPhysicalBudgetObservation(
                    rhi::semantics::PhysicalBudgetUnit::Bytes,
                    memory.budgetCapacityBytes,
                    memory.allocatedBytes,
                    memory.peakAllocatedBytes,
                    memory.budgetRejectionCount,
                    memory.liveResourceCount);
        }

        if (desc_.uploadStagingByteCapacity != 0u && stagingUploadPool_) {
            const auto staging = stagingUploadPool_->stats();
            report.category(rhi::semantics::PhysicalBudgetCategory::UploadStaging) =
                rhi::semantics::observedPhysicalBudgetObservation(
                    rhi::semantics::PhysicalBudgetUnit::Bytes,
                    desc_.uploadStagingByteCapacity,
                    staging.liveBytes,
                    staging.peakBytes,
                    staging.failedWriteCount,
                    staging.liveWriteCount,
                    staging.releasedWriteCount);
        }
        if (descriptorCache_) {
            const auto descriptors = descriptorCache_->budgetStats();
            if (descriptors.configured) {
                report.category(rhi::semantics::PhysicalBudgetCategory::Descriptor) =
                    rhi::semantics::observedPhysicalBudgetObservation(
                        rhi::semantics::PhysicalBudgetUnit::Descriptors,
                        descriptors.capacity,
                        descriptors.current,
                        descriptors.peak,
                        descriptors.rejectionCount,
                        descriptorCache_->entryCount());
            }
        }
        if (pipelineCache_) {
            const auto pipelines = pipelineCache_->budgetStats();
            if (pipelines.configured) {
                report.category(rhi::semantics::PhysicalBudgetCategory::PipelineCache) =
                    rhi::semantics::observedPhysicalBudgetObservation(
                        rhi::semantics::PhysicalBudgetUnit::PipelineEntries,
                        pipelines.capacity,
                        pipelines.current,
                        pipelines.peak,
                        pipelines.rejectionCount,
                        pipelineCache_->entryCount());
            }
        }
        return report;
    }

    rhi::GpuTimingSample latestGpuTiming() const override
    {
        rhi::GpuTimingSample sample;
        if (auto* timing = commandStats_->passTiming.get()) {
            const std::lock_guard lock(timing->mutex);
            if (timing->requested && !backendDeviceLost())
                return timing->latest;
        }
        if (!desc_.runtimeProfile.browserRuntime
            || !desc_.runtimeProfile.requiredFeatures.canvasSwapchain) {
            sample.availability = rhi::GpuTimingAvailability::Unsupported;
            sample.diagnostic = "WebGPU GPU timing requires a browser native-device runtime";
        } else if (!rhi::semantics::hasNativeFeature(desc_.capabilityContract,
                       rhi::semantics::NativeBackendFeature::TimestampQueries)) {
            sample.availability = rhi::GpuTimingAvailability::FeatureNotEnabled;
            sample.diagnostic = "WebGPU command-point timestamp timing was not enabled by RHI";
        } else if (!timingPayloadSupported_ || backendDeviceLost()) {
            sample.availability = rhi::GpuTimingAvailability::Unsupported;
            sample.diagnostic = "WebGPU timestamp-query payload is unavailable";
        } else {
            return webGpuNativeLatestGpuTimingSample();
        }
        return sample;
    }

    rhi::semantics::UploadStagingReadiness uploadStagingReadiness() const override
    {
        // Queue-write copies its CPU source synchronously; no GPU staging
        // reservation is waiting for a completion epoch on this path.
        return {
            rhi::semantics::UploadStagingReadinessStatus::Available,
            0u,
            nullptr,
        };
    }

    rhi::GpuQueue& queue() override { return queue_; }

    void* queryInterface(std::string_view extensionId) noexcept override
    {
        if (extensionId == rhi::kExtensionTextureReadback) {
            return &textureReadbackExtension_;
        }
        if (extensionId == rhi::kExtensionTextureReadbackOwnedPreparation) {
            return static_cast<rhi::TextureReadbackOwnedPreparationExtension*>(
                &ownedTextureReadbackExtension_);
        }
        return nullptr;
    }

private:
    rhi::Result<core::UniquePtr<rhi::GpuBuffer>> executeBufferCreation(
        const rhi::BufferDesc& bufferDesc) override
    {
        return createBufferWithInitializer(bufferDesc, {});
    }

    rhi::Result<core::UniquePtr<rhi::GpuBuffer>> createBufferWithInitializer(
        const rhi::BufferDesc& bufferDesc, const WebGpuNativeBufferInitializer& initializer)
    {
        using BufferResult = rhi::Result<core::UniquePtr<rhi::GpuBuffer>>;
        if (const auto* id = rhi::HostVisibleDeviceLocalBufferContract::validate(
                bufferDesc, rhi::Backend::WebGPU, false)) {
            return BufferResult::failure(id);
        }
        if (hostDiagnostic_ == webGpuNativeDeviceAvailable())
            return BufferResult::failure("RHI-WEBGPU-NATIVE-DEVICE-UNAVAILABLE");

        std::pmr::string capabilityDiagnostic;
        if (!validateWebGpuBufferCapability(
                bufferDesc, desc_.capabilityContract, capabilityDiagnostic)) {
            return BufferResult::failure(capabilityDiagnostic);
        }
        const auto allocation = allocator_.allocate({
            bufferDesc.label,
            bufferDesc.sizeBytes,
            bufferDesc.memory,
        });
        if (!allocation.success) {
            return BufferResult::failure(allocation.diagnostics);
        }
        auto created = createWebGpuRhiBuffer(nextResourceId(),
            bufferDesc,
            allocation,
            nativePayloadPolicy(),
            registry_,
            initializer);
        if (!created)
            return created;
        auto buffer = std::move(created).takeValue();
        registry_->registerBuffer(*buffer);
        return BufferResult::success(std::move(buffer));
    }

public:
    rhi::Result<core::UniquePtr<rhi::GpuBuffer>> createOriginalBufferWithInitializer(
        const rhi::BufferDesc& desc, const WebGpuNativeBufferInitializer& initializer)
    {
        using BufferResult = rhi::Result<core::UniquePtr<rhi::GpuBuffer>>;
        if (const auto current = availability(); !current.active())
            return BufferResult::failure(current.diagnosticId);
        auto candidate = createBufferWithInitializer(desc, initializer);
        if (!candidate)
            return candidate;
        return completeOriginalResourceCreation(std::move(candidate).takeValue());
    }

    const char* captureOriginalGeometry(
        const rhi::GpuBuffer& buffer, WebGpuTransferResourceObservation& observation) noexcept
    {
        if (const auto* id = validateOriginalResourceRegistration(buffer))
            return id;
        const auto registered = registry_->find(buffer.id());
        if (!registered
            || !core::SharedOwnerProjection::sameOwner(
                registered->buffer, webGpuNativePayloadFor(buffer)))
            return "RHI-WEBGPU-GEOMETRY-CONTENT-NATIVE-REGISTRATION";
        return observation.capture(buffer.id(), *registered);
    }

private:
    rhi::Status executeBufferWrite(rhi::GpuBuffer& buffer,
        const void* data,
        std::uint64_t sizeBytes,
        std::uint64_t offsetBytes = 0) override
    {
        if (buffer.hostWritesSealed())
            return rhi::Status::failure("RHI-BUFFER-HOST-WRITES-SEALED");
        if (!data || sizeBytes == 0u || offsetBytes > buffer.desc().sizeBytes
            || sizeBytes > buffer.desc().sizeBytes - offsetBytes) {
            return rhi::Status::failure("WebGPU RHI buffer write desc is invalid");
        }
        if (!hasResourceUsage(buffer.desc().usage, rhi::ResourceUsage::CopyDst)) {
            return rhi::Status::failure("WebGPU RHI buffer write requires CopyDst usage");
        }
        if ((offsetBytes & 3u) != 0u || (sizeBytes & 3u) != 0u) {
            return rhi::Status::failure(
                "WebGPU RHI buffer write offset and size must be 4-byte aligned");
        }
        const auto nativePayload = webGpuNativePayloadFor(buffer);
        const auto registered = registry_->find(buffer.id());
        if (!registered
            || !core::SharedOwnerProjection::sameOwner(registered->buffer, nativePayload)) {
            return rhi::Status::failure("RHI-WEBGPU-BUFFER-WRITE-DEVICE-MISMATCH");
        }
        if (!nativePayload) {
            return rhi::Status::failure("WebGPU RHI buffer write requires a native buffer payload");
        }
        return writeWebGpuNativeBufferPayload(*nativePayload, data, sizeBytes, offsetBytes);
    }

public:
private:
    rhi::Result<core::UniquePtr<rhi::GpuBufferView>> executeBufferViewCreation(
        const rhi::GpuBuffer& buffer, const rhi::BufferViewDesc& viewDesc) override
    {
        using ViewResult = rhi::Result<core::UniquePtr<rhi::GpuBufferView>>;
        if (hostDiagnostic_ == webGpuNativeDeviceAvailable())
            return ViewResult::failure("RHI-WEBGPU-NATIVE-DEVICE-UNAVAILABLE");

        return ViewResult::success(
            createWebGpuRhiBufferView(nextResourceId(), buffer.id(), viewDesc));
    }

public:
private:
    rhi::Result<core::UniquePtr<rhi::GpuTexture>> executeTextureCreation(
        const rhi::TextureDesc& textureDesc) override
    {
        if (hostDiagnostic_ == webGpuNativeDeviceAvailable())
            return rhi::Result<core::UniquePtr<rhi::GpuTexture>>::failure(
                "RHI-WEBGPU-NATIVE-DEVICE-UNAVAILABLE");

        return createTexturePayload(textureDesc, nullptr, nullptr);
    }

public:
    rhi::Result<core::UniquePtr<rhi::GpuTexture>> createOriginalContentTexturePayload(
        const rhi::TextureDesc& desc,
        const rhi::OriginalTextureContentCreationContract::Decision& decision,
        const rhi::OriginalTextureContentCreationBudget&) override
    {
        using TextureResult = rhi::Result<core::UniquePtr<rhi::GpuTexture>>;
        const char* diagnostic = nullptr;
        auto texture = createTexturePayload(desc, &decision, &diagnostic);
        if (!texture)
            return TextureResult::failure(diagnostic);
        return completeOriginalResourceCreation(std::move(texture).takeValue());
    }

    rhi::Result<core::UniquePtr<rhi::GpuTexture>> createTexturePayload(
        const rhi::TextureDesc& textureDesc,
        const rhi::OriginalTextureContentCreationContract::Decision* content,
        const char** diagnostic)
    {
        using TextureResult = rhi::Result<core::UniquePtr<rhi::GpuTexture>>;
        const auto reject = [&](const char* id) -> TextureResult {
            if (diagnostic)
                *diagnostic = id;
            return TextureResult::failure(id);
        };
        core::pmr::String capabilityDiagnostic;
        if (!validateWebGpuTextureCapability(
                textureDesc, desc_.capabilityContract, capabilityDiagnostic)) {
            return reject("RHI-CANONICAL-CONTENT-CREATION-CAPABILITY");
        }
        const auto allocation = allocator_.allocate({
            textureDesc.label,
            estimateWebGpuRhiTextureBytes(textureDesc),
            textureDesc.memory,
        });
        if (!allocation.success) {
            return reject("RHI-CANONICAL-CONTENT-CREATION-GPU-ALLOCATION");
        }
        auto texture = content
            ? createWebGpuRhiTexture(nextResourceId(),
                  textureDesc,
                  allocation,
                  WebGpuNativeTextureFactory::createCanonicalContent(textureDesc, *content),
                  registry_)
            : createWebGpuRhiTexture(
                  nextResourceId(), textureDesc, allocation, nativePayloadPolicy(), registry_);
        if (texture) {
            registry_->registerTexture(*texture);
        } else {
            return reject("RHI-CANONICAL-CONTENT-CREATION-NATIVE-PAYLOAD");
        }
        return TextureResult::success(std::move(texture));
    }

private:
    rhi::Status executeTexturePoolReuse(rhi::GpuTexture& texture) override
    {
        if (!webGpuRhiResourceRegistryMatches(texture, registry_))
            return rhi::Status::failure("RHI-POOL-REUSE-TEXTURE-BACKEND-MISMATCH");
        if (const auto* diagnostic = poolReuseStateDiagnostic(texture))
            return rhi::Status::failure(diagnostic);
        if (texture.state() == rhi::ResourceState::Undefined)
            return rhi::Status::success();
        const auto result = transitionWebGpuRhiTexture(texture,
            rhi::ResourceBarrierDesc{texture.id(),
                rhi::defaultTextureSubresourceRange(texture.desc()),
                texture.state(),
                rhi::ResourceState::Undefined});
        return result.status();
    }

    rhi::Status executeBufferPoolReuse(rhi::GpuBuffer& buffer) override
    {
        if (!webGpuRhiResourceRegistryMatches(buffer, registry_))
            return rhi::Status::failure("RHI-POOL-REUSE-BUFFER-BACKEND-MISMATCH");
        if (const auto* diagnostic = poolReuseStateDiagnostic(buffer))
            return rhi::Status::failure(diagnostic);
        if (buffer.state() == rhi::ResourceState::Undefined)
            return rhi::Status::success();
        const auto result = transitionWebGpuRhiBuffer(buffer,
            rhi::ResourceBarrierDesc{
                buffer.id(), {}, buffer.state(), rhi::ResourceState::Undefined});
        return result.status();
    }

public:
    ::arp::rhi::Result<::arp::rhi::TexturePlacementRequirements> executeTexturePlacementQuery(
        const rhi::TextureDesc& /*desc*/) override
    {
        using Output = ::arp::rhi::Result<::arp::rhi::TexturePlacementRequirements>;
        return Output::failure("RHI-WEBGPU-HEAP-PLACEMENT-UNAVAILABLE");
    }

private:
    rhi::Result<core::UniquePtr<rhi::GpuMemoryHeap>> executeMemoryHeapCreation(
        std::uint64_t, std::uint64_t, rhi::MemoryUsage) override
    {
        // No placed-resource primitive; never publish a size-only heap.
        return rhi::Result<core::UniquePtr<rhi::GpuMemoryHeap>>::failure(
            "RHI-WEBGPU-HEAP-PLACEMENT-UNAVAILABLE");
    }

public:
    /// WebGPU placed texture: aliasing is not supported by the WebGPU API.
    /// The capability-gated transient allocator uses ordinary pool allocation;
    /// this direct placed-resource entry point must fail closed.
private:
    rhi::Result<core::UniquePtr<rhi::GpuTexture>> executePlacedTextureCreation(
        const rhi::TextureDesc&, const rhi::GpuMemoryHeap&, std::uint64_t) override
    {
        return rhi::Result<core::UniquePtr<rhi::GpuTexture>>::failure(
            "RHI-WEBGPU-HEAP-PLACEMENT-UNAVAILABLE");
    }

private:
    rhi::Result<core::UniquePtr<rhi::GpuTextureView>> executeTextureViewCreation(
        const rhi::GpuTexture& texture, const rhi::TextureViewDesc& viewDesc) override
    {
        if (hostDiagnostic_ == webGpuNativeDeviceAvailable())
            return rhi::Result<core::UniquePtr<rhi::GpuTextureView>>::failure(
                "RHI-WEBGPU-NATIVE-DEVICE-UNAVAILABLE");

        auto created = createWebGpuRhiTextureView(
            nextResourceId(), texture.id(), texture, viewDesc, nativePayloadPolicy(), registry_);
        if (!created)
            return rhi::Result<core::UniquePtr<rhi::GpuTextureView>>::failure(created.status());
        auto view = std::move(created).takeValue();
        registry_->registerTextureView(*view);
        return rhi::Result<core::UniquePtr<rhi::GpuTextureView>>::success(std::move(view));
    }

public:
    rhi::Result<core::UniquePtr<rhi::GpuSampler>> executeSamplerCreation(
        const rhi::SamplerDesc& samplerDesc) override
    {
        using SamplerResult = rhi::Result<core::UniquePtr<rhi::GpuSampler>>;
        if (hostDiagnostic_ == webGpuNativeDeviceAvailable())
            return SamplerResult::failure("RHI-WEBGPU-NATIVE-DEVICE-UNAVAILABLE");
        auto sampler =
            createWebGpuRhiSampler(nextResourceId(), samplerDesc, nativePayloadPolicy(), registry_);
        if (sampler)
            registry_->registerSampler(*sampler);
        return SamplerResult::success(std::move(sampler));
    }

    ::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::PipelineLayout>>
    executePipelineLayoutCreation(const rhi::PipelineLayoutDesc& layoutDesc) override
    {
        using Output = ::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::PipelineLayout>>;
        if (hostDiagnostic_ == webGpuNativeDeviceAvailable())
            return Output::failure("RHI-WEBGPU-NATIVE-DEVICE-UNAVAILABLE");

        {
            auto candidate = createWebGpuRhiPipelineLayout(layoutDesc);
            return candidate ? Output::success(std::move(candidate))
                             : Output::failure("RHI-WEBGPU-PIPELINE-LAYOUT-CREATION-FAILED");
        }
    }

    rhi::PipelineValidationReport validateRenderPipeline(
        const rhi::RenderPipelineDesc& pipelineDesc) override
    {
        return validateWebGpuRhiRenderPipeline(pipelineDesc);
    }

    rhi::PipelineValidationReport validateComputePipeline(
        const rhi::ComputePipelineDesc& pipelineDesc) override
    {
        return validateWebGpuRhiComputePipeline(pipelineDesc);
    }

    ::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::RenderPipeline>>
    executeRenderPipelineCreation(const rhi::RenderPipelineDesc& pipelineDesc) override
    {
        using Output = ::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::RenderPipeline>>;
        if (hostDiagnostic_ == webGpuNativeDeviceAvailable())
            return Output::failure("RHI-WEBGPU-NATIVE-DEVICE-UNAVAILABLE");

        // Capability lowering gate: run the L2 lowering decision (which
        // includes validateRenderPipelineState plus per-backend capability
        // checks) before delegating to the backend pipeline builder. A
        // descriptor the device cannot lower must fail closed instead of
        // producing a payload that silently drops the unsupported state.
        const auto decision = rhi::semantics::lowerRenderPipelineState(
            desc_.capabilityContract, ::arp::rhi::buildRenderPipelineLoweringInput(pipelineDesc));
        if (!decision.success) {
            return Output::failure(decision.diagnostics.c_str());
        }
        auto result = createWebGpuRhiRenderPipeline(pipelineDesc, nativePayloadPolicy());
        if (!result)
            return Output::failure(result.status());
        auto pipeline = std::move(result).takeValue();
        if (auto native = webGpuNativePayloadFor(*pipeline))
            native->creationRegistry = registry_;
        return Output::success(std::move(pipeline));
    }

    ::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::ComputePipeline>>
    executeComputePipelineCreation(const rhi::ComputePipelineDesc& pipelineDesc) override
    {
        using Output = ::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::ComputePipeline>>;
        if (hostDiagnostic_ == webGpuNativeDeviceAvailable())
            return Output::failure("RHI-WEBGPU-NATIVE-DEVICE-UNAVAILABLE");

        // Capability lowering gate: run the L2 compute lowering decision
        // (which includes validateComputePipelineState) before delegating to
        // the backend pipeline builder.
        const auto decision = rhi::semantics::lowerComputePipelineState(
            desc_.capabilityContract, ::arp::rhi::buildComputePipelineLoweringInput(pipelineDesc));
        if (!decision.success) {
            return Output::failure(decision.diagnostics.c_str());
        }
        return createWebGpuRhiComputePipeline(pipelineDesc, nativePayloadPolicy());
    }

    rhi::Result<core::UniquePtr<rhi::RenderPipeline>> createAcceptedOriginalGraphicsPipeline(
        const rhi::RenderPipelineDesc& desc,
        const std::shared_ptr<const rhi::OriginalGraphicsPipelineCreation>& creation,
        const std::shared_ptr<core::CpuMemoryQuota>& quota) override
    {
        using CandidateResult = rhi::Result<core::UniquePtr<rhi::RenderPipeline>>;
        const char* diagnostic = nullptr;
        const auto decision = rhi::semantics::lowerRenderPipelineState(
            desc_.capabilityContract, ::arp::rhi::buildRenderPipelineLoweringInput(desc));
        if (!decision.success) {
            diagnostic = "RHI-ACCEPTED-GRAPHICS-FACTORY-STATE";
            return CandidateResult::failure(diagnostic);
        }
        auto candidate = WebGpuAcceptedOriginalGraphicsPipelineFactory::create(
            desc, creation, quota, diagnostic);
        return candidate ? CandidateResult::success(std::move(candidate))
                         : CandidateResult::failure(
                               diagnostic ? diagnostic : "RHI-ORIGINAL-PIPELINE-FACTORY-FAILED");
    }

    rhi::Result<core::UniquePtr<rhi::ComputePipeline>> createAcceptedOriginalComputePipeline(
        const rhi::ComputePipelineDesc& desc,
        const std::shared_ptr<const rhi::OriginalComputePipelineCreation>& creation,
        const std::shared_ptr<core::CpuMemoryQuota>& quota) override
    {
        using CandidateResult = rhi::Result<core::UniquePtr<rhi::ComputePipeline>>;
        const char* diagnostic = nullptr;
        const auto decision = rhi::semantics::lowerComputePipelineState(
            desc_.capabilityContract, ::arp::rhi::buildComputePipelineLoweringInput(desc));
        if (!decision.success) {
            diagnostic = "RHI-ACCEPTED-COMPUTE-FACTORY-STATE";
            return CandidateResult::failure(diagnostic);
        }
        auto candidate =
            WebGpuAcceptedOriginalComputePipelineFactory::create(desc, creation, quota, diagnostic);
        return candidate ? CandidateResult::success(std::move(candidate))
                         : CandidateResult::failure(
                               diagnostic ? diagnostic : "RHI-ORIGINAL-PIPELINE-FACTORY-FAILED");
    }

    ::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::DescriptorArena>>
    executeDescriptorArenaCreation(const rhi::DescriptorArenaDesc& arenaDesc) override
    {
        using Output = ::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::DescriptorArena>>;
        if (hostDiagnostic_ == webGpuNativeDeviceAvailable())
            return Output::failure("RHI-WEBGPU-NATIVE-DEVICE-UNAVAILABLE");

        {
            auto candidate =
                createWebGpuRhiDescriptorArena(arenaDesc, registry_, nativePayloadPolicy());
            return candidate ? Output::success(std::move(candidate))
                             : Output::failure("RHI-WEBGPU-DESCRIPTOR-ARENA-CREATION-FAILED");
        }
    }

    ::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::CommandEncoder>>
    executeCommandEncoderCreation(const rhi::CommandEncoderDesc& commandDesc) override
    {
        using Output = ::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::CommandEncoder>>;
        if (hostDiagnostic_ == webGpuNativeDeviceAvailable())
            return Output::failure("RHI-WEBGPU-NATIVE-DEVICE-UNAVAILABLE");

        const auto pushBudget = resolvePushConstantBudget(desc_);
        return createWebGpuRhiCommandEncoder(commandDesc,
            registry_,
            nativePayloadPolicy(),
            commandStats_,
            desc_.capabilityContract,
            capabilities().prototypeCommandBatch,
            pushBudget.ringByteCapacity,
            desc_.runtimeProfile.limits.maxUniformBufferBindingSize,
            pushBudget.uniformOffsetAlignment,
            stagingUploadPool_,
            capabilities().ownedGraphicsCommandBatch,
            capabilities().ownedTransferCommandBatch);
    }

    ::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::SecondaryCommandEncoder>>
    executeSecondaryCommandEncoderCreation(
        const rhi::SecondaryCommandEncoderDesc& commandDesc) override
    {
        using Output =
            ::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::SecondaryCommandEncoder>>;
        if (hostDiagnostic_ == webGpuNativeDeviceAvailable())
            return Output::failure("RHI-WEBGPU-NATIVE-DEVICE-UNAVAILABLE");

        if (!commandDesc.allowCpuReplay) {
            return Output::failure("RHI-WEBGPU-SECONDARY-COMMAND-ENCODER-CREATION-FAILED");
        }
        {
            auto candidate =
                createWebGpuRhiSecondaryCommandEncoder(commandDesc, desc_.capabilityContract);
            return candidate
                ? Output::success(std::move(candidate))
                : Output::failure("RHI-WEBGPU-SECONDARY-COMMAND-ENCODER-CREATION-FAILED");
        }
    }

    ::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::RenderBundleEncoder>>
    executeRenderBundleEncoderCreation(const rhi::RenderBundleDesc& bundleDesc) override
    {
        using Output = ::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::RenderBundleEncoder>>;
        const bool nativeAvailable = webGpuNativeDeviceAvailable();
        if (hostDiagnostic_ == nativeAvailable)
            return Output::failure("RHI-WEBGPU-NATIVE-DEVICE-UNAVAILABLE");

        return createWebGpuRhiRenderBundleEncoder(bundleDesc,
            {nativeAvailable && !hostDiagnostic_, !hostDiagnostic_},
            desc_.capabilityContract,
            registry_,
            bundleLimits_);
    }

    ::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::Swapchain>> executeSwapchainCreation(
        const rhi::SwapchainDesc& swapchainDesc) override
    {
        using Output = ::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::Swapchain>>;
        if (hostDiagnostic_ == webGpuNativeDeviceAvailable())
            return Output::failure("RHI-WEBGPU-NATIVE-DEVICE-UNAVAILABLE");

        const auto policy = nativePayloadPolicy();
        std::printf("[wgpu-swap] policy enabled=%d required=%d surface='%s'\n",
            policy.enabled,
            policy.required,
            swapchainDesc.surfaceName.c_str());
        {
            auto candidate =
                createWebGpuRhiSwapchain(swapchainDesc, policy, swapchainStats_, registry_);
            return candidate ? Output::success(std::move(candidate))
                             : Output::failure("RHI-WEBGPU-SWAPCHAIN-CREATION-FAILED");
        }
    }

    ::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::GpuFence>> executeFenceCreation() override
    {
        using Output = ::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::GpuFence>>;
        return Output::failure("RHI-WEBGPU-PUBLIC-FENCE-RESOURCE-GRAPH-UNAVAILABLE");
    }

    ::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::GpuSemaphore>>
    executeSemaphoreCreation() override
    {
        using Output = ::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::GpuSemaphore>>;
        return Output::failure("RHI-WEBGPU-SEMAPHORE-CREATION-FAILED");
    }

    ::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::GpuTimelineSemaphore>>
    executeTimelineSemaphoreCreation(uint64_t initialValue = 0) override
    {
        using Output = ::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::GpuTimelineSemaphore>>;
        if (hostDiagnostic_ == webGpuNativeDeviceAvailable())
            return Output::failure("RHI-WEBGPU-NATIVE-DEVICE-UNAVAILABLE");

        (void)initialValue;
        // Queue completion callbacks can retire backend-owned resources, but
        // WebGPU core cannot encode an L2 queue-side timeline wait/signal.
        // Never expose the callback counter as a timeline semaphore.
        return Output::failure("RHI-WEBGPU-TIMELINE-SEMAPHORE-CREATION-FAILED");
    }

    rhi::Result<core::UniquePtr<rhi::QueryPool>> executeQueryPoolCreation(
        const rhi::QueryPoolDesc& desc) override
    {
        if (hostDiagnostic_ == webGpuNativeDeviceAvailable())
            return rhi::Result<core::UniquePtr<rhi::QueryPool>>::failure(
                "RHI-WEBGPU-NATIVE-DEVICE-UNAVAILABLE");
        return createWebGpuRhiQueryPool(desc, desc_.capabilityContract);
    }

    rhi::PipelineCache& pipelineCache() override
    {
        if (!pipelineCache_) {
            pipelineCache_ = arp::core::makeUnique<rhi::PipelineCache>(*this);
        }
        return *pipelineCache_;
    }

    rhi::DescriptorCache& descriptorCache() override
    {
        if (!descriptorCache_) {
            descriptorCache_ = arp::core::makeUnique<rhi::DescriptorCache>(*this);
        }
        return *descriptorCache_;
    }

private:
    rhi::Result<std::shared_ptr<rhi::OriginalDeviceNativeLossBinding>> bindOriginalDeviceNativeLoss(
        const rhi::OriginalDeviceNativeLossReceiver& receiver,
        const rhi::OriginalDeviceNativeLossBudget& budget,
        std::shared_ptr<core::CpuMemoryQuota> quota) override
    {
        using Output = rhi::Result<std::shared_ptr<rhi::OriginalDeviceNativeLossBinding>>;
        const char* diagnostic = nullptr;
        auto binding = originalLossSource_.prepare(receiver, budget, std::move(quota), diagnostic);
        if (!binding)
            return Output::failure(
                diagnostic ? diagnostic : "RHI-ORIGINAL-DEVICE-LOSS-PAYLOAD-MISSING");
        return Output::success(std::move(binding));
    }

    rhi::Result<std::shared_ptr<rhi::OriginalDeviceNativeLossBinding>>
    bindOriginalObservedNativeLoss(const rhi::OriginalDeviceNativeLossReceiver& receiver,
        const rhi::OriginalDeviceNativeLossBudget& budget,
        const rhi::OriginalDeviceNativeLossObserverRequest& request,
        std::shared_ptr<core::CpuMemoryQuota> quota) override
    {
        using Output = rhi::Result<std::shared_ptr<rhi::OriginalDeviceNativeLossBinding>>;
        const char* diagnostic = nullptr;
        auto binding = originalLossSource_.prepareObserved(
            receiver, budget, request, std::move(quota), diagnostic);
        if (!binding)
            return Output::failure(
                diagnostic ? diagnostic : "RHI-ORIGINAL-DEVICE-LOSS-PAYLOAD-MISSING");
        return Output::success(std::move(binding));
    }

    const char* validateOriginalNativeLossResource(
        const rhi::GpuBuffer& buffer) const noexcept override
    {
        return originalLossSource_.validate(buffer);
    }

    const char* validateOriginalNativeLossDescriptor(
        const rhi::DescriptorArena& arena) const noexcept override
    {
        return validateWebGpuOriginalDescriptorLossSource(arena, registry_);
    }

    const char* validateOriginalNativeLossDescriptor(
        const rhi::DescriptorSet& set) const noexcept override
    {
        return validateWebGpuOriginalDescriptorLossSource(set, registry_);
    }

    const char* validateOriginalNativeLossResource(
        const rhi::GpuTexture& texture) const noexcept override
    {
        return originalLossSource_.validate(texture);
    }

    const char* validateOriginalNativeLossResource(
        const rhi::GpuTextureView& view) const noexcept override
    {
        return originalLossSource_.validate(view);
    }

    const char* validateOriginalNativeLossPipeline(
        const rhi::ComputePipeline& pipeline) const noexcept override
    {
        return originalLossSource_.validate(pipeline);
    }

    const char* validateOriginalNativeLossResource(
        const rhi::GpuSampler& sampler) const noexcept override
    {
        return originalLossSource_.validate(sampler);
    }

    const char* validateOriginalNativeLossPipeline(
        const rhi::RenderPipeline& pipeline) const noexcept override
    {
        return originalLossSource_.validate(pipeline);
    }

    WebGpuOriginalDeviceLossSource originalLossSource_{diagnosticLease()};

    rhi::GpuResourceId nextResourceId() { return rhi::allocateGpuResourceId(); }

    WebGpuRhiNativePayloadPolicy nativePayloadPolicy() const
    {
        // The Emscripten entry point pre-initializes the browser WebGPU device
        // before constructing this RHI device.  Runtime profile promotion is
        // diagnostic metadata and can lag that device availability, so it must
        // not suppress the canvas swapchain payload used by the first frame.
        const auto enabled = !hostDiagnostic_ && webGpuNativeDeviceAvailable();
        return {
            enabled,
            !hostDiagnostic_,
        };
    }

    WebGpuRhiDeviceDesc desc_;
    const bool hostDiagnostic_;
    const WebGpuNativeDeviceLimits bundleLimits_;
    const bool timingPayloadSupported_;
    WebGpuRhiAllocator allocator_;
    std::shared_ptr<WebGpuNativeCommandStats> commandStats_;
    std::shared_ptr<WebGpuNativeSwapchainStats> swapchainStats_;
    std::shared_ptr<WebGpuRhiStagingUploadPool> stagingUploadPool_;
    WebGpuRhiQueue queue_;
    WebGpuTextureReadbackExtensionImpl textureReadbackExtension_;
    std::shared_ptr<WebGpuRhiResourceRegistry> registry_ =
        arp::core::makeShared<WebGpuRhiResourceRegistry>();
    WebGpuOwnedTextureReadbackExtension ownedTextureReadbackExtension_;
    arp::core::UniquePtr<rhi::PipelineCache> pipelineCache_;
    arp::core::UniquePtr<rhi::DescriptorCache> descriptorCache_;

public:
    WebGpuNativeCommandStats commandStats() const
    {
        auto snapshot = commandStats_ ? *commandStats_ : WebGpuNativeCommandStats{};
        snapshot.passTiming.reset();
        return snapshot;
    }

    WebGpuNativeSwapchainStats swapchainStats() const
    {
        return swapchainStats_ ? *swapchainStats_ : WebGpuNativeSwapchainStats{};
    }
};

WebGpuRhiDeviceReport describeWebGpuRhiDevice(const WebGpuRhiDeviceDesc& desc)
{
    WebGpuRhiDeviceReport report;
    report.backend = rhi::Backend::WebGPU;
    report.runtimeCapabilityPromotedFromProbe = isRuntimePromotedFromProbe(desc);
    report.computePromotionValidated = desc.runtimeProfile.optionalFeatures.computeDispatch
        && hasFeature(
            desc.capabilityContract, rhi::semantics::NativeBackendFeature::ComputeDispatch);
    report.storageTexturePromotionValidated =
        desc.runtimeProfile.optionalFeatures.storageTextureBinding
        && hasFeature(
            desc.capabilityContract, rhi::semantics::NativeBackendFeature::StorageTextureBinding);
    report.storageBufferPromotionValidated = desc.runtimeProfile.optionalFeatures.storageBuffer
        && hasFeature(
            desc.capabilityContract, rhi::semantics::NativeBackendFeature::StorageBufferBinding);
    report.structuredStorageBufferPairPromotionValidated =
        desc.runtimeProfile.optionalFeatures.structuredStorageBufferPair
        && hasFeature(desc.capabilityContract,
            rhi::semantics::NativeBackendFeature::StructuredStorageBufferPair);
    report.backendDescriptorGroupsIntegrated = desc.enableBackendDescriptorGroups;
    report.backendDescriptorVocabularyHiddenFromPublicApi = true;
    report.pushConstantUploadRingEmulated = desc.enablePushConstantUploadRing;
    const auto pushBudget = resolvePushConstantBudget(desc);
    report.pushConstantDeclaredWorkloadByteBudget = pushBudget.declaredWorkloadByteBudget;
    report.pushConstantUploadRingByteCapacity = pushBudget.ringByteCapacity;
    report.pushConstantUploadRingAlignmentBytes = pushBudget.uniformOffsetAlignment;
    report.canvasLifecycleDiagnosticsSupported = desc.enableCanvasLifecycleDiagnostics;
    report.resizeDiagnosticsSupported = desc.enableResizeDiagnostics;
    report.surfaceLostDiagnosticsSupported = desc.enableSurfaceLostDiagnostics;
    report.hiddenTabFrameSkippingSupported = desc.enableHiddenTabFrameSkipping;
    report.memoryBudgetTelemetrySanitized = desc.memoryBudgetBytes > 0;
    report.boundedSurfaceSynchronization = !desc.allowBlockingSurfaceAcquire;
    report.queueSubmitSupported = false;
    report.swapchainCanvasLifecycleSupported = desc.enableCanvasLifecycleDiagnostics;
    report.nullDelegateUsed = false;
    report.backendOwnedResourceObjects = true;
    report.backendOwnedDescriptorObjects = true;
    report.backendOwnedPipelineObjects = true;
    report.backendOwnedCommandObjects = true;
    report.backendOwnedQueueSubmit = true;
    report.backendOwnedSwapchain = true;
    report.backendOwnedUploadStagingSupported = true;
    report.uploadStagingNativeHandlesHidden = true;
    report.uploadStagingByteCapacity = desc.uploadStagingByteCapacity;
    report.uploadStagingMetadataLowering = rhi::semantics::lowerUploadStagingMetadata(
        rhi::Backend::WebGPU, desc.uploadStagingMetadata);
    report.uploadStagingBounded =
        desc.enablePushConstantUploadRing && report.uploadStagingByteCapacity > 0;
    report.publicDeviceRuntimeBackingRequired = desc.runtimeProfile.browserRuntime
        && desc.runtimeProfile.canvasSurface
        && desc.runtimeProfile.status == rhi::WebGpuRuntimeProfileStatus::PlatformValidated;
    report.publicDeviceNativeDeviceAvailable = webGpuNativeDeviceAvailable();
    report.publicDeviceWgpuBackedObjects = false;
    report.publicDeviceSemanticOnlyFallback = true;
    report.publicDeviceDiagnosticOnlyFallback =
        report.publicDeviceRuntimeBackingRequired && !report.publicDeviceNativeDeviceAvailable;
#if defined(__EMSCRIPTEN__)
    report.nonEmscriptenDiagnosticOnly = false;
    report.nonEmscriptenNativeClaimRejected = false;
#else
    report.nonEmscriptenDiagnosticOnly = !report.publicDeviceNativeDeviceAvailable
        && report.publicDeviceSemanticOnlyFallback && report.publicDeviceDiagnosticOnlyFallback;
    report.nonEmscriptenNativeClaimRejected =
        !report.publicDeviceWgpuBackedObjects && !report.nativeDeviceAvailable;
#endif
    report.nativeDeviceAvailable = report.publicDeviceNativeDeviceAvailable;
    report.nativeBufferCreated = false;
    report.nativeTextureCreated = false;
    report.nativeTextureViewCreated = false;
    report.nativeSamplerCreated = false;
    report.nativeDescriptorGroupCreated = false;
    report.nativeShaderModuleCreated = false;
    report.nativePipelineCreated = false;
    report.nativeCommandEncoderCreated = false;
    report.nativeCommandBufferCreated = false;
    report.queueSubmitted = false;
    report.canvasAcquired = false;
    report.canvasPresentedByBrowser = false;
    report.resizeHandled = false;
    report.surfaceLossHandled = false;
    report.hiddenTabHandled = false;
    report.perFramePipelineRebuild = false;
    report.nativeHandleExposedToUpperLayer = desc.allowNativeHandleExposureToUpperLayers;
    report.perDrawPipelineCreationAllowed = desc.allowPerDrawPipelineCreation;
    report.perFrameShaderCompilationAllowed = desc.allowPerFrameShaderCompilation;

    if (desc.runtimeProfile.backend != rhi::Backend::WebGPU) {
        report.creationStatus =
            rhi::Status::failure("WebGPU RHI device requires a WebGPU runtime profile");
        report.diagnostics = report.creationStatus.diagnosticId();
        return report;
    }
    if (desc.runtimeProfile.status == rhi::WebGpuRuntimeProfileStatus::DiagnosticFailure) {
        report.creationStatus =
            rhi::Status::failure("WebGPU RHI device requires a valid runtime profile");
        report.diagnostics = report.creationStatus.diagnosticId();
        arp::core::appendDiagnostic(report.diagnostics, desc.runtimeProfile.diagnostics);
        return report;
    }
    if (!desc.runtimeProfile.browserRuntime || !desc.runtimeProfile.canvasSurface) {
        report.creationStatus =
            rhi::Status::failure("WebGPU RHI device requires browser canvas runtime facts");
        report.diagnostics = report.creationStatus.diagnosticId();
        return report;
    }
    if (desc.runtimeProfile.status == rhi::WebGpuRuntimeProfileStatus::PlatformValidated
        && !report.runtimeCapabilityPromotedFromProbe) {
        report.creationStatus =
            rhi::Status::failure("WebGPU RHI device requires runtime capability promotion from a "
                                 "queried runtime profile");
        report.diagnostics = report.creationStatus.diagnosticId();
        return report;
    }
    if (desc.runtimeProfile.status != rhi::WebGpuRuntimeProfileStatus::PlatformValidated
        && desc.capabilityContract.queriedFromNativeDevice) {
        report.creationStatus =
            rhi::Status::failure("WebGPU RHI device cannot promote unqueried runtime capabilities");
        report.diagnostics = report.creationStatus.diagnosticId();
        return report;
    }
    std::pmr::string capabilityContractDiagnostic;
    if (!validateWebGpuCapabilityContract(desc, capabilityContractDiagnostic)) {
        report.creationStatus = rhi::Status::failure("RHI-WEBGPU-DEVICE-CAPABILITY-CONTRACT");
        report.diagnostics = std::move(capabilityContractDiagnostic);
        return report;
    }
    if (!hasFeature(desc.capabilityContract, rhi::semantics::NativeBackendFeature::RuntimeLimits)
        || !hasFeature(desc.capabilityContract,
            rhi::semantics::NativeBackendFeature::OptionalRuntimeFeatures)) {
        report.creationStatus = rhi::Status::failure(
            "WebGPU RHI device requires runtime limits and optional feature facts");
        report.diagnostics = report.creationStatus.diagnosticId();
        return report;
    }
    if (desc.requireComputeStorageRuntimePromotion
        && (!report.runtimeCapabilityPromotedFromProbe || !report.computePromotionValidated
            || !report.storageTexturePromotionValidated
            || !report.storageBufferPromotionValidated)) {
        report.creationStatus = rhi::Status::failure(
            "WebGPU RHI device requires truthful runtime compute/storage promotion");
        report.diagnostics = report.creationStatus.diagnosticId();
        return report;
    }
    if (!desc.enableBackendDescriptorGroups) {
        report.creationStatus =
            rhi::Status::failure("WebGPU RHI device requires backend-owned descriptor groups");
        report.diagnostics = report.creationStatus.diagnosticId();
        return report;
    }
    if (report.uploadStagingMetadataLowering.diagnostic) {
        report.creationStatus =
            rhi::Status::failure(report.uploadStagingMetadataLowering.diagnostic);
        report.diagnostics = report.creationStatus.diagnosticId();
        return report;
    }
    if (desc.uploadStagingByteCapacity == 0u) {
        report.creationStatus =
            rhi::Status::failure("WebGPU RHI device requires a declared upload staging budget");
        report.diagnostics = report.creationStatus.diagnosticId();
        return report;
    }
    if (!desc.enablePushConstantUploadRing
        || pushBudget.declaredWorkloadByteBudget < rhi::kL2AtomicPushConstantLimitBytes
        || pushBudget.ringByteCapacity == 0u || pushBudget.uniformOffsetAlignment == 0u
        || desc.runtimeProfile.limits.maxUniformBufferBindingSize
            < rhi::kL2AtomicPushConstantLimitBytes) {
        report.creationStatus = rhi::Status::failure(
            "WebGPU RHI device requires a declared, aligned push-constant upload-ring budget");
        report.diagnostics = report.creationStatus.diagnosticId();
        return report;
    }
    if (!desc.enableCanvasLifecycleDiagnostics || !desc.enableResizeDiagnostics
        || !desc.enableSurfaceLostDiagnostics || !desc.enableHiddenTabFrameSkipping) {
        report.creationStatus = rhi::Status::failure(
            "WebGPU RHI device requires resize, surface-lost, and hidden-tab lifecycle diagnostics");
        report.diagnostics = report.creationStatus.diagnosticId();
        return report;
    }
    if (desc.allowBlockingSurfaceAcquire) {
        report.creationStatus = rhi::Status::failure(
            "WebGPU RHI device must use bounded canvas surface synchronization");
        report.diagnostics = report.creationStatus.diagnosticId();
        return report;
    }

    const auto invariants = rhi::validateSharedDeviceInvariants(rhi::Backend::WebGPU,
        "WebGPU",
        desc.capabilityContract.backend,
        desc.memoryBudgetBytes,
        desc.allowNativeHandleExposureToUpperLayers,
        desc.allowPerDrawPipelineCreation,
        desc.allowPerFrameShaderCompilation);
    if (!invariants.success) {
        report.creationStatus = invariants.creationStatus;
        report.diagnostics = invariants.diagnostics;
        return report;
    }
    report.nativeHandleExposedToUpperLayer = invariants.nativeHandleExposedToUpperLayer;
    report.perDrawPipelineCreationAllowed = invariants.perDrawPipelineCreationAllowed;
    report.perFrameShaderCompilationAllowed = invariants.perFrameShaderCompilationAllowed;

    report.success = true;
    return report;
}

WebGpuRhiCanvasLifecycleReport describeWebGpuRhiCanvasLifecycle(
    const WebGpuRhiDeviceDesc& desc, WebGpuRhiCanvasEvent event)
{
    WebGpuRhiCanvasLifecycleReport report;
    report.backend = rhi::Backend::WebGPU;

    const auto deviceReport = describeWebGpuRhiDevice(desc);
    if (!deviceReport.success) {
        report.diagnostics = deviceReport.diagnostics;
        return report;
    }

    const auto state = rhi::semantics::makeWebGpuCanvasLifecycleState(desc.runtimeProfile);
    const auto decision = rhi::semantics::lowerWebGpuCanvasLifecycleEvent(
        desc.runtimeProfile, state, platformEventFor(event));

    report.success = decision.success;
    report.diagnostics = decision.diagnostics;
    report.acquireAllowed = decision.state.acquireAllowed;
    report.presentAllowed = decision.state.presentAllowed;
    report.swapchainRebuildRequired = decision.state.swapchainRebuildRequired;
    report.releaseSurfaceResources = decision.state.releaseSurfaceResources;
    report.nativeHandleExposedToUpperLayer = decision.state.nativeHandleExposedToUpperLayer;

    switch (event) {
    case WebGpuRhiCanvasEvent::Resize:
        report.resizeDiagnosed =
            desc.enableResizeDiagnostics && decision.state.swapchainRebuildRequired;
        break;
    case WebGpuRhiCanvasEvent::SurfaceLost:
        report.surfaceLostDiagnosed = desc.enableSurfaceLostDiagnostics
            && decision.state.releaseSurfaceResources && !decision.state.acquireAllowed;
        break;
    case WebGpuRhiCanvasEvent::HiddenTab:
        report.hiddenTabFrameSkipped = desc.enableHiddenTabFrameSkipping
            && !decision.state.acquireAllowed && !decision.state.presentAllowed;
        break;
    case WebGpuRhiCanvasEvent::VisibleTab:
        break;
    }

    return report;
}

core::UniquePtr<rhi::GpuBuffer> createWebGpuRhiOriginalGeometryBuffer(rhi::GpuDevice& device,
    const rhi::BufferDesc& desc,
    const WebGpuNativeBufferInitializer& initializer,
    const char*& diagnostic)
{
    diagnostic = "RHI-WEBGPU-GEOMETRY-CONTENT-INITIALIZER";
    auto* original = dynamic_cast<WebGpuRhiDevice*>(&device);
    if (!original || !webGpuNativeDeviceAvailable() || webGpuNativeDeviceLost()
        || !initializer.context || !initializer.initialize
        || desc.memory != rhi::MemoryUsage::CpuToGpu
        || desc.initialState != rhi::ResourceState::ShaderRead
        || (desc.usage != rhi::ResourceUsage::VertexBuffer
            && desc.usage != rhi::ResourceUsage::IndexBuffer
            && desc.usage != rhi::ResourceUsage::UniformBuffer
            && desc.usage != rhi::ResourceUsage::StorageBuffer))
        return {};
    if (!desc.sizeBytes || desc.sizeBytes > SIZE_MAX || desc.sizeBytes % 4u) {
        diagnostic = "RHI-WEBGPU-GEOMETRY-CONTENT-MAPPED-SIZE-ALIGNMENT";
        return {};
    }
    auto result = original->createOriginalBufferWithInitializer(desc, initializer);
    diagnostic = result ? nullptr : "RHI-WEBGPU-GEOMETRY-CONTENT-CREATE";
    return result ? std::move(result).takeValue() : core::UniquePtr<rhi::GpuBuffer>{};
}

const char* captureWebGpuRhiOriginalGeometryBuffer(rhi::GpuDevice& device,
    const rhi::GpuBuffer& buffer,
    WebGpuTransferResourceObservation& observation) noexcept
{
    auto* original = dynamic_cast<WebGpuRhiDevice*>(&device);
    return original ? original->captureOriginalGeometry(buffer, observation)
                    : "RHI-WEBGPU-GEOMETRY-CONTENT-DEVICE";
}

rhi::Result<arp::core::UniquePtr<rhi::GpuDevice>> createWebGpuRhiDevice(
    const WebGpuRhiDeviceDesc& desc)
{
    using Output = rhi::Result<arp::core::UniquePtr<rhi::GpuDevice>>;
    if (!webGpuNativeDeviceAvailable()) {
        return Output::failure("RHI-WEBGPU-NATIVE-DEVICE-UNAVAILABLE");
    }
    try {
        const auto report = describeWebGpuRhiDevice(desc);
        if (!report.creationStatus)
            return Output::failure(report.creationStatus);
        return Output::success(arp::core::makeUnique<WebGpuRhiDevice>(desc));
    } catch (const std::bad_alloc&) {
        return Output::failure("RHI-DEVICE-CREATION-ALLOCATION");
    }
}

rhi::Result<arp::core::UniquePtr<rhi::GpuDevice>> createWebGpuRhiHostDiagnosticDevice(
    const WebGpuRhiDeviceDesc& desc, std::uint32_t contractVersion)
{
    using Output = rhi::Result<arp::core::UniquePtr<rhi::GpuDevice>>;
    if (contractVersion != 1u) {
        return Output::failure("RHI-HOST-DIAGNOSTIC-DEVICE-VERSION");
    }
    if (webGpuNativeDeviceAvailable()) {
        return Output::failure("RHI-HOST-DIAGNOSTIC-DEVICE-NATIVE-RUNTIME");
    }
    try {
        const auto report = describeWebGpuRhiDevice(desc);
        if (!report.creationStatus)
            return Output::failure(report.creationStatus);
        return Output::success(arp::core::makeUnique<WebGpuRhiDevice>(desc, true));
    } catch (const std::bad_alloc&) {
        return Output::failure("RHI-DEVICE-CREATION-ALLOCATION");
    }
}

WebGpuNativeCommandStats inspectWebGpuRhiNativeCommandStats(const rhi::GpuDevice& device)
{
    const auto* webGpuDevice = dynamic_cast<const WebGpuRhiDevice*>(&device);
    return webGpuDevice ? webGpuDevice->commandStats() : WebGpuNativeCommandStats{};
}

WebGpuNativeSwapchainStats inspectWebGpuRhiNativeSwapchainStats(const rhi::GpuDevice& device)
{
    const auto* webGpuDevice = dynamic_cast<const WebGpuRhiDevice*>(&device);
    return webGpuDevice ? webGpuDevice->swapchainStats() : WebGpuNativeSwapchainStats{};
}

} // namespace arp::rhi_webgpu
