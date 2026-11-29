#include "rhi/backends/vulkan/vulkan_device.h"

#include "core/memory/cpu_allocator.h"
#include "rhi/backends/null/dummy_sync.h"
#include "rhi/backends/vulkan/vulkan_backend_objects.h"
#include "rhi/backends/vulkan/vulkan_bindless.h"
#include "rhi/backends/vulkan/vulkan_heap_placement.h"
#include "rhi/backends/vulkan/vulkan_native_commands.h"
#include "rhi/backends/vulkan/vulkan_native_resources.h"
#include "rhi/backends/vulkan/vulkan_original_compute_pipeline.h"
#include "rhi/backends/vulkan/vulkan_original_device_native_loss.h"
#include "rhi/backends/vulkan/vulkan_original_graphics_pipeline.h"
#include "rhi/backends/vulkan/vulkan_query_pool.h"
#include "rhi/backends/vulkan/vulkan_runtime.h"
#include "rhi/backends/vulkan/vulkan_staging_upload_pool.h"
#include "rhi/backends/vulkan/vulkan_swapchain_retirement.h"
#include "rhi/frontend/command/original_prepared_command_device.h"
#include "rhi/frontend/device/device_validation.h"
#include "rhi/frontend/device/fallback_planner.h"
#include "rhi/frontend/diagnostics/device_diagnostic_channel.h"
#include "rhi/frontend/diagnostics/telemetry_direct_objects.h"
#include "rhi/frontend/memory/memory_allocator_backing.h"
#include "rhi/frontend/memory/memory_physical_budget_ledger.h"
#include "rhi/frontend/memory/memory_shutdown_drain.h"
#include "rhi/frontend/pipeline/pipeline_creation_validation.h"
#include "rhi/frontend/pipeline/pipeline_graphics_input.h"
#include "rhi/frontend/pipeline/pipeline_lowering_input.h"
#include "rhi/frontend/pipeline/pipeline_single_entry_input.h"
#include "rhi/frontend/transfer/original_texture_upload_device.h"
#include "rhi/frontend/transfer/transfer_readback_borrowed_retirement.h"
#include "rhi/gpu_bindless.h"
#include "rhi/gpu_descriptors.h"
#include "rhi/gpu_extensions.h"
#include "rhi/gpu_pipeline.h"
#include "rhi/semantics/native_backend_capabilities.h"
#include "rhi/semantics/native_command_lowering.h"
#include "rhi/semantics/native_pipeline_state_lowering.h"

#include <cstring>
#include <iostream>
#include <limits>
#include <new>
#include <stdexcept>
#include <utility>

namespace arp::rhi_vulkan {

namespace {

class VulkanTextureReadbackExtensionImpl final
    : public rhi::RetiredTextureReadbackExtension<rhi::Backend::Vulkan> {};

VkImageViewType imageViewTypeFor(rhi::TextureViewDimension dimension)
{
    switch (dimension) {
    case rhi::TextureViewDimension::Texture2D:
        return VK_IMAGE_VIEW_TYPE_2D;
    case rhi::TextureViewDimension::Texture2DArray:
        return VK_IMAGE_VIEW_TYPE_2D_ARRAY;
    case rhi::TextureViewDimension::Texture3D:
        return VK_IMAGE_VIEW_TYPE_3D;
    case rhi::TextureViewDimension::TextureCube:
        return VK_IMAGE_VIEW_TYPE_CUBE;
    }
    return VK_IMAGE_VIEW_TYPE_2D;
}

VkImageAspectFlags imageAspectFor(rhi::TextureAspect aspect)
{
    switch (aspect) {
    case rhi::TextureAspect::Color:
        return VK_IMAGE_ASPECT_COLOR_BIT;
    case rhi::TextureAspect::Depth:
        return VK_IMAGE_ASPECT_DEPTH_BIT;
    case rhi::TextureAspect::Stencil:
        return VK_IMAGE_ASPECT_STENCIL_BIT;
    }
    return VK_IMAGE_ASPECT_COLOR_BIT;
}

class NativeTextureViewPayload final : public VulkanRhiNativeResourcePayload {
public:
    NativeTextureViewPayload(std::shared_ptr<VulkanRhiNativeResourcePayload> texturePayload,
        rhi::TextureViewDesc viewDesc,
        std::shared_ptr<VulkanRhiRuntime> runtime,
        VkImageView view,
        PFN_vkDestroyImageView destroy)
        : runtime_(std::move(runtime)), view_(view), destroy_(destroy),
          texturePayload_(std::move(texturePayload)), viewDesc_(std::move(viewDesc))
    {}

    ~NativeTextureViewPayload() override
    {
        if (view_ && destroy_)
            destroy_(runtime_->logicalDevice(), view_, nullptr);
    }

    VkImageView backendVulkanImageViewHandle() const noexcept override { return view_; }

    VkDevice backendVulkanDeviceHandle() const override
    {
        return texturePayload_ ? texturePayload_->backendVulkanDeviceHandle() : VK_NULL_HANDLE;
    }

    std::shared_ptr<VulkanRhiNativeResourcePayload>
    backendVulkanTextureViewParentPayload() const override
    {
        return texturePayload_;
    }

    VkImage backendVulkanImageHandle() const override
    {
        return texturePayload_ ? texturePayload_->backendVulkanImageHandle() : VK_NULL_HANDLE;
    }

    bool backendVulkanOriginalContentExclusive() const noexcept override
    {
        return texturePayload_ && texturePayload_->backendVulkanOriginalContentExclusive();
    }

    VkFormat backendVulkanImageFormat() const override
    {
        return texturePayload_ ? texturePayload_->backendVulkanImageFormat() : VK_FORMAT_UNDEFINED;
    }

    rhi::Extent3D backendVulkanImageExtent() const override
    {
        return texturePayload_ ? texturePayload_->backendVulkanImageExtent() : rhi::Extent3D{};
    }

    bool backendVulkanTextureViewDescAvailable() const override { return true; }

    rhi::TextureViewDesc backendVulkanTextureViewDesc() const override { return viewDesc_; }

    const rhi::TextureViewDesc* backendVulkanOriginalTextureViewDesc() const noexcept override
    {
        return &viewDesc_;
    }

private:
    std::shared_ptr<VulkanRhiRuntime> runtime_;
    VkImageView view_ = VK_NULL_HANDLE;
    PFN_vkDestroyImageView destroy_ = nullptr;
    std::shared_ptr<VulkanRhiNativeResourcePayload> texturePayload_;
    rhi::TextureViewDesc viewDesc_;
};

rhi::TextureViewDesc resolvedTextureViewDesc(
    const rhi::GpuTexture& texture, rhi::TextureViewDesc desc)
{
    if (desc.format == rhi::TextureFormat::Unknown) {
        desc.format = texture.desc().format;
    }
    if (desc.usage == rhi::TextureUsage::None) {
        desc.usage = texture.desc().usage;
    }
    return desc;
}

class VulkanCompletionFence final : public rhi::GpuFence {
public:
    void signal() override
    {
        throw std::logic_error("RHI-VULKAN-FENCE-HOST-SIGNAL-UNAUTHENTICATED");
    }

    bool isSignaled() const override
    {
        if (!payload_ || !payload_->submittedFenceCompleted())
            return false;
        // Completion resolves the original journal first. Retire the queue's
        // completed owners as part of the same backend completion observation;
        // ordinary L2 callers must not need a native retirement helper before
        // reusing their bounded registration capacity.
        retireCompletedVulkanRhiSubmittedCommands(*payload_->runtime());
        return true;
    }

    void wait() override
    {
        if (!payload_)
            throw std::logic_error("RHI-VULKAN-FENCE-NOT-SUBMITTED");
        std::pmr::string diagnostics;
        if (!payload_->waitSubmittedFence(diagnostics))
            throw std::runtime_error(diagnostics.c_str());
        retireCompletedVulkanRhiSubmittedCommands(*payload_->runtime());
    }

    void reset() override
    {
        if (payload_ && !isSignaled())
            throw std::logic_error("RHI-VULKAN-FENCE-RESET-PENDING");
        payload_.reset();
    }

    bool canBind() const noexcept { return !payload_; }

    bool bind(std::shared_ptr<VulkanRhiNativeCommandPayload> payload)
    {
        if (!payload || payload_) {
            return false;
        }
        payload_ = std::move(payload);
        return true;
    }

private:
    std::shared_ptr<VulkanRhiNativeCommandPayload> payload_;
};

class VulkanTimelineSemaphore;

bool makeVulkanTimelineSubmitInfo(rhi::GpuTimelineSemaphore* waitSemaphore,
    std::uint64_t waitValue,
    rhi::GpuTimelineSemaphore* signalSemaphore,
    std::uint64_t signalValue,
    VulkanRhiTimelineSubmitInfo& result,
    std::pmr::string& diagnostics);

class VulkanRhiQueue final : public rhi::GpuQueue {
public:
    explicit VulkanRhiQueue(rhi::GpuQueueRole role) : role_(role) {}

    rhi::GpuQueueRole role() const override { return role_; }

    rhi::SubmitResult executeSubmit(const rhi::CommandBuffer& commandBuffer) override
    {
        return executeSubmit(commandBuffer, nullptr);
    }

    rhi::SubmitResult executeSubmit(
        const rhi::CommandBuffer& commandBuffer, rhi::GpuFence* signalFence) override
    {
        return executeSubmit(commandBuffer, nullptr, 0, nullptr, 0, signalFence);
    }

    rhi::SubmitResult executeSubmit(const rhi::CommandBuffer& commandBuffer,
        rhi::GpuTimelineSemaphore* waitSemaphore,
        uint64_t waitValue,
        rhi::GpuTimelineSemaphore* signalSemaphore,
        uint64_t signalValue,
        rhi::GpuFence* signalFence) override
    {
        VulkanRhiTimelineSubmitInfo timeline;
        std::pmr::string timelineDiagnostics;
        if (!makeVulkanTimelineSubmitInfo(waitSemaphore,
                waitValue,
                signalSemaphore,
                signalValue,
                timeline,
                timelineDiagnostics)) {
            return rhi::SubmitResult::rejected(rhi::Status::failure(timelineDiagnostics), 0);
        }
        auto* completionFence =
            signalFence ? dynamic_cast<VulkanCompletionFence*>(signalFence) : nullptr;
        if (signalFence && !completionFence) {
            return rhi::SubmitResult::rejected(
                rhi::Status::failure("Vulkan completion fence belongs to another backend"), 0);
        }
        auto nativePayload = vulkanRhiCommandPayload(commandBuffer);
        if (completionFence && !nativePayload) {
            return rhi::SubmitResult::rejected(
                rhi::Status::failure("Vulkan completion fence requires a native command payload"),
                0);
        }
        if (completionFence && !completionFence->canBind())
            return rhi::SubmitResult::rejected(
                rhi::Status::failure("RHI-VULKAN-FENCE-ALREADY-BOUND"), 0);
        auto result = submitVulkanRhiCommandBuffer(commandBuffer, timeline);
        if (result.accepted()) {
            ++submitCount_;
            if (completionFence && !completionFence->bind(std::move(nativePayload))) {
                if (!result.success)
                    return result; // Preserve the first accepted error.
                return result.withFailure(
                    rhi::Status::failure("Vulkan completion fence binding failed"));
            }
        }
        return result;
    }

    std::uint32_t submitCount() const override { return submitCount_; }

private:
    rhi::GpuQueueRole role_;
    std::uint32_t submitCount_ = 0;
};

/// Vulkan-native timeline semaphore wrapping VK_SEMAPHORE_TYPE_TIMELINE.
/// All Vulkan functions are loaded dynamically via the runtime to avoid
/// link-time dependency on vulkan-1.lib.
class VulkanTimelineSemaphore final : public rhi::GpuTimelineSemaphore {
public:
    VulkanTimelineSemaphore(std::shared_ptr<VulkanRhiTimelineSemaphorePayload> payload,
        std::shared_ptr<const rhi::DeviceDiagnosticChannel> diagnostics)
        : payload_(std::move(payload)), diagnostics_(std::move(diagnostics))
    {}

    rhi::Status signal(uint64_t value) override
    {
        return observe(payload_->hostSignal(value), "RHI-VULKAN-TIMELINE-HOST-SIGNAL-FAILED");
    }

    rhi::Status wait(uint64_t value) override { return hostWait(value, UINT64_MAX); }

    rhi::Result<std::uint64_t> getValue() const override
    {
        std::uint64_t value = 0u;
        const auto status =
            observe(payload_->queryCounter(value), "RHI-VULKAN-TIMELINE-HOST-QUERY-FAILED");
        return status ? rhi::Result<std::uint64_t>::success(value)
                      : rhi::Result<std::uint64_t>::failure(status);
    }

    rhi::Status hostWait(uint64_t value, uint64_t timeoutNs) override
    {
        return observe(
            payload_->hostWait(value, timeoutNs), "RHI-VULKAN-TIMELINE-HOST-WAIT-FAILED");
    }

    const std::shared_ptr<VulkanRhiTimelineSemaphorePayload>& payload() const noexcept
    {
        return payload_;
    }

private:
    rhi::Status observe(VkResult result, const char* diagnostic) const
    {
        if (result == VK_SUCCESS)
            return rhi::Status::success();
        const auto status =
            rhi::Status::failure(result == VK_TIMEOUT ? "RHI-TIMELINE-HOST-WAIT-TIMEOUT"
                    : result == VK_ERROR_DEVICE_LOST  ? "RHI-DEVICE-LOST"
                                                      : diagnostic);
        if (diagnostics_)
            diagnostics_->report(status, rhi::DiagnosticOperation::Query);
        return status;
    }

    std::shared_ptr<VulkanRhiTimelineSemaphorePayload> payload_;
    std::shared_ptr<const rhi::DeviceDiagnosticChannel> diagnostics_;
};

bool makeVulkanTimelineSubmitInfo(rhi::GpuTimelineSemaphore* waitSemaphore,
    std::uint64_t waitValue,
    rhi::GpuTimelineSemaphore* signalSemaphore,
    std::uint64_t signalValue,
    VulkanRhiTimelineSubmitInfo& result,
    std::pmr::string& diagnostics)
{
    result = {};
    const auto* wait =
        waitSemaphore ? dynamic_cast<const VulkanTimelineSemaphore*>(waitSemaphore) : nullptr;
    const auto* signal =
        signalSemaphore ? dynamic_cast<const VulkanTimelineSemaphore*>(signalSemaphore) : nullptr;
    if ((waitSemaphore && (!wait || !wait->payload() || !wait->payload()->nativeHandle()))
        || (signalSemaphore
            && (!signal || !signal->payload() || !signal->payload()->nativeHandle()))) {
        diagnostics = "RHI-VULKAN-TIMELINE-SYNC-REQUIRES-NATIVE-SEMAPHORE";
        return false;
    }
    if (waitSemaphore) {
        result.waitSemaphore = wait->payload();
        result.waitValue = waitValue;
    }
    if (signalSemaphore) {
        result.signalSemaphore = signal->payload();
        result.signalValue = signalValue;
    }
    return true;
}

} // namespace

class VulkanRhiDevice final : public rhi::GpuDevice,
                              public rhi::OriginalPreparedCommandDeviceExtension,
                              public rhi::OriginalTextureUploadDeviceExtension {
public:
    explicit VulkanRhiDevice(VulkanRhiDeviceDesc desc)
        : GpuDevice(desc.diagnosticSink), desc_(std::move(desc)),
          allocator_(
              {
                  desc_.label,
                  desc_.memoryBudgetBytes,
                  desc_.enableVmaAllocator,
                  desc_.allowNativeHandleExposureToUpperLayers,
              },
              desc_.runtime),
          stagingUploadPool_(
              {
                  desc_.label.empty() ? "VulkanRhiUploadStagingPool"
                                      : desc_.label + "UploadStagingPool",
                  desc_.uploadStagingPageSizeBytes,
                  desc_.uploadStagingMaxPageCount,
                  desc_.uploadStagingBudget ? desc_.uploadStagingBudget->alignmentBytes : 256u,
                  desc_.uploadStagingBudget ? desc_.uploadStagingBudget->maxRequestBytes : 0u,
                  desc_.uploadStagingMetadata,
              },
              allocator_),
          nativeResources_(desc_.runtime, &allocator_), queue_(rhi::GpuQueueRole::Graphics),
          bindless_(desc_.runtime.get(), &nativeResources_, directObjectBudget_)
    {
        bindSubmissionQueue(queue_);
        publishCapabilities(discoverCapabilities());
        if (desc_.runtime && !desc_.runtime->syntheticRuntime())
            if (const auto channel = diagnosticLease())
                channel->report(
                    desc_.runtime->memoryPropertiesStatus(), rhi::DiagnosticOperation::Preparation);
    }

    ~VulkanRhiDevice() override
    {
        closeOriginalDeviceLifetimeForShutdown();
        if (desc_.runtime)
            drainVulkanRhiSubmittedCommandsForShutdown(*desc_.runtime);
        if (desc_.runtime && !desc_.runtime->syntheticRuntime()) {
            const char* diagnostic = "";
            if (retireVulkanRhiSwapchainLifetimes(desc_.runtime, diagnostic))
                if (const auto channel = diagnosticLease())
                    channel->report(
                        rhi::Status::failure(diagnostic), rhi::DiagnosticOperation::Retirement);
        }
    }

    rhi::Backend backend() const override { return rhi::Backend::Vulkan; }

    void* queryInterface(std::string_view extensionId) noexcept override
    {
        if (extensionId == rhi::OriginalPreparedCommandDeviceExtension::id)
            return static_cast<rhi::OriginalPreparedCommandDeviceExtension*>(this);
        if (extensionId == rhi::OriginalTextureUploadDeviceExtension::id)
            return static_cast<rhi::OriginalTextureUploadDeviceExtension*>(this);
        if (extensionId == rhi::kExtensionBindlessCross) {
            return static_cast<rhi::BindlessCrossExtension*>(&bindless_);
        }
        if (extensionId == rhi::kExtensionTextureReadback) {
            return &textureReadbackExtension_;
        }
        return nullptr;
    }

    const rhi::GpuDevice& originalDevice() const noexcept override { return *this; }

    const char* prepareStorage(const rhi::semantics::UploadStagingColdStorageBudget& budget,
        const std::shared_ptr<core::CpuMemoryQuota>& quota) noexcept override
    {
        if (uploadOwner_ != std::this_thread::get_id())
            return "RHI-TEXTURE-UPLOAD-DEVICE-THREAD";
        if (const auto* id = originalDeviceLifetimeTicket().diagnostic())
            return id;
        if (!desc_.uploadStagingBudget)
            return "RHI-TEXTURE-UPLOAD-STORAGE-POLICY-UNDECLARED";
        auto expected = UploadStorageState::Fresh;
        if (!uploadStorageState_.compare_exchange_strong(expected, UploadStorageState::Preparing))
            return "RHI-TEXTURE-UPLOAD-STORAGE-PREPARATION-STARTED";
        const auto* diagnostic = stagingUploadPool_.prepareColdStorage(budget, quota);
        uploadStorageState_.store(
            diagnostic ? UploadStorageState::Fresh : UploadStorageState::Ready);
        return diagnostic;
    }

    rhi::OriginalTextureUploadRecording prepareUploads(
        std::shared_ptr<const rhi::OriginalCommandStreamProgram> program,
        const rhi::OriginalTextureUploadPreparationRequest& request,
        const rhi::OriginalOrdinaryTextureUploadContract::Binding* bindings,
        std::size_t count,
        const std::shared_ptr<core::CpuMemoryQuota>& quota,
        core::pmr::String& diagnostic) override
    {
        const auto reject = [&](const char* id) {
            diagnostic = id;
            return rhi::OriginalTextureUploadRecording{};
        };
        if (uploadOwner_ != std::this_thread::get_id())
            return reject("RHI-TEXTURE-UPLOAD-DEVICE-THREAD");
        if (const auto* id = originalDeviceLifetimeTicket().diagnostic())
            return reject(id);
        if (!stagingUploadPool_.coldStoragePrepared())
            return reject("RHI-ORDINARY-TEXTURE-UPLOAD-COLD-POOL");
        if (stagingUploadPool_.overlapsColdCpuQuota(quota.get()))
            return reject("RHI-TEXTURE-UPLOAD-PUBLICATION-INDEPENDENT-QUOTA");
        if (const auto* id = rhi::OriginalTextureUploadPreparationContract::inspect(
                program, request, bindings, count, quota))
            return reject(id);
        if (const auto* id = beginCommandPreparation())
            return reject(id);
        try {
            rhi::OriginalTextureUploadRecording result;
            {
                core::CpuMemoryQuotaScope scope(quota);
                result.publications.reserve(count);
            }
            result.encoder = createVulkanRhiCommandEncoderWithColdTextureUploads(nativeResources_,
                resourceRegistry_,
                &stagingUploadPool_,
                desc_.capabilityContract,
                std::move(program),
                *this,
                request.uploads,
                bindings,
                count,
                diagnostic,
                &request,
                quota,
                &result.publications);
            if (!result.encoder)
                return {};
            return result;
        } catch (const std::bad_alloc&) {
            return reject("RHI-TEXTURE-UPLOAD-PUBLICATION-ALLOCATION");
        } catch (const std::length_error&) {
            return reject("RHI-TEXTURE-UPLOAD-PUBLICATION-ALLOCATION");
        }
    }

    rhi::Result<std::shared_ptr<const rhi::OriginalGraphicsPipelineCreation>> createGraphics(
        const std::shared_ptr<const rhi::OriginalGraphicsPipelineInput>& input,
        const std::shared_ptr<rhi::PipelineLayout>& layout,
        const rhi::RenderPipelineDesc& authored,
        rhi::OriginalSynchronousGraphicsCreationBudget budget,
        const std::shared_ptr<core::CpuMemoryQuota>& ownerQuota,
        const std::shared_ptr<core::CpuMemoryQuota>& nativeQuota) override
    {
        return createOriginalSynchronousGraphicsCreation(
            input, layout, authored, budget, ownerQuota, nativeQuota);
    }

    core::UniquePtr<rhi::CommandEncoder> prepare(
        std::shared_ptr<const rhi::OriginalCommandStreamProgram> program,
        const rhi::OriginalRenderPassPreparationRequest& request,
        core::pmr::String& diagnostic) override
    {
        if (const auto* id = beginCommandPreparation()) {
            diagnostic = id;
            return {};
        }
        if (const auto* id = validateRequest(request)) {
            diagnostic = id;
            return {};
        }
        return createVulkanRhiCommandEncoderWithColdRenderPasses(nativeResources_,
            resourceRegistry_,
            &stagingUploadPool_,
            desc_.capabilityContract,
            std::move(program),
            *this,
            request,
            diagnostic);
    }

    bool discoverTimestampQueriesSupported() const
    {
        return desc_.runtime && !desc_.runtime->coreQueueCapabilityDiagnostic()
            && desc_.runtime->timestampQueriesEnabled();
    }

    bool discoverTransientAliasingSupported() const
    {
        return desc_.runtime && !desc_.runtime->coreQueueCapabilityDiagnostic()
            && !heapPlacement_.admissionDiagnostic()
            && rhi::semantics::hasExecutableNativeFeature(desc_.capabilityContract,
                rhi::semantics::NativeBackendFeature::ExplicitMemoryControl);
    }

    bool backendDeviceLost() const noexcept override
    {
        return desc_.runtime && desc_.runtime->deviceLost();
    }

    rhi::DeviceCapabilities discoverCapabilities() const
    {
        auto caps =
            rhi::makeSharedDeviceCapabilities(rhi::Backend::Vulkan, "RHI Vulkan", desc_.label);
        const bool nativeAvailable =
            desc_.runtime && desc_.runtime->coreQueueCapabilityDiagnostic() == nullptr;
        caps.explicitFeatures.ordinaryResourceOwnerReservation =
            nativeAvailable && desc_.runtime->valid() && !desc_.runtime->syntheticRuntime();
        if (nativeAvailable) {
            caps.core = desc_.runtime->coreQueueCapabilities();
            caps.explicitFeatures.explicitBarriers = true;
            caps.swapchain = rhi::SwapchainCapabilities{};
            const auto& memory = desc_.runtime->memoryProperties();
            for (std::uint32_t i = 0u; i < memory.memoryTypeCount; ++i) {
                caps.memory.deviceLocal = caps.memory.deviceLocal
                    || (memory.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)
                        != 0u;
                caps.memory.hostVisible = caps.memory.hostVisible
                    || (memory.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)
                        != 0u;
#if !defined(ARP_RHI_NO_VMA)
                constexpr auto hostDeviceFlags =
                    VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
                caps.memory.hostVisibleDeviceLocalBuffers =
                    caps.memory.hostVisibleDeviceLocalBuffers
                    || (desc_.enableVmaAllocator && !desc_.runtime->syntheticRuntime()
                        && (memory.memoryTypes[i].propertyFlags & hostDeviceFlags)
                            == hostDeviceFlags);
#endif
            }
        } else if (desc_.runtime) {
            if (const auto channel = diagnosticLease())
                channel->report(
                    rhi::Status::failure(desc_.runtime->coreQueueCapabilityDiagnostic()),
                    rhi::DiagnosticOperation::Preparation);
        }
        caps.explicitFeatures.pushConstants = nativeAvailable
            && rhi::semantics::hasNativeFeature(
                desc_.capabilityContract, rhi::semantics::NativeBackendFeature::PushConstants);
        caps.explicitFeatures.secondaryCommandBuffers = nativeAvailable
            && rhi::semantics::hasNativeFeature(desc_.capabilityContract,
                rhi::semantics::NativeBackendFeature::SecondaryCommandBuffers);
        caps.memory.transientAliasing = false;
        // RuntimeFeatureCapabilities now driven by EngineFallbackPlan,
        // not raw native feature queries.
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
            {rhi::EngineFeature::MultiDrawIndirectCount, {}},
        };
        auto plan =
            rhi::semantics::buildNativeEngineFallbackPlan(desc_.capabilityContract, requirements);
        plan.applyTo(caps);
        caps.features.timelineSync = caps.features.timelineSync && desc_.runtime
            && desc_.runtime->timelineSemaphoreEnabled();
        const auto vkGetPhysicalDeviceFormatProperties = desc_.runtime
            ? reinterpret_cast<PFN_vkGetPhysicalDeviceFormatProperties>(
                  desc_.runtime->getInstanceProcAddr("vkGetPhysicalDeviceFormatProperties"))
            : nullptr;
        if (desc_.runtime && !desc_.runtime->syntheticRuntime()
            && desc_.runtime->physicalDevice() != VK_NULL_HANDLE
            && vkGetPhysicalDeviceFormatProperties) {
            const auto& limits = desc_.runtime->nativeLimits();
            VkFormatProperties depthProperties{};
            vkGetPhysicalDeviceFormatProperties(
                desc_.runtime->physicalDevice(), VK_FORMAT_D32_SFLOAT, &depthProperties);
            constexpr VkFormatFeatureFlags kSampledDepthFeatures =
                VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT
                | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
            auto& compute = caps.computeResources;
            compute.sampledDepthTexture =
                (depthProperties.optimalTilingFeatures & kSampledDepthFeatures)
                == kSampledDepthFeatures;
            compute.maxComputeWorkgroupInvocations = limits.maxComputeWorkGroupInvocations;
            compute.maxComputeWorkgroupSizeX = limits.maxComputeWorkGroupSize[0];
            compute.maxComputeWorkgroupSizeY = limits.maxComputeWorkGroupSize[1];
            compute.maxComputeWorkgroupSizeZ = limits.maxComputeWorkGroupSize[2];
            compute.maxComputeWorkgroupCountX = limits.maxComputeWorkGroupCount[0];
            compute.maxComputeWorkgroupCountY = limits.maxComputeWorkGroupCount[1];
            compute.maxComputeWorkgroupCountZ = limits.maxComputeWorkGroupCount[2];
            compute.maxUniformBufferBindingsPerStage = limits.maxPerStageDescriptorUniformBuffers;
            compute.maxUniformBufferBindingSizeBytes = limits.maxUniformBufferRange;
            compute.maxSampledTextureBindingsPerStage = limits.maxPerStageDescriptorSampledImages;
            compute.maxTexture2DDimension = limits.maxImageDimension2D;
            compute.maxComputeWorkgroupMemoryBytes = limits.maxComputeSharedMemorySize;
            compute.maxStorageBufferBindingsPerStage = limits.maxPerStageDescriptorStorageBuffers;
            compute.maxStorageBufferBindingSizeBytes = limits.maxStorageBufferRange;
            const bool complete = compute.sampledDepthTexture && caps.features.computeDispatch
                && caps.features.storageBufferBinding
                && compute.maxComputeWorkgroupInvocations != 0u
                && compute.maxComputeWorkgroupSizeX != 0u && compute.maxComputeWorkgroupSizeY != 0u
                && compute.maxComputeWorkgroupMemoryBytes != 0u
                && compute.maxStorageBufferBindingsPerStage != 0u
                && compute.maxStorageBufferBindingSizeBytes != 0u;
            compute.mode =
                complete ? rhi::CapabilityMode::Native : rhi::CapabilityMode::DiagnosticFailure;
        }
        caps.features.timestampQueries = discoverTimestampQueriesSupported();
        // The whole RHI BC capability is optional in Vulkan. Publish it only
        // after querying every BC format exposed by this RHI (BC1, BC3, and
        // both BC7 color spaces) for sampled + transfer-destination usage.
        // Synthetic runtimes stay fail-closed and use decoded assets.
        caps.features.textureCompressionBc = false;
        if (desc_.runtime && !desc_.runtime->syntheticRuntime()
            && desc_.runtime->physicalDevice() != VK_NULL_HANDLE
            && vkGetPhysicalDeviceFormatProperties) {
            constexpr VkFormatFeatureFlags kUploadAndSample =
                VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
            const auto supportsSampledUpload = [&](VkFormat format) {
                VkFormatProperties properties{};
                vkGetPhysicalDeviceFormatProperties(
                    desc_.runtime->physicalDevice(), format, &properties);
                return (properties.optimalTilingFeatures & kUploadAndSample) == kUploadAndSample;
            };
            caps.features.textureCompressionBc =
                supportsSampledUpload(VK_FORMAT_BC1_RGBA_UNORM_BLOCK)
                && supportsSampledUpload(VK_FORMAT_BC3_UNORM_BLOCK)
                && supportsSampledUpload(VK_FORMAT_BC7_UNORM_BLOCK)
                && supportsSampledUpload(VK_FORMAT_BC7_SRGB_BLOCK);
            caps.features.r32FloatSampledUpload = supportsSampledUpload(VK_FORMAT_R32_SFLOAT);
        }

        // ExplicitMemoryControl says that Vulkan can express aliasing, not
        // that this backend currently has the required bounded heap pool.
        // Do not expose a native capability until its lowering avoids
        // per-frame VkDeviceMemory allocation and has a deterministic budget
        // and reuse policy. This is an explicit L2 capability degradation;
        // FrameGraph then selects its non-alias transient path, matching the
        // existing Metal/WebGPU lowering contract.
        if (heapPlacement_.admissionDiagnostic()) {
            caps.memory.transientAliasing = false;
            caps.features.transientAliasing = false;
        }

        // Track A P2: persistent lowering plan (built once at device creation).
        {
            auto pcPlan = desc_.pushConstantLoweringPlan;
            rhi::semantics::applyPushConstantLoweringPlan(caps, pcPlan);
        }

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

    rhi::AllocatorBackingObservation observeAllocatorBacking(std::uint32_t version) const override
    {
        return allocator_.observeBacking(version);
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

        const auto pageSize = desc_.uploadStagingPageSizeBytes;
        const auto maxPageCount = static_cast<std::uint64_t>(desc_.uploadStagingMaxPageCount);
        if (pageSize != 0u && maxPageCount != 0u
            && pageSize <= std::numeric_limits<std::uint64_t>::max() / maxPageCount) {
            const auto staging = stagingUploadPool_.stats();
            if (staging.boundedCapacity) {
                report.category(rhi::semantics::PhysicalBudgetCategory::UploadStaging) =
                    rhi::semantics::observedPhysicalBudgetObservation(
                        rhi::semantics::PhysicalBudgetUnit::Bytes,
                        pageSize * maxPageCount,
                        staging.allocatedBytes,
                        staging.peakAllocatedBytes,
                        staging.failedAllocationCount,
                        staging.liveSliceCount,
                        staging.retiredSliceCount,
                        rhi::semantics::PhysicalBudgetChargeRelation::OverlapsResourceAllocation);
            }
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
        if (directObjectBudget_) {
            const auto direct = directObjectBudget_->stats();
            report.category(rhi::semantics::PhysicalBudgetCategory::DirectPipelineObjects) =
                rhi::semantics::observedPhysicalBudgetObservation(
                    rhi::semantics::PhysicalBudgetUnit::PipelineEntries,
                    direct.pipelineObjectCapacity,
                    direct.currentPipelineObjects,
                    direct.peakPipelineObjects,
                    direct.pipelineRejectionCount,
                    direct.currentPipelineObjects);
            report.category(rhi::semantics::PhysicalBudgetCategory::DirectDescriptorArenas) =
                rhi::semantics::observedPhysicalBudgetObservation(
                    rhi::semantics::PhysicalBudgetUnit::Descriptors,
                    direct.descriptorCapacity,
                    direct.currentDescriptors,
                    direct.peakDescriptors,
                    direct.descriptorRejectionCount,
                    direct.currentDescriptorReservations);
        }
        return report;
    }

    rhi::GpuTimingSample latestGpuTiming() const override
    {
        return latestVulkanRhiGpuTimingSample(*desc_.runtime);
    }

    rhi::semantics::UploadStagingReadiness uploadStagingReadiness() const override
    {
        return {
            rhi::semantics::UploadStagingReadinessStatus::Available,
            stagingUploadPool_.completedSubmissionEpoch(),
            nullptr,
        };
    }

    rhi::GpuQueue& queue() override { return queue_; }

    void waitIdle() override
    {
        const auto runtime = nativeResources_.runtime();
        if (const auto* diagnostic = waitIdleAndRetireVulkanRhiSubmittedCommands(runtime))
            throw core::DiagnosticError(diagnostic);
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
        const auto runtime = nativeResources_.runtime();
        if (!runtime || runtime->syntheticRuntime() || !runtime->logicalDevice()) {
            report.diagnosticId = "ARP-RHI-VULKAN-SHUTDOWN-DRAIN-NATIVE-RUNTIME-UNAVAILABLE";
        } else if (runtime->surface() && !runtime->presentFenceEnabled()) {
            report.diagnosticId = "ARP-RHI-VULKAN-SHUTDOWN-DRAIN-PRESENT-UNAVAILABLE";
        } else {
            std::pmr::string diagnostics;
            const bool commandsComplete =
                drainVulkanRhiSubmittedCommandsUntil(*runtime, request.deadline, diagnostics);
            const bool presentsComplete = commandsComplete
                && (!runtime->surface()
                    || runtime->drainPresentFencesUntil(request.deadline, diagnostics));
            if (commandsComplete && presentsComplete
                && pendingVulkanRhiSwapchainLifetimes(runtime) != 0u) {
                report.diagnosticId = "RHI-VULKAN-SHUTDOWN-SWAPCHAIN-RETIREMENT-PENDING";
            } else if (commandsComplete && presentsComplete) {
                report.outcome = rhi::semantics::ShutdownDrainOutcome::Native;
                report.state = rhi::semantics::ShutdownDrainState::Completed;
            } else {
                report.diagnosticId = diagnostics;
                if (diagnostics == "RHI-VULKAN-COMPLETION-DEADLINE-EXPIRED") {
                    report.state = rhi::semantics::ShutdownDrainState::DeadlineExpired;
                }
            }
        }
        rhi::semantics::finalizeShutdownDrainTiming(
            report, started, request, std::chrono::steady_clock::now());
        return report;
    }

    rhi::GpuQueue* computeQueue() override
    {
        // This backend executes through its graphics queue. A distinct compute
        // queue is unavailable until native queue ownership and ordering exist.
        return nullptr;
    }

private:
    rhi::Result<core::UniquePtr<rhi::GpuBuffer>> executeBufferCreation(
        const rhi::BufferDesc& desc) override
    {
        using BufferResult = rhi::Result<core::UniquePtr<rhi::GpuBuffer>>;
        auto nativeResource = nativeResources_.createBuffer(desc);
        if (!nativeResource.success || !nativeResource.payload) {
            return BufferResult::failure(
                desc.hostVisibleDeviceLocal.requested() && !nativeResource.diagnostics.empty()
                    ? nativeResource.diagnostics.c_str()
                    : "RHI-VULKAN-NATIVE-CREATION-FAILED");
        }
        auto allocation = nativeResource.allocation;
        if (!allocation.success) {
            return BufferResult::failure("RHI-VULKAN-NATIVE-CREATION-FAILED");
        }
        const auto id = nextResourceId();
        if (std::getenv("ARP_FORWARD_PLUS_BUFFER_TRACE") != nullptr && nativeResource.payload) {
            std::cerr << "[vulkan-buffer-create] id=" << id.value << " label=" << desc.label.c_str()
                      << " vkBuffer=" << nativeResource.payload->backendVulkanBufferHandle()
                      << " mapped=" << nativeResource.payload->backendMappedData()
                      << " size=" << desc.sizeBytes << '\n';
        }
        auto buffer =
            createVulkanRhiBuffer(id, desc, allocation, nativeResource.payload, resourceRegistry_);
        // Publish the weak native registration only after the owned wrapper
        // exists. Wrapper-allocation failure must not leave a weak control block
        // charged to its CPU quota until an unrelated creation prunes it.
        if (buffer && nativeResource.payload) {
            resourceRegistry_->registerResource(id, nativeResource.payload);
            resourceRegistry_->registerBufferObject(id, *buffer);
        }
        return BufferResult::success(std::move(buffer));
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
            return rhi::Status::failure("Vulkan RHI buffer write desc is invalid");
        }
        const auto payload = resourceRegistry_->payload(buffer.id());
        if (!payload
            || !core::SharedOwnerProjection::sameOwner(payload, vulkanRhiNativePayload(buffer)))
            return rhi::Status::failure("RHI-VULKAN-BUFFER-WRITE-ORIGINAL-OWNER");
        if (auto runtime = nativeResources_.runtime(); runtime && runtime->syntheticRuntime()) {
            return rhi::Status::success();
        }
        auto* mapped = payload ? payload->backendMappedData() : nullptr;
        if (!mapped) {
            return rhi::Status::failure(
                "Vulkan RHI buffer write requires mapped native upload memory");
        }
        std::memcpy(static_cast<unsigned char*>(mapped) + offsetBytes, data, sizeBytes);
        if (const auto status = payload->backendFlushMappedWriteBounded(offsetBytes, sizeBytes);
            !status) {
            payload->originalHostInitializedObject_ = nullptr;
            payload->originalFrozenHostInitialization_.store(false, std::memory_order_release);
            payload->originalHostInitialization_.reset();
            payload->originalHostInitializedBytes_ = 0u;
            return status;
        }
        if (!offsetBytes && sizeBytes == buffer.desc().sizeBytes) {
            payload->originalHostInitializedObject_ = &buffer;
            payload->originalFrozenHostInitialization_.store(false, std::memory_order_release);
            payload->originalHostInitialization_.reset();
            if (const auto initial = buffer.observeOriginalCommittedState())
                payload->originalHostInitialization_.emplace(*initial);
            payload->originalHostInitializedBytes_ = sizeBytes;
        }
        if (std::getenv("ARP_FORWARD_PLUS_BUFFER_TRACE") != nullptr && offsetBytes == 0u
            && sizeBytes >= 16u) {
            const auto* words = static_cast<const std::uint32_t*>(data);
            std::cerr << "[vulkan-buffer-trace] id=" << buffer.id().value
                      << " label=" << buffer.desc().label.c_str() << " vkBuffer="
                      << (payload ? payload->backendVulkanBufferHandle() : VK_NULL_HANDLE)
                      << " mapped=" << mapped << " size=" << sizeBytes << " words=" << words[0]
                      << ',' << words[1] << ',' << words[2] << ',' << words[3] << '\n';
        }
        return rhi::Status::success();
    }

public:
private:
    rhi::Result<core::UniquePtr<rhi::GpuBufferView>> executeBufferViewCreation(
        const rhi::GpuBuffer& buffer, const rhi::BufferViewDesc& desc) override
    {
        using ViewResult = rhi::Result<core::UniquePtr<rhi::GpuBufferView>>;
        if (!resourceRegistry_->payload(buffer.id()))
            return ViewResult::failure("RHI-VULKAN-NATIVE-CREATION-FAILED");
        return ViewResult::success(createVulkanRhiBufferView(nextResourceId(), buffer.id(), desc));
    }

public:
private:
    rhi::Result<core::UniquePtr<rhi::GpuTexture>> executeTextureCreation(
        const rhi::TextureDesc& desc) override
    {
        return createTexturePayload(desc, 0u, nullptr);
    }

public:
    rhi::Result<core::UniquePtr<rhi::GpuTexture>> createOriginalContentTexturePayload(
        const rhi::TextureDesc& desc,
        const rhi::OriginalTextureContentCreationContract::Decision& decision,
        const rhi::OriginalTextureContentCreationBudget& budget) override
    {
        using TextureResult = rhi::Result<core::UniquePtr<rhi::GpuTexture>>;
        const char* diagnostic = nullptr;
        auto runtime = nativeResources_.runtime();
        if (!rhi::OriginalTextureContentCreationContract::hasNativeAllocationBudget(
                decision.contractVersion)
            || !decision.exclusiveCreationAvailable
            || budget.contractVersion != decision.contractVersion
            || !budget.maxNativeAllocationBytes
            || desc.initialState != rhi::ResourceState::Undefined) {
            diagnostic = "RHI-VULKAN-CONTENT-CREATION-PROFILE";
            return TextureResult::failure(diagnostic);
        }
        if (!runtime || !runtime->valid() || runtime->syntheticRuntime()) {
            diagnostic = "RHI-VULKAN-CONTENT-CREATION-AUTHENTIC-RUNTIME";
            return TextureResult::failure(diagnostic);
        }
        auto texture = createTexturePayload(desc, budget.maxNativeAllocationBytes, &diagnostic);
        if (!texture)
            return TextureResult::failure(diagnostic);
        return completeOriginalResourceCreation(std::move(texture).takeValue());
    }

    rhi::Result<std::uint64_t> queryOriginalContentTextureAllocationPayload(
        const rhi::TextureDesc& desc) override
    {
        const char* diagnostic = nullptr;
        const auto bytes = nativeResources_.queryTextureAllocationBytes(desc, diagnostic);
        if (!bytes)
            return rhi::Result<std::uint64_t>::failure(diagnostic);
        return rhi::Result<std::uint64_t>::success(bytes);
    }

    rhi::Result<core::UniquePtr<rhi::GpuTexture>> createTexturePayload(const rhi::TextureDesc& desc,
        std::uint64_t maxNativeAllocationBytes,
        const char** diagnostic)
    {
        using TextureResult = rhi::Result<core::UniquePtr<rhi::GpuTexture>>;
        const auto reject = [&](const char* id) -> TextureResult {
            if (diagnostic)
                *diagnostic = id;
            return TextureResult::failure(id);
        };
        if (desc.format == rhi::TextureFormat::R32Float
            && (static_cast<std::uint32_t>(desc.usage)
                   & static_cast<std::uint32_t>(rhi::TextureUsage::Sampled))
                != 0u
            && (static_cast<std::uint32_t>(desc.usage)
                   & static_cast<std::uint32_t>(rhi::TextureUsage::CopyDst))
                != 0u
            && !capabilities().features.r32FloatSampledUpload) {
            return reject("RHI-VULKAN-CONTENT-CREATION-CAPABILITY");
        }
        if (rhi::isBlockCompressed(desc.format) && !capabilities().features.textureCompressionBc) {

            return reject("RHI-VULKAN-CONTENT-CREATION-CAPABILITY");
        }
        auto nativeResource = nativeResources_.createTexture(desc, maxNativeAllocationBytes);
        if (maxNativeAllocationBytes && !nativeResource.success)
            return reject(
                nativeResource.diagnostics == "RHI-VULKAN-CONTENT-CREATION-NATIVE-CAPACITY"
                    ? "RHI-VULKAN-CONTENT-CREATION-NATIVE-CAPACITY"
                    : nativeResource.diagnostics == "RHI-VULKAN-CONTENT-CREATION-DEVICE-CAPACITY"
                    ? "RHI-VULKAN-CONTENT-CREATION-DEVICE-CAPACITY"
                    : "RHI-VULKAN-CONTENT-CREATION-NATIVE-ALLOCATION");
        if (!nativeResource.success || !nativeResource.payload)
            return reject("RHI-VULKAN-NATIVE-CREATION-FAILED");
        auto allocation = nativeResource.allocation;
        if (!allocation.success) {
            return reject("RHI-VULKAN-CONTENT-CREATION-CAPABILITY");
        }
        const auto id = nextResourceId();
        resourceRegistry_->registerTexture(id, nativeResource.payload);
        // VkImage creation has no implicit layout transition.  Keeping a
        // caller-declared ShaderRead/ColorAttachment state here would make the
        // L2 tracker disagree with Vulkan's actual UNDEFINED layout and skip
        // the first required barrier.  Native textures therefore always enter
        // the command stream as Undefined; their first use must explicitly
        // lower a ResourceBarrierDesc.
        auto trackedDesc = desc;
        trackedDesc.initialState = rhi::ResourceState::Undefined;
        try {
            auto result = createVulkanRhiTexture(
                id, trackedDesc, allocation, nativeResource.payload, resourceRegistry_);
            if (!result) {
                resourceRegistry_->unregisterResource(id);
                return reject("RHI-VULKAN-CONTENT-CREATION-REGISTRATION");
            }
            if (diagnostic)
                *diagnostic = result ? nullptr : "RHI-VULKAN-CONTENT-CREATION-REGISTRATION";
            return TextureResult::success(std::move(result));
        } catch (...) {
            resourceRegistry_->unregisterResource(id);
            throw;
        }
    }

private:
    rhi::Status executeTexturePoolReuse(rhi::GpuTexture& texture) override
    {
        if (!vulkanRhiTextureRegistryMatches(texture, resourceRegistry_))
            return rhi::Status::failure("RHI-POOL-REUSE-TEXTURE-BACKEND-MISMATCH");
        if (const auto* diagnostic = poolReuseStateDiagnostic(texture))
            return rhi::Status::failure(diagnostic);
        if (texture.state() == rhi::ResourceState::Undefined)
            return rhi::Status::success();
        const auto result = transitionVulkanRhiTexture(texture,
            rhi::ResourceBarrierDesc{texture.id(),
                rhi::defaultTextureSubresourceRange(texture.desc()),
                texture.state(),
                rhi::ResourceState::Undefined});
        return result.status();
    }

    rhi::Status executeBufferPoolReuse(rhi::GpuBuffer& buffer) override
    {
        if (!vulkanRhiBufferRegistryMatches(buffer, resourceRegistry_))
            return rhi::Status::failure("RHI-POOL-REUSE-BUFFER-BACKEND-MISMATCH");
        if (const auto* diagnostic = poolReuseStateDiagnostic(buffer))
            return rhi::Status::failure(diagnostic);
        if (buffer.state() == rhi::ResourceState::Undefined)
            return rhi::Status::success();
        const auto result = transitionVulkanRhiBuffer(buffer,
            rhi::ResourceBarrierDesc{
                buffer.id(), {}, buffer.state(), rhi::ResourceState::Undefined});
        return result.status();
    }

private:
    rhi::Result<core::UniquePtr<rhi::GpuMemoryHeap>> executeMemoryHeapCreation(
        std::uint64_t sizeBytes, std::uint64_t alignmentBytes, rhi::MemoryUsage usage) override
    {
        using HeapResult = rhi::Result<core::UniquePtr<rhi::GpuMemoryHeap>>;
        return createOriginalMemoryHeap([&]() -> HeapResult {
            const char* diagnostic = nullptr;
            auto heap = heapPlacement_.createHeap(sizeBytes, alignmentBytes, usage, diagnostic);
            if (!heap)
                return HeapResult::failure(
                    diagnostic ? diagnostic : "RHI-ORIGINAL-REGISTRATION-CANDIDATE-MISSING");
            return HeapResult::success(std::move(heap));
        });
    }

public:
private:
    rhi::Result<core::UniquePtr<rhi::GpuTexture>> executePlacedTextureCreation(
        const rhi::TextureDesc& desc,
        const rhi::GpuMemoryHeap& heap,
        std::uint64_t offsetBytes) override
    {
        using TextureResult = rhi::Result<core::UniquePtr<rhi::GpuTexture>>;
        if (const auto* diagnostic = originalMemoryHeapPlacementDiagnostic(heap)) {
            return TextureResult::failure(diagnostic);
        }
        auto result = heapPlacement_.createPlaced(desc, heap, offsetBytes);
        if (!result.payload) {
            return TextureResult::failure(result.diagnostic);
        }
        try {
            const auto id = nextResourceId();
            auto texture = createVulkanRhiTexture(
                id, desc, result.allocation, result.payload, resourceRegistry_);
            // The wrapper removes its own weak registration on every later
            // failure. Before it exists, no registry entry may retain a failed
            // payload's control block under the caller's CPU quota.
            if (texture) {
                resourceRegistry_->registerTexture(id, result.payload);
                resourceRegistry_->registerTextureObject(id, *texture);
            }
            return TextureResult::success(std::move(texture));
        } catch (const std::bad_alloc&) {
            return TextureResult::failure("RHI-VULKAN-HEAP-HOST-ALLOCATION-FAILED");
        }
    }

public:
    ::arp::rhi::Result<::arp::rhi::TexturePlacementRequirements> executeTexturePlacementQuery(
        const rhi::TextureDesc& desc) override
    {
        using Output = ::arp::rhi::Result<::arp::rhi::TexturePlacementRequirements>;
        const char* diagnostic = nullptr;
        const auto requirements = heapPlacement_.query(desc, diagnostic);
        if (diagnostic)
            return Output::failure(diagnostic);
        return Output::success(requirements);
    }

private:
    rhi::Result<core::UniquePtr<rhi::GpuTextureView>> executeTextureViewCreation(
        const rhi::GpuTexture& texture, const rhi::TextureViewDesc& desc) override
    {
        if (!resourceRegistry_->payload(texture.id()))
            return rhi::Result<core::UniquePtr<rhi::GpuTextureView>>::failure(
                "RHI-VULKAN-NATIVE-CREATION-FAILED");
        auto resolved = resolvedTextureViewDesc(texture, desc);
        const auto runtime = nativeResources_.runtime();
        const auto parent = resourceRegistry_->payload(texture.id());
        PFN_vkDestroyImageView destroy = nullptr;
        VkImageView handle = VK_NULL_HANDLE;
        if (!runtime || !runtime->valid())
            return rhi::Result<core::UniquePtr<rhi::GpuTextureView>>::failure(
                "RHI-VULKAN-NATIVE-CREATION-FAILED");
        if (!runtime->syntheticRuntime()) {
            const auto address = runtime->getDeviceProcAddr("vkDestroyImageView");
            static_assert(sizeof(destroy) == sizeof(address));
            std::memcpy(&destroy, &address, sizeof(destroy));
            if (!destroy)
                return rhi::Result<core::UniquePtr<rhi::GpuTextureView>>::failure(
                    "RHI-VULKAN-NATIVE-CREATION-FAILED");
            VkImageViewCreateInfo info{};
            info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
            info.image = parent->backendVulkanImageHandle();
            info.viewType = imageViewTypeFor(resolved.dimension);
            info.format = parent->backendVulkanImageFormat();
            info.subresourceRange = {imageAspectFor(resolved.aspect),
                resolved.baseMipLevel,
                resolved.mipLevelCount,
                resolved.baseArrayLayer,
                resolved.arrayLayerCount};
            if (info.format == VK_FORMAT_UNDEFINED
                || nativeResources_.createOriginalDescriptorImageView(info, handle) != VK_SUCCESS)
                return rhi::Result<core::UniquePtr<rhi::GpuTextureView>>::failure(
                    "RHI-VULKAN-NATIVE-CREATION-FAILED");
        }
        // Construct under RAII before publishing the wrapper or registry entry.
        // Allocation failure must also destroy the unissued native view.
        std::shared_ptr<NativeTextureViewPayload> viewNativePayload;
        try {
            viewNativePayload = core::makeShared<NativeTextureViewPayload>(
                parent, resolved, runtime, handle, destroy);
        } catch (...) {
            if (handle && destroy)
                destroy(runtime->logicalDevice(), handle, nullptr);
            throw;
        }
        auto view = createVulkanRhiTextureView(
            nextResourceId(), texture.id(), resolved, viewNativePayload, resourceRegistry_);
        if (view) {
            resourceRegistry_->registerResource(view->id(), viewNativePayload, texture.id());
        }
        return rhi::Result<core::UniquePtr<rhi::GpuTextureView>>::success(std::move(view));
    }

    rhi::Result<core::UniquePtr<rhi::GpuSampler>> executeSamplerCreation(
        const rhi::SamplerDesc& desc) override
    {
        using SamplerResult = rhi::Result<core::UniquePtr<rhi::GpuSampler>>;
        auto nativeSampler = nativeResources_.createSampler(desc);
        if (!nativeSampler.success || !nativeSampler.payload)
            return SamplerResult::failure("RHI-VULKAN-NATIVE-CREATION-FAILED");
        auto sampler = createVulkanRhiSampler(
            nextResourceId(), desc, nativeSampler.payload, resourceRegistry_);
        if (sampler)
            resourceRegistry_->registerResource(sampler->id(), nativeSampler.payload);
        return SamplerResult::success(std::move(sampler));
    }

    ::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::PipelineLayout>>
    executePipelineLayoutCreation(const rhi::PipelineLayoutDesc& desc) override
    {
        using Output = ::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::PipelineLayout>>;
        auto reservation =
            reserveDirectPipeline(rhi::semantics::DirectObjectBudgetKind::PipelineLayout);
        if (!reservation.success)
            return Output::failure("RHI-DIRECT-PIPELINE-BUDGET");
        {
            auto candidate = createVulkanRhiPipelineLayout(desc, std::move(reservation.lease));
            return candidate ? Output::success(std::move(candidate))
                             : Output::failure("RHI-VULKAN-PIPELINE-LAYOUT-CREATION-FAILED");
        }
    }

    rhi::PipelineValidationReport validateRenderPipeline(
        const rhi::RenderPipelineDesc& desc) override
    {
        return validateVulkanRhiRenderPipeline(desc);
    }

    rhi::PipelineValidationReport validateComputePipeline(
        const rhi::ComputePipelineDesc& desc) override
    {
        return validateVulkanRhiComputePipeline(desc);
    }

    ::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::RenderPipeline>>
    executeRenderPipelineCreation(const rhi::RenderPipelineDesc& desc) override
    {
        using Output = ::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::RenderPipeline>>;
        // Capability lowering gate: run the L2 lowering decision (which
        // includes validateRenderPipelineState plus per-backend capability
        // checks such as the Vulkan depthBiasClamp feature, VUID-00754)
        // before any native allocation. A descriptor the device cannot lower
        // must fail closed instead of reaching the native pipeline builder
        // where the unsupported state would be silently dropped.
        const auto decision = rhi::semantics::lowerRenderPipelineState(
            desc_.capabilityContract, ::arp::rhi::buildRenderPipelineLoweringInput(desc));
        if (!decision.success) {
            return Output::failure(decision.diagnostics.c_str());
        }
        auto reservation =
            reserveDirectPipeline(rhi::semantics::DirectObjectBudgetKind::RenderPipeline);
        if (!reservation.success)
            return Output::failure("RHI-DIRECT-PIPELINE-BUDGET");
        std::shared_ptr<void> lease;
        if (directObjectBudget_)
            lease = core::makeShared<rhi::semantics::DirectObjectBudgetLease>(
                std::move(reservation.lease));
        return createVulkanRhiRenderPipeline(desc, nativeResources_, std::move(lease));
    }

    rhi::Result<std::shared_ptr<const rhi::OriginalGraphicsPipelineCreation>>
    executeOriginalSynchronousGraphicsCreation(
        const std::shared_ptr<const rhi::OriginalGraphicsPipelineInput>& input,
        const std::shared_ptr<rhi::PipelineLayout>& layout,
        const rhi::RenderPipelineDesc& authored,
        const rhi::OriginalSynchronousGraphicsCreationBudget& budget,
        const std::shared_ptr<core::CpuMemoryQuota>& ownerQuota,
        const std::shared_ptr<core::CpuMemoryQuota>& nativeQuota) override
    {
        using CreationResult =
            rhi::Result<std::shared_ptr<const rhi::OriginalGraphicsPipelineCreation>>;
        const char* diagnostic = nullptr;
        diagnostic = rhi::OriginalSynchronousGraphicsCreationContract::validateBudget(budget);
        if (diagnostic)
            return CreationResult::failure(diagnostic);
        if (!nativeQuota || nativeQuota->limitBytes() != budget.maxCpuNativeBytes) {
            diagnostic = "RHI-SYNC-GRAPHICS-CREATION-QUOTA";
            return CreationResult::failure(diagnostic);
        }
        try {
            core::CpuMemoryQuotaScope scope(nativeQuota);
            const auto lowering = rhi::semantics::lowerRenderPipelineState(
                desc_.capabilityContract, ::arp::rhi::buildRenderPipelineLoweringInput(authored));
            if (!lowering.success) {
                diagnostic = "RHI-SYNC-GRAPHICS-CREATION-STATE-LOWERING";
                return CreationResult::failure(diagnostic);
            }
            auto reservation =
                reserveDirectPipeline(rhi::semantics::DirectObjectBudgetKind::RenderPipeline);
            if (!reservation.success) {
                diagnostic = "RHI-SYNC-GRAPHICS-CREATION-DIRECT-BUDGET";
                return CreationResult::failure(diagnostic);
            }
            return VulkanOriginalArtifactGraphicsCreation::create(*this,
                nativeResources_,
                input,
                layout,
                authored,
                budget,
                ownerQuota,
                nativeQuota,
                std::move(reservation.lease));
        } catch (const std::bad_alloc&) {
            diagnostic = "RHI-SYNC-GRAPHICS-CREATION-ALLOCATION";
            return CreationResult::failure(diagnostic);
        }
    }

    rhi::Result<std::shared_ptr<const rhi::OriginalComputePipelineCreation>>
    executeOriginalSynchronousComputeCreation(
        const std::shared_ptr<const rhi::OriginalSingleEntryPipelineInput>& input,
        const std::shared_ptr<rhi::PipelineLayout>& layout,
        const rhi::ComputePipelineDesc& authored,
        const rhi::OriginalSynchronousComputeCreationBudget& budget,
        const std::shared_ptr<core::CpuMemoryQuota>& ownerQuota,
        const std::shared_ptr<core::CpuMemoryQuota>& nativeQuota) override
    {
        using CreationResult =
            rhi::Result<std::shared_ptr<const rhi::OriginalComputePipelineCreation>>;
        const char* diagnostic = nullptr;
        diagnostic = rhi::OriginalSynchronousComputeCreationContract::validateBudget(budget);
        if (diagnostic)
            return CreationResult::failure(diagnostic);
        if (!nativeQuota || nativeQuota->limitBytes() != budget.maxCpuNativeBytes) {
            diagnostic = "RHI-SYNC-COMPUTE-CREATION-QUOTA";
            return CreationResult::failure(diagnostic);
        }
        try {
            core::CpuMemoryQuotaScope scope(nativeQuota);
            const auto lowering = rhi::semantics::lowerComputePipelineState(
                desc_.capabilityContract, ::arp::rhi::buildComputePipelineLoweringInput(authored));
            if (!lowering.success) {
                diagnostic = "RHI-SYNC-COMPUTE-CREATION-STATE-LOWERING";
                return CreationResult::failure(diagnostic);
            }
            auto reservation =
                reserveDirectPipeline(rhi::semantics::DirectObjectBudgetKind::ComputePipeline);
            if (!reservation.success) {
                diagnostic = "RHI-SYNC-COMPUTE-CREATION-DIRECT-BUDGET";
                return CreationResult::failure(diagnostic);
            }
            return VulkanOriginalArtifactComputeCreation::create(*this,
                nativeResources_,
                input,
                layout,
                authored,
                budget,
                ownerQuota,
                nativeQuota,
                std::move(reservation.lease));
        } catch (const std::bad_alloc&) {
            diagnostic = "RHI-SYNC-COMPUTE-CREATION-ALLOCATION";
            return CreationResult::failure(diagnostic);
        }
    }

    rhi::Result<core::UniquePtr<rhi::ComputePipeline>> createAcceptedOriginalComputePipeline(
        const rhi::ComputePipelineDesc& definition,
        const std::shared_ptr<const rhi::OriginalComputePipelineCreation>& creation,
        const std::shared_ptr<core::CpuMemoryQuota>& quota) override
    {
        using CandidateResult = rhi::Result<core::UniquePtr<rhi::ComputePipeline>>;
        const char* diagnostic = nullptr;
        auto candidate = VulkanAcceptedOriginalComputePipelineFactory::create(
            definition, creation, quota, desc_.runtime.get(), diagnostic);
        return candidate ? CandidateResult::success(std::move(candidate))
                         : CandidateResult::failure(
                               diagnostic ? diagnostic : "RHI-ORIGINAL-PIPELINE-FACTORY-FAILED");
    }

    rhi::Result<core::UniquePtr<rhi::RenderPipeline>> createAcceptedOriginalGraphicsPipeline(
        const rhi::RenderPipelineDesc& definition,
        const std::shared_ptr<const rhi::OriginalGraphicsPipelineCreation>& creation,
        const std::shared_ptr<core::CpuMemoryQuota>& quota) override
    {
        using CandidateResult = rhi::Result<core::UniquePtr<rhi::RenderPipeline>>;
        const char* diagnostic = nullptr;
        auto candidate = VulkanAcceptedOriginalGraphicsPipelineFactory::create(
            definition, creation, quota, desc_.runtime.get(), diagnostic);
        return candidate ? CandidateResult::success(std::move(candidate))
                         : CandidateResult::failure(
                               diagnostic ? diagnostic : "RHI-ORIGINAL-PIPELINE-FACTORY-FAILED");
    }

    ::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::ComputePipeline>>
    executeComputePipelineCreation(const rhi::ComputePipelineDesc& desc) override
    {
        using Output = ::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::ComputePipeline>>;
        // Capability lowering gate: run the L2 compute lowering decision
        // (which includes validateComputePipelineState) before any native
        // allocation. A descriptor the device cannot lower must fail closed
        // instead of reaching the native compute pipeline builder.
        const auto decision = rhi::semantics::lowerComputePipelineState(
            desc_.capabilityContract, ::arp::rhi::buildComputePipelineLoweringInput(desc));
        if (!decision.success) {
            return Output::failure(decision.diagnostics.c_str());
        }
        auto reservation =
            reserveDirectPipeline(rhi::semantics::DirectObjectBudgetKind::ComputePipeline);
        if (!reservation.success)
            return Output::failure("RHI-DIRECT-PIPELINE-BUDGET");
        std::shared_ptr<void> lease;
        if (directObjectBudget_)
            lease = core::makeShared<rhi::semantics::DirectObjectBudgetLease>(
                std::move(reservation.lease));
        return createVulkanRhiComputePipeline(desc, nativeResources_, std::move(lease));
    }

    ::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::DescriptorArena>>
    executeDescriptorArenaCreation(const rhi::DescriptorArenaDesc& desc) override
    {
        return createVulkanRhiDescriptorArena(
            desc, nativeResources_, resourceRegistry_, true, directObjectBudget_);
    }

    ::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::CommandEncoder>>
    executeCommandEncoderCreation(const rhi::CommandEncoderDesc& commandDesc) override
    {
        using Output = ::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::CommandEncoder>>;
        if (const auto* id = beginCommandPreparation())
            return Output::failure(id);
        return createVulkanRhiCommandEncoder(nativeResources_,
            resourceRegistry_,
            &stagingUploadPool_,
            desc_.capabilityContract,
            bindless_.capabilities().execution == rhi::BindlessExecution::Native
                && bindless_.capabilities().executablePayload
                && bindless_.capabilities().faultReadbackContractVersion == 1u,
            // A Vulkan command encoder is an executable backend object. The
            // resource-allocation fallback must never turn it into a
            // semantic-only recorder.
            true,
            commandDesc);
    }

    ::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::SecondaryCommandEncoder>>
    executeSecondaryCommandEncoderCreation(const rhi::SecondaryCommandEncoderDesc&) override
    {
        using Output =
            ::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::SecondaryCommandEncoder>>;
        return Output::failure("RHI-VULKAN-SECONDARY-COMMAND-ENCODER-CREATION-FAILED");
    }

    ::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::RenderBundleEncoder>>
    executeRenderBundleEncoderCreation(const rhi::RenderBundleDesc&) override
    {
        using Output = ::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::RenderBundleEncoder>>;
        return Output::failure("RHI-VULKAN-RENDER-BUNDLE-ENCODER-CREATION-FAILED");
    }

    ::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::Swapchain>> executeSwapchainCreation(
        const rhi::SwapchainDesc& desc) override
    {
        return createVulkanRhiSwapchain(desc, nativeResources_, resourceRegistry_);
    }

    ::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::GpuFence>> executeFenceCreation() override
    {
        using Output = ::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::GpuFence>>;
        if (!nativeResources_.runtime())
            return Output::failure("RHI-VULKAN-FENCE-CREATION-FAILED");
        return Output::success(arp::core::makeUnique<VulkanCompletionFence>());
    }

    ::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::GpuSemaphore>>
    executeSemaphoreCreation() override
    {
        using Output = ::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::GpuSemaphore>>;
        // The public binary semaphore API has no queue-bound Vulkan lowering
        // yet.  Swapchain binary semaphores remain private to the swapchain;
        // do not expose a dummy primitive as NativeSync.
        return Output::failure("RHI-VULKAN-SEMAPHORE-CREATION-FAILED");
    }

    ::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::GpuTimelineSemaphore>>
    executeTimelineSemaphoreCreation(uint64_t initialValue = 0) override
    {
        using Output = ::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::GpuTimelineSemaphore>>;
        if (auto runtime = nativeResources_.runtime(); runtime && runtime->logicalDevice()
            && runtime->timelineSemaphoreEnabled()
            && rhi::semantics::hasExecutableNativeFeature(desc_.capabilityContract,
                rhi::semantics::NativeBackendFeature::TimelineSynchronization)) {
            core::pmr::String diagnostic;
            auto payload =
                VulkanRhiTimelineSemaphorePayload::create(runtime, initialValue, diagnostic);
            if (payload)
                return Output::success(core::makeUnique<VulkanTimelineSemaphore>(
                    std::move(payload), diagnosticLease()));
            return Output::failure(
                diagnostic.empty() ? "RHI-VULKAN-TIMELINE-CREATION-FAILED" : diagnostic.c_str());
        }
        return Output::failure("RHI-VULKAN-TIMELINE-SEMAPHORE-CREATION-FAILED");
    }

    rhi::Result<core::UniquePtr<rhi::QueryPool>> executeQueryPoolCreation(
        const rhi::QueryPoolDesc& desc) override
    {
        return createVulkanRhiQueryPool(desc_.runtime, desc);
    }

    rhi::Result<std::shared_ptr<rhi::QueryPool>> createOriginalQueryPoolCandidate(
        std::shared_ptr<const rhi::QueryPoolInputSnapshot> input,
        const rhi::OriginalQueryPoolCreationBudget& budget,
        std::shared_ptr<core::CpuMemoryQuota> quota) override
    {
        using QueryResult = rhi::Result<std::shared_ptr<rhi::QueryPool>>;
        auto result = VulkanRhiQueryPool::prepareOriginal(
            desc_.runtime, std::move(input), budget, std::move(quota));
        if (!result)
            return QueryResult::failure(result.status());
        return QueryResult::success(std::move(result).takeValue());
    }

    const char* validateOriginalQueryPoolCandidate(
        const std::shared_ptr<const rhi::QueryPool>& object) const noexcept override
    {
        if (!desc_.runtime)
            return "RHI-VULKAN-ORIGINAL-QUERY-RUNTIME";
        return VulkanRhiQueryPool::validateOriginal(
            std::dynamic_pointer_cast<const VulkanRhiQueryPool>(object), *desc_.runtime);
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

public:
    const std::shared_ptr<VulkanRhiRuntime>& commandRuntime() const noexcept
    {
        return desc_.runtime;
    }

    VulkanRhiNativeResourceStats nativeResourceStats() const
    {
        auto stats = nativeResources_.stats();
        const auto staging = stagingUploadPool_.stats();
        stats.nativeUploadStagingPoolPageCount = staging.allocatedPageCount;
        stats.nativeUploadStagingSliceCount = staging.liveSliceCount + staging.retiredSliceCount;
        stats.nativeUploadStagingLiveSliceCount = staging.liveSliceCount;
        stats.nativeUploadStagingPeakBytes = staging.peakAllocatedBytes;
        stats.nativeUploadStagingPoolBounded = staging.boundedCapacity;
        stats.nativeUploadStagingHandlesHidden = staging.nativeHandlesHiddenFromUpperLayer;
        return stats;
    }

private:
    enum class UploadStorageState { Fresh, Preparing, Ready, Commands };

    const char* beginCommandPreparation() noexcept
    {
        auto state = uploadStorageState_.load();
        if (state == UploadStorageState::Preparing)
            return "RHI-TEXTURE-UPLOAD-STORAGE-BUSY";
        if (state != UploadStorageState::Commands
            && !uploadStorageState_.compare_exchange_strong(state, UploadStorageState::Commands))
            return "RHI-TEXTURE-UPLOAD-STORAGE-BUSY";
        return nullptr;
    }

    rhi::Result<std::shared_ptr<rhi::OriginalDeviceNativeLossBinding>>
    bindOriginalDeviceNativeResultLoss(const rhi::OriginalDeviceNativeLossReceiver& receiver,
        const rhi::OriginalDeviceNativeResultLossBudget& budget,
        std::shared_ptr<core::CpuMemoryQuota> quota) override
    {
        using Output = rhi::Result<std::shared_ptr<rhi::OriginalDeviceNativeLossBinding>>;
        const char* diagnostic = nullptr;
        auto binding = VulkanOriginalDeviceNativeResultLoss::prepare(
            nativeResources_.runtime(), receiver, budget, std::move(quota), diagnostic);
        if (!binding)
            return Output::failure(
                diagnostic ? diagnostic : "RHI-ORIGINAL-DEVICE-LOSS-PAYLOAD-MISSING");
        return Output::success(std::move(binding));
    }

    const char* validateOriginalNativeLossResource(
        const rhi::GpuBuffer& buffer) const noexcept override
    {
        const auto runtime = nativeResources_.runtime();
        const auto payload = vulkanRhiNativePayload(buffer);
        return runtime && !runtime->syntheticRuntime() && payload
                && payload->backendVulkanBufferHandle()
                && payload->backendVulkanDeviceHandle() == runtime->logicalDevice()
                && core::SharedOwnerProjection::sameOwner(
                    payload, resourceRegistry_->payload(buffer.id()))
            ? nullptr
            : "RHI-VULKAN-RESULT-LOSS-RESOURCE-SOURCE";
    }

    const char* validateOriginalNativeLossPipeline(
        const rhi::ComputePipeline& pipeline) const noexcept override
    {
        const auto runtime = nativeResources_.runtime();
        const auto payload = vulkanRhiNativePayload(pipeline);
        return runtime && runtime->valid() && !runtime->syntheticRuntime()
                && !runtime->coreQueueCapabilityDiagnostic()
                && runtime->coreQueueCapabilities().compute && payload
                && payload->backendVulkanDeviceHandle() == runtime->logicalDevice()
                && payload->backendVulkanComputePipelineHandle()
                && payload->backendVulkanComputePipelineLayoutHandle()
            ? nullptr
            : "RHI-VULKAN-RESULT-LOSS-COMPUTE-PIPELINE-SOURCE";
    }

    const char* validateOriginalNativeLossPipeline(
        const rhi::RenderPipeline& pipeline) const noexcept override
    {
        // The common factory has authenticated the accepted wrapper seal;
        // registration and creation ownership are published after this check.
        const auto runtime = nativeResources_.runtime();
        const auto payload = vulkanRhiNativePayload(pipeline);
        return runtime && runtime->valid() && !runtime->syntheticRuntime()
                && !runtime->coreQueueCapabilityDiagnostic() && payload
                && payload->backendVulkanDeviceHandle() == runtime->logicalDevice()
                && payload->backendVulkanRenderPipelineHandle()
                && payload->backendVulkanRenderPipelineLayoutHandle()
            ? nullptr
            : "RHI-VULKAN-RESULT-LOSS-GRAPHICS-PIPELINE-SOURCE";
    }

    const char* validateOriginalNativeLossDescriptor(
        const rhi::DescriptorArena& arena) const noexcept override
    {
        return validateVulkanOriginalDescriptorLossSource(
            arena, nativeResources_.runtime(), resourceRegistry_);
    }

    const char* validateOriginalNativeLossDescriptor(
        const rhi::DescriptorSet& set) const noexcept override
    {
        return validateVulkanOriginalDescriptorLossSource(
            set, nativeResources_.runtime(), resourceRegistry_);
    }

    const char* validateOriginalNativeLossResource(
        const rhi::GpuSampler& sampler) const noexcept override
    {
        const auto runtime = nativeResources_.runtime();
        const auto payload = vulkanRhiNativePayload(sampler);
        return runtime && runtime->valid() && !runtime->syntheticRuntime() && payload
                && payload->backendVulkanSamplerHandle()
                && payload->backendVulkanDeviceHandle() == runtime->logicalDevice()
                && core::SharedOwnerProjection::sameOwner(
                    payload, resourceRegistry_->payload(sampler.id()))
            ? nullptr
            : "RHI-VULKAN-RESULT-LOSS-SAMPLER-SOURCE";
    }

    const char* validateOriginalNativeLossResource(
        const rhi::GpuTexture& texture) const noexcept override
    {
        const auto runtime = nativeResources_.runtime();
        const auto payload = vulkanRhiNativePayload(texture);
        return runtime && !runtime->syntheticRuntime() && payload
                && payload->backendVulkanImageHandle()
                && payload->backendVulkanDeviceHandle() == runtime->logicalDevice()
                && core::SharedOwnerProjection::sameOwner(
                    payload, resourceRegistry_->payload(texture.id()))
            ? nullptr
            : "RHI-VULKAN-RESULT-LOSS-RESOURCE-SOURCE";
    }

    const char* validateOriginalNativeLossResource(
        const rhi::GpuTextureView& view) const noexcept override
    {
        const auto runtime = nativeResources_.runtime();
        const auto payload = vulkanRhiNativePayload(view);
        const auto parent = payload ? payload->backendVulkanTextureViewParentPayload() : nullptr;
        return runtime && !runtime->syntheticRuntime() && payload && parent
                && parent->backendVulkanImageHandle()
                && payload->backendVulkanDeviceHandle() == runtime->logicalDevice()
                && parent->backendVulkanDeviceHandle() == runtime->logicalDevice()
                && core::SharedOwnerProjection::sameOwner(
                    payload, resourceRegistry_->payload(view.id()))
            ? nullptr
            : "RHI-VULKAN-RESULT-LOSS-VIEW-SOURCE";
    }

    rhi::GpuResourceId nextResourceId() { return rhi::allocateGpuResourceId(); }

    rhi::semantics::DirectObjectBudgetReservation reserveDirectPipeline(
        rhi::semantics::DirectObjectBudgetKind kind) const
    {
        auto reservation = directObjectBudget_
            ? directObjectBudget_->reserve(kind)
            : rhi::semantics::DirectObjectBudgetReservation{true, {}};
        return reservation;
    }

    VulkanRhiDeviceDesc desc_;
    std::shared_ptr<rhi::semantics::DirectObjectBudgetTracker> directObjectBudget_ =
        desc_.directObjectBudget.configured()
        ? core::makeShared<rhi::semantics::DirectObjectBudgetTracker>(desc_.directObjectBudget)
        : nullptr;
    VulkanRhiQueue queue_;
    VulkanRhiAllocator allocator_;
    VulkanRhiStagingUploadPool stagingUploadPool_;
    const std::thread::id uploadOwner_ = std::this_thread::get_id();
    std::atomic<UploadStorageState> uploadStorageState_{UploadStorageState::Fresh};
    VulkanRhiNativeResourceAllocator nativeResources_;
    VulkanRhiHeapPlacement heapPlacement_{desc_.runtime,
        allocator_,
        desc_.enableTransientAliasing&& rhi::semantics::hasExecutableNativeFeature(
            desc_.capabilityContract, rhi::semantics::NativeBackendFeature::ExplicitMemoryControl),
        desc_.memoryBudgetBytes};

    std::shared_ptr<VulkanRhiResourceRegistry> resourceRegistry_ =
        arp::core::makeShared<VulkanRhiResourceRegistry>();
    VulkanTextureReadbackExtensionImpl textureReadbackExtension_;
    VulkanBindlessCrossExtension bindless_;
    arp::core::UniquePtr<rhi::PipelineCache> pipelineCache_;
    arp::core::UniquePtr<rhi::DescriptorCache> descriptorCache_;
};

VulkanRhiDeviceReport describeVulkanRhiDevice(const VulkanRhiDeviceDesc& desc)
{
    VulkanRhiDeviceReport report;
    report.backend = rhi::Backend::Vulkan;
    report.vmaAllocatorIntegrated = desc.enableVmaAllocator;
    report.vmaHiddenFromPublicApi = true;
    report.memoryBudgetTelemetrySanitized = desc.memoryBudgetBytes > 0;
    report.boundedFrameSynchronization = !desc.allowBlockingFrameWaits;
    report.nullDelegateUsed = false;
    report.backendOwnedResourceObjects = true;
    report.backendOwnedDescriptorObjects = true;
    report.backendOwnedPipelineObjects = true;
    report.backendOwnedCommandObjects = true;
    report.backendOwnedQueueSubmit = true;
    report.backendOwnedSwapchain = true;
    report.nativeResourceAllocationAvailable = desc.runtime != nullptr && desc.runtime->valid();
    report.nativeHandleExposedToUpperLayer = desc.allowNativeHandleExposureToUpperLayers;
    report.perDrawPipelineCreationAllowed = desc.allowPerDrawPipelineCreation;
    report.perFrameShaderCompilationAllowed = desc.allowPerFrameShaderCompilation;

    if (desc.directObjectBudget.configured() && !desc.directObjectBudget.valid()) {
        report.creationStatus = rhi::Status::failure("RHI-DIRECT-OBJECT-BUDGET-INVALID");
        report.diagnostics = report.creationStatus.diagnosticId();
        return report;
    }
    if (desc.uploadStagingBudget) {
        const auto validation =
            rhi::semantics::validateUploadStagingBudget(*desc.uploadStagingBudget);
        if (!validation.success) {
            report.creationStatus = rhi::Status::failure(validation.diagnosticId);
            report.diagnostics = validation.diagnosticId;
            return report;
        }
    }

    if (desc.runtime) {
        const auto runtimeInspection = inspectVulkanRhiRuntime(*desc.runtime);
        if (!runtimeInspection.success) {
            report.creationStatus = rhi::Status::failure(!desc.runtime->valid()
                    ? desc.runtime->admissionDiagnostic()
                    : "Vulkan RHI runtime native handles must stay private");
            report.diagnostics = runtimeInspection.diagnostics;
            return report;
        }
    }
    if (!desc.enableVmaAllocator) {
        report.creationStatus = rhi::Status::failure(
            "Vulkan RHI device requires backend-owned VMA allocator integration");
        report.diagnostics = report.creationStatus.diagnosticId();
        return report;
    }
    if (desc.allowBlockingFrameWaits) {
        report.creationStatus =
            rhi::Status::failure("Vulkan RHI device must use bounded frame synchronization");
        report.diagnostics = report.creationStatus.diagnosticId();
        return report;
    }

    const auto invariants = rhi::validateSharedDeviceInvariants(rhi::Backend::Vulkan,
        "Vulkan",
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

    if (!desc.uploadStagingBudget
        && (desc.uploadStagingPageSizeBytes == 0 || desc.uploadStagingMaxPageCount == 0
            || desc.uploadStagingPageSizeBytes
                > std::numeric_limits<std::uint64_t>::max() / desc.uploadStagingMaxPageCount)) {
        report.creationStatus =
            rhi::Status::failure("Vulkan RHI device requires a bounded upload staging pool budget");
        report.diagnostics = report.creationStatus.diagnosticId();
        return report;
    }
    if (desc.requireNativeResourceAllocation && !report.nativeResourceAllocationAvailable) {
        report.creationStatus =
            rhi::Status::failure("Vulkan RHI device requires a connected RHI-owned Vulkan runtime");
        report.diagnostics = report.creationStatus.diagnosticId();
        return report;
    }

    report.success = true;
    return report;
}

rhi::Result<arp::core::UniquePtr<rhi::GpuDevice>> createVulkanRhiDevice(
    const VulkanRhiDeviceDesc& desc)
{
    using Output = rhi::Result<arp::core::UniquePtr<rhi::GpuDevice>>;
    try {
        const auto report = describeVulkanRhiDevice(desc);
        if (!report.creationStatus)
            return Output::failure(report.creationStatus);
        auto deviceDesc = desc;
        rhi::semantics::applyVulkanIndirectDrawFacts(deviceDesc.capabilityContract,
            desc.runtime ? desc.runtime->indirectDrawFacts()
                         : rhi::semantics::VulkanIndirectDrawFacts{});
        if (deviceDesc.uploadStagingBudget) {
            deviceDesc.uploadStagingPageSizeBytes = deviceDesc.uploadStagingBudget->pageSizeBytes;
            deviceDesc.uploadStagingMaxPageCount = deviceDesc.uploadStagingBudget->maxPageCount;
        }
        deviceDesc.pushConstantLoweringPlan = rhi::semantics::buildPushConstantLoweringPlan(
            rhi::Backend::Vulkan, desc.capabilityContract);
        return Output::success(arp::core::makeUnique<VulkanRhiDevice>(std::move(deviceDesc)));
    } catch (const std::bad_alloc&) {
        return Output::failure("RHI-DEVICE-CREATION-ALLOCATION");
    }
}

VulkanRhiNativeResourceStats inspectVulkanRhiNativeResourceStats(const rhi::GpuDevice& device)
{
    const auto* vulkanDevice = dynamic_cast<const VulkanRhiDevice*>(&device);
    if (!vulkanDevice) {
        return {};
    }
    return vulkanDevice->nativeResourceStats();
}

void retireCompletedVulkanRhiSubmittedCommands(const rhi::GpuDevice& device)
{
    const auto* native = dynamic_cast<const VulkanRhiDevice*>(&device);
    if (!native || !native->commandRuntime())
        throw core::DiagnosticError("RHI-VULKAN-COMPLETION-DEVICE");
    retireCompletedVulkanRhiSubmittedCommands(*native->commandRuntime());
}

void drainVulkanRhiSubmittedCommandsForShutdown(const rhi::GpuDevice& device)
{
    const auto* native = dynamic_cast<const VulkanRhiDevice*>(&device);
    if (!native || !native->commandRuntime())
        throw core::DiagnosticError("RHI-VULKAN-COMPLETION-DEVICE");
    drainVulkanRhiSubmittedCommandsForShutdown(*native->commandRuntime());
}

std::uint64_t completedVulkanRhiSubmittedFrameSerial(const rhi::GpuDevice& device)
{
    const auto* native = dynamic_cast<const VulkanRhiDevice*>(&device);
    if (!native || !native->commandRuntime())
        throw core::DiagnosticError("RHI-VULKAN-COMPLETION-DEVICE");
    return completedVulkanRhiSubmittedFrameSerial(*native->commandRuntime());
}

bool drainVulkanRhiSubmittedCommandsUntil(const rhi::GpuDevice& device,
    std::chrono::steady_clock::time_point deadline,
    core::pmr::String& diagnostics)
{
    const auto* native = dynamic_cast<const VulkanRhiDevice*>(&device);
    if (!native || !native->commandRuntime()) {
        diagnostics = "RHI-VULKAN-COMPLETION-DEVICE";
        return false;
    }
    return drainVulkanRhiSubmittedCommandsUntil(*native->commandRuntime(), deadline, diagnostics);
}

} // namespace arp::rhi_vulkan
