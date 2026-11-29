#include "core/memory/cpu_allocator.h"
#include "core/ownership/lifetime_epoch.h"
#include "core/ownership/mutation_journal.h"
#include "rhi/backends/vulkan/vulkan_backend_objects.h"
#include "rhi/backends/vulkan/vulkan_native_resources.h"
#include "rhi/backends/vulkan/vulkan_original_graphics_pipeline.h"
#include "rhi/backends/vulkan/vulkan_runtime.h"
#include "rhi/frontend/bindless/bindless_snapshot.h"
#include "rhi/frontend/command/ordinary_sampled_color.h"
#include "rhi/frontend/descriptor/descriptor_general_write_validation.h"
#include "rhi/frontend/descriptor/descriptor_resource_validation.h"
#include "rhi/frontend/descriptor/descriptor_set_validation.h"
#include "rhi/frontend/descriptor/descriptor_state_copy.h"
#include "rhi/frontend/diagnostics/telemetry_direct_objects.h"
#include "rhi/frontend/resource/completed_depth_texture_source.h"
#include "rhi/frontend/resource/resource_leases.h"
#include "rhi/frontend/transfer/original_texture_upload_device.h"
#include "rhi/semantics/bindless_original_preparation_lowering.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <memory>
#include <utility>
#include <vector>

namespace arp::rhi_vulkan {

namespace {

template <typename Fn> Fn functionFrom(PFN_vkVoidFunction value)
{
    Fn result = nullptr;
    static_assert(sizeof(result) == sizeof(value), "unexpected Vulkan function pointer size");
    std::memcpy(&result, &value, sizeof(result));
    return result;
}

VkDescriptorType descriptorTypeFor(rhi::DescriptorType type, bool dynamicOffset = false)
{
    switch (type) {
    case rhi::DescriptorType::SampledTexture:
        return VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    case rhi::DescriptorType::StorageTexture:
        return VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    case rhi::DescriptorType::Sampler:
        return VK_DESCRIPTOR_TYPE_SAMPLER;
    case rhi::DescriptorType::UniformBuffer:
        return dynamicOffset ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC
                             : VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    case rhi::DescriptorType::StorageBuffer:
    case rhi::DescriptorType::ReadOnlyStorageBuffer:
        return dynamicOffset ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC
                             : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    case rhi::DescriptorType::InputAttachment:
        return VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT;
    }
    return VK_DESCRIPTOR_TYPE_MAX_ENUM;
}

const rhi::DescriptorBindingDesc* findBinding(
    const rhi::DescriptorLayoutDesc& layout, std::uint32_t binding)
{
    for (const auto& candidate : layout.bindings) {
        if (candidate.binding == binding) {
            return &candidate;
        }
    }
    return nullptr;
}

template <typename Observation>
rhi::ValidationResult validateRegisteredDescriptorViewLive(
    const Observation& registered, rhi::DescriptorResourceKind kind, rhi::DescriptorType type)
{
    const auto& resource = registered.resource;
    if (!resource)
        return {false, "RHI-DESCRIPTOR-RESOURCE-NOT-LIVE: Vulkan resource is unknown"};
    if (type == rhi::DescriptorType::StorageBuffer && registered.bufferGpuWritesSealed)
        return {false, "RHI-BUFFER-GPU-WRITES-SEALED"};
    if (type != rhi::DescriptorType::SampledTexture && type != rhi::DescriptorType::StorageTexture
        && type != rhi::DescriptorType::InputAttachment)
        return {true, {}};
    if (kind != rhi::DescriptorResourceKind::TextureView
        || !resource->backendVulkanTextureViewDescAvailable())
        return {false, "Vulkan RHI descriptor requires a texture view payload"};
    return rhi::validateDescriptorTextureParent(registered.textureViewParentLive);
}

rhi::ValidationResult validateRegisteredDescriptorViewShape(
    const VulkanRhiResourceRegistry::ResourceObservation& registered,
    rhi::DescriptorResourceKind kind,
    rhi::DescriptorType type,
    bool dimensionConstrained,
    rhi::TextureViewDimension dimension,
    bool depthTexture)
{
    const auto live = validateRegisteredDescriptorViewLive(registered, kind, type);
    if (!live.success)
        return live;
    if (type != rhi::DescriptorType::SampledTexture && type != rhi::DescriptorType::StorageTexture
        && type != rhi::DescriptorType::InputAttachment)
        return {true, {}};
    const auto& resource = registered.resource;
    if (kind != rhi::DescriptorResourceKind::TextureView
        || !resource->backendVulkanTextureViewDescAvailable())
        return {false, "Vulkan RHI descriptor requires a texture view payload"};
    const auto* originalView = resource->backendVulkanOriginalTextureViewDesc();
    if (!originalView)
        return {false, "Vulkan RHI descriptor requires original texture view metadata"};
    const auto& view = *originalView;
    const auto usage = type == rhi::DescriptorType::StorageTexture ? rhi::TextureUsage::Storage
        : type == rhi::DescriptorType::InputAttachment ? rhi::TextureUsage::RenderAttachment
                                                       : rhi::TextureUsage::Sampled;
    if ((view.usage & usage) != usage)
        return {false, "Vulkan RHI descriptor texture usage mismatch"};
    if (dimensionConstrained && view.dimension != dimension)
        return {false, "Vulkan RHI descriptor texture view dimension mismatch"};
    if (type == rhi::DescriptorType::InputAttachment
        && rhi::isDepthTextureFormat(view.format) != depthTexture)
        return {false, "Vulkan RHI input attachment depth/color identity mismatch"};
    return rhi::validateSampledDepthView(depthTexture, view.format, view.aspect);
}

rhi::ValidationResult validateRegisteredDescriptorView(
    const std::shared_ptr<VulkanRhiResourceRegistry>& registry,
    rhi::GpuResourceId id,
    rhi::DescriptorResourceKind kind,
    rhi::DescriptorType type,
    bool dimensionConstrained,
    rhi::TextureViewDimension dimension,
    bool depthTexture)
{
    const auto registered =
        registry ? registry->observeResource(id) : VulkanRhiResourceRegistry::ResourceObservation{};
    if (registered.resource && registered.resource->backendVulkanOriginalContentExclusive())
        return {false, "RHI-TEXTURE-CONTENT-EXCLUSIVE-USE"};
    return validateRegisteredDescriptorViewShape(
        registered, kind, type, dimensionConstrained, dimension, depthTexture);
}

template <typename Observation>
const char* descriptorResourceStateDiagnostic(const Observation& current,
    rhi::DescriptorType type,
    rhi::ResourceState textureState,
    const core::MutationJournal* journal) noexcept
{
    // Samplers have no access state. Input attachments are checked by the
    // render-pass/subpass mapping, including attachment-local layout changes.
    if (type == rhi::DescriptorType::Sampler || type == rhi::DescriptorType::InputAttachment)
        return nullptr;
    if (type == rhi::DescriptorType::UniformBuffer || type == rhi::DescriptorType::StorageBuffer
        || type == rhi::DescriptorType::ReadOnlyStorageBuffer) {
        const auto* buffer = current.buffer;
        const auto expected = type == rhi::DescriptorType::StorageBuffer
            ? rhi::ResourceState::ShaderWrite
            : rhi::ResourceState::ShaderRead;
        return buffer && vulkanRhiBufferStateAvailable(*buffer, journal)
                && buffer->state() == expected
            ? nullptr
            : "RHI-VULKAN-DESCRIPTOR-BUFFER-STATE";
    }
    if (type == rhi::DescriptorType::SampledTexture
        || type == rhi::DescriptorType::StorageTexture) {
        const auto* texture = current.texture;
        const auto* view =
            current.resource ? current.resource->backendVulkanOriginalTextureViewDesc() : nullptr;
        if (!texture || !view)
            return "RHI-VULKAN-DESCRIPTOR-TEXTURE-STATE";
        const rhi::TextureSubresourceRange range{view->baseMipLevel,
            view->mipLevelCount,
            view->baseArrayLayer,
            view->arrayLayerCount,
            view->aspect};
        const auto expected = type == rhi::DescriptorType::StorageTexture
            ? rhi::ResourceState::ShaderWrite
            : textureState;
        return vulkanRhiTextureStateAvailable(*texture, range, journal)
                && texture->subresourceState(range) == expected
            ? nullptr
            : "RHI-VULKAN-DESCRIPTOR-TEXTURE-STATE";
    }
    return "RHI-VULKAN-DESCRIPTOR-RESOURCE-STATE-TYPE";
}

const char* descriptorResourceStateDiagnostic(const VulkanRhiResourceRegistry& registry,
    rhi::GpuResourceId resource,
    rhi::DescriptorType type,
    rhi::ResourceState textureState,
    const core::MutationJournal* journal) noexcept
{
    return descriptorResourceStateDiagnostic(
        registry.observeResource(resource), type, textureState, journal);
}

struct VulkanCompletedTexturePublication {
    std::shared_ptr<const rhi::OriginalCommandTextureViewSource> source;
    std::optional<rhi::GpuTexture::ContentExpectation> content;
    std::shared_ptr<const rhi::OriginalCompletedDepthTextureSource> depthContent;
    std::optional<rhi::GpuTexture::ContentRangeExpectation> cellIdentity;
    rhi::OriginalTextureCellDescriptorRequest cellRequest;
    std::uint32_t colorPublicationVersion = 1u;
    VkFormatFeatureFlags colorFormatFeatures = 0u;
};

// One physical descriptor version and everything needed to execute it. Native
// command retention owns this object independently of the public set wrapper.
class VulkanDescriptorStorage final : public VulkanRhiNativeResourcePayload {
public:
    VulkanDescriptorStorage(std::shared_ptr<VulkanRhiNativeResourcePayload> nativeSet,
        std::shared_ptr<VulkanRhiRuntime> runtime,
        std::size_t bindingCount)
        : runtime_(std::move(runtime)), nativeSet_(std::move(nativeSet)),
          resources(bindingCount, &core::defaultCpuMemoryResource()),
          imageViews(bindingCount, VK_NULL_HANDLE, &core::defaultCpuMemoryResource()),
          completedTextures(bindingCount, &core::defaultCpuMemoryResource()),
          bufferRanges(bindingCount, {UINT64_MAX, 0}, &core::defaultCpuMemoryResource())
    {}

    ~VulkanDescriptorStorage() override
    {
        // Release the pool/set before its auxiliary views, then selected
        // resources. runtime_ remains alive throughout all native destruction.
        nativeSet_.reset();
        if (!runtime_ || runtime_->syntheticRuntime())
            return;
        auto* destroyImageView =
            functionFrom<PFN_vkDestroyImageView>(runtime_->getDeviceProcAddr("vkDestroyImageView"));
        if (destroyImageView) {
            for (const auto view : imageViews)
                if (view != VK_NULL_HANDLE)
                    destroyImageView(runtime_->logicalDevice(), view, nullptr);
        }
    }

    bool hasNativeSet() const noexcept { return nativeSet_ != nullptr; }

    std::pair<std::uint64_t, std::uint64_t> backendVulkanDescriptorElementBufferRange(
        std::uint32_t index) const noexcept override
    {
        return index < bufferRanges.size() ? bufferRanges[index]
                                           : std::pair<std::uint64_t, std::uint64_t>{UINT64_MAX, 0};
    }

    std::shared_ptr<VulkanRhiNativeResourcePayload> backendVulkanDescriptorElementResource(
        std::uint32_t index) const override
    {
        return index < resources.size() ? resources[index] : nullptr;
    }

    VkImageView backendVulkanDescriptorElementImageView(std::uint32_t index) const override
    {
        if (index >= imageViews.size())
            return VK_NULL_HANDLE;
        return imageViews[index] != VK_NULL_HANDLE ? imageViews[index]
            : resources[index] ? resources[index]->backendVulkanImageViewHandle()
                               : VK_NULL_HANDLE;
    }

    std::shared_ptr<const rhi::OriginalCompletedDepthTextureSource>
    backendVulkanDescriptorElementDepthContent(std::uint32_t index) const override
    {
        return index < completedTextures.size() ? completedTextures[index].depthContent : nullptr;
    }

    VkDevice backendVulkanDeviceHandle() const override
    {
        return nativeSet_ ? nativeSet_->backendVulkanDeviceHandle() : VK_NULL_HANDLE;
    }

    VkDescriptorSet backendVulkanDescriptorSetHandle() const override
    {
        return nativeSet_ ? nativeSet_->backendVulkanDescriptorSetHandle() : VK_NULL_HANDLE;
    }

    VkDescriptorSetLayout backendVulkanDescriptorSetLayoutHandle() const override
    {
        return nativeSet_ ? nativeSet_->backendVulkanDescriptorSetLayoutHandle() : VK_NULL_HANDLE;
    }

private:
    std::shared_ptr<VulkanRhiRuntime> runtime_;
    std::shared_ptr<VulkanRhiNativeResourcePayload> nativeSet_;

public:
    core::pmr::Vector<std::shared_ptr<VulkanRhiNativeResourcePayload>> resources;
    core::pmr::Vector<VkImageView> imageViews;
    core::pmr::Vector<VulkanCompletedTexturePublication> completedTextures;
    core::pmr::Vector<std::pair<std::uint64_t, std::uint64_t>> bufferRanges;
};

class VulkanRhiDescriptorSet final : public rhi::DescriptorSet {
    struct OriginalSynchronousPublication {
        struct Binding {
            rhi::OriginalCommandDescriptorSetElement element;
            rhi::OriginalCommandDescriptorDependencies::Owner owner;
            VulkanOriginalGraphicsBindingInspection::Observation native;
            VkImageView view = VK_NULL_HANDLE;
            VkDescriptorImageInfo image{};
            rhi::OriginalOrdinarySampledColorRead::Snapshot sampledColorRead;
            std::shared_ptr<const rhi::OriginalTextureUploadPublication> sampledUpload;
        };

        explicit OriginalSynchronousPublication(std::shared_ptr<VulkanRhiRuntime> runtime)
            : runtime(std::move(runtime))
        {}

        ~OriginalSynchronousPublication()
        {
            const auto destroy = functionFrom<PFN_vkDestroyImageView>(
                runtime->getDeviceProcAddr("vkDestroyImageView"));
            for (auto& binding : bindings)
                if (binding.view)
                    destroy(runtime->logicalDevice(), binding.view, nullptr);
        }

        std::shared_ptr<VulkanRhiRuntime> runtime;
        rhi::OriginalCommandDescriptorDependencies::PipelineOwner pipeline;
        std::shared_ptr<const rhi::DescriptorArena> arena;
        std::array<std::shared_ptr<core::CpuMemoryQuota>, 3u> quotas;
        std::array<std::uint64_t, 3u> quotaLimits{};
        core::pmr::Vector<Binding> bindings{&core::defaultCpuMemoryResource()};
        core::pmr::Vector<VkWriteDescriptorSet> writes{&core::defaultCpuMemoryResource()};
        std::uint64_t revision = 0u;
        std::uint32_t set = 0u, contractVersion = 0u;
        rhi::semantics::OriginalOrdinarySampledColorContract::Intent sampledColor;
        bool committed = false;
    };

public:
    VulkanRhiDescriptorSet(rhi::DescriptorSetAllocation allocation,
        rhi::DescriptorLayoutDesc layout,
        const core::LifetimeEpoch& arenaGeneration,
        std::shared_ptr<VulkanRhiNativeResourcePayload> nativePayload,
        VulkanRhiNativeResourceAllocator nativeResources,
        std::shared_ptr<VulkanRhiResourceRegistry> resourceRegistry,
        std::shared_ptr<rhi::semantics::DirectObjectBudgetLease> generationBudget)
        : allocation_(std::move(allocation)), layout_(std::move(layout)),
          arenaGeneration_(arenaGeneration.observe()),
          nativePayload_(core::makeShared<VulkanDescriptorStorage>(
              std::move(nativePayload), nativeResources.runtime(), allocation_.descriptorCapacity)),
          nativeResources_(std::move(nativeResources)),
          resourceRegistry_(std::move(resourceRegistry)),
          written_(allocation_.descriptorCapacity, false, &core::defaultCpuMemoryResource()),
          lastWrites_(allocation_.descriptorCapacity, &core::defaultCpuMemoryResource())
    {
        nativePayload_->directObjectBudgetReleaseToken = std::move(generationBudget);
    }

    const rhi::DescriptorSetAllocation& allocation() const override { return allocation_; }

    const rhi::DescriptorLayoutDesc& layout() const override { return layout_; }

    bool hasOriginalGeneralContent() const noexcept override
    {
        return originalSynchronous_ && originalSynchronous_->committed;
    }

    std::uint32_t originalGeneralContentContractVersion() const noexcept override
    {
        return hasOriginalGeneralContent() ? originalSynchronous_->contractVersion : 0u;
    }

    std::uint32_t originalSampledColorContractVersion() const noexcept override
    {
        return hasOriginalGeneralContent() ? originalSynchronous_->sampledColor.contractVersion
                                           : 0u;
    }

    const char* originalScopedContentDiagnostic() const noexcept override
    {
        if (!originalSynchronous_)
            return nullptr;
        if (!originalSynchronous_->committed)
            return "RHI-SYNCHRONOUS-GRAPHICS-WRITE-UNCOMMITTED";
        return originalSynchronousDiagnostic();
    }

    const char* beginOriginalGeneralWriteImpl(const rhi::GpuDevice& device,
        const std::shared_ptr<const rhi::DescriptorArena>& arena,
        const std::shared_ptr<rhi::RenderPipeline>& pipeline,
        const std::shared_ptr<const rhi::OriginalCommandResourceSources>& sources,
        std::uint32_t set,
        const rhi::OriginalCommandDescriptorSetElement* elements,
        std::size_t count,
        const rhi::OriginalGeneralDescriptorWriteRequest& request,
        const std::array<std::shared_ptr<core::CpuMemoryQuota>, 3u>& quotas) override
    {
        return beginSynchronousWrite(
            device, arena, pipeline, sources, set, elements, count, request, quotas);
    }

    const char* beginOriginalGeneralWriteImpl(const rhi::GpuDevice& device,
        const std::shared_ptr<const rhi::DescriptorArena>& arena,
        const std::shared_ptr<rhi::ComputePipeline>& pipeline,
        const std::shared_ptr<const rhi::OriginalCommandResourceSources>& sources,
        std::uint32_t set,
        const rhi::OriginalCommandDescriptorSetElement* elements,
        std::size_t count,
        const rhi::OriginalGeneralDescriptorWriteRequest& request,
        const std::array<std::shared_ptr<core::CpuMemoryQuota>, 3u>& quotas) override
    {
        return beginSynchronousWrite(
            device, arena, pipeline, sources, set, elements, count, request, quotas);
    }

    template <class PipelineObject>
    const char* beginSynchronousWrite(const rhi::GpuDevice& device,
        const std::shared_ptr<const rhi::DescriptorArena>& arena,
        const std::shared_ptr<PipelineObject>& pipeline,
        const std::shared_ptr<const rhi::OriginalCommandResourceSources>& sources,
        std::uint32_t set,
        const rhi::OriginalCommandDescriptorSetElement* elements,
        std::size_t count,
        const rhi::OriginalGeneralDescriptorWriteRequest& request,
        const std::array<std::shared_ptr<core::CpuMemoryQuota>, 3u>& quotas)
    {
        using Dependencies = rhi::OriginalCommandDescriptorDependencies;
        static constexpr bool compute = std::is_same_v<PipelineObject, rhi::ComputePipeline>;
        using Pipeline = std::conditional_t<compute,
            rhi::OriginalCommandComputePipelineSource,
            rhi::OriginalCommandGraphicsPipelineSource>;
        if (const auto* id = rhi::OriginalGeneralDescriptorWriteContract::validate(request))
            return id;
        if (!request.sampledColor.empty()) {
            const auto decision = rhi::semantics::OriginalOrdinarySampledColorContract::lowering(
                device.backend(), request.sampledColor);
            if (!decision.nativeAvailable)
                return decision.diagnostic;
        }
        if (request.contractVersion != (compute ? 4u : 3u) || !pipeline || originalSynchronous_
            || !count || count != layout_.bindings.size() || count > request.maxBindings
            || !elements || !arena || nativePayload_.use_count() != 1u
            || std::any_of(written_.begin(), written_.end(), [](bool value) {
                   return value;
               }))
            return "RHI-SYNCHRONOUS-GRAPHICS-WRITE-FRESH-COMPLETE-GROUP";
        if (const auto* id =
                rhi::OriginalCommandResourceSources::validateRegisteredLifetime(sources, device))
            return id;
        if (const auto* id = device.validateOriginalResourceRegistration(*pipeline))
            return id;
        for (std::size_t i = 0u; i < quotas.size(); ++i) {
            if (!quotas[i] || quotas[i]->limitBytes() != request.maxCpuBytes[i])
                return "RHI-SYNCHRONOUS-GRAPHICS-WRITE-QUOTA";
            if (core::SharedOwnerProjection::overlapsOwner(
                    quotas[i], sources->originalMetadataQuota()))
                return "RHI-SYNCHRONOUS-GRAPHICS-WRITE-QUOTA-DOMAIN";
            if (const auto* id = pipeline->independentAcceptedCpuQuotaDiagnostic(quotas[i]))
                return id;
            if (const auto* id =
                    originalResourceRegistration().independentCpuQuotaDiagnostic(quotas[i]))
                return id;
            if (const auto* id =
                    arena->originalResourceRegistration().independentCpuQuotaDiagnostic(quotas[i]))
                return id;
            for (std::size_t j = 0u; j < i; ++j)
                if (core::SharedOwnerProjection::overlapsOwner(quotas[i], quotas[j]))
                    return "RHI-SYNCHRONOUS-GRAPHICS-WRITE-QUOTA-DOMAIN";
        }
        std::size_t pipelineIndex = SIZE_MAX;
        for (std::size_t i = 0u; i < sources->sources().size(); ++i)
            if (const auto* source =
                    std::get_if<std::shared_ptr<const Pipeline>>(&sources->sources()[i]);
                source && *source
                && core::SharedOwnerProjection::sameOwner((*source)->originalPipeline(), pipeline))
                pipelineIndex = i;
        if (pipelineIndex == SIZE_MAX)
            return "RHI-SYNCHRONOUS-GRAPHICS-WRITE-PIPELINE-SOURCE";
        const auto runtime = nativeResources_.runtime();
        if (!contextMatches(runtime, resourceRegistry_))
            return "RHI-SYNCHRONOUS-GRAPHICS-WRITE-NATIVE-SET";
        for (const auto* name :
            {"vkUpdateDescriptorSets", "vkCreateImageView", "vkDestroyImageView"})
            if (!runtime->getDeviceProcAddr(name))
                return "RHI-SYNCHRONOUS-GRAPHICS-WRITE-ENTRYPOINT";
        if (!request.sampledColor.empty() && request.sampledUploads.size() != count)
            return "RHI-ORDINARY-SAMPLED-COLOR-UPLOAD-COVERAGE";
        auto retainedOwners = rhi::OriginalGeneralDescriptorWriteContract::ownerSlots(
            request.maxBindings, request.contractVersion);
        // Admit the complete group before allocating or creating the first view.
        for (std::size_t i = 0u; i < count; ++i) {
            const auto* binding = findBinding(layout_, elements[i].write.binding);
            const auto* slot =
                rhi::findDescriptorSetSlot(pipeline->originalLayoutOwner()->desc(), set);
            const auto* expected = slot
                ? rhi::findDescriptorSetLayout(
                      pipeline->originalLayoutOwner()->desc(), slot->layoutName)
                : nullptr;
            const auto* pipelineBinding = expected
                ? rhi::findDescriptorSetBinding(*expected, elements[i].write.binding)
                : nullptr;
            if (!binding || !pipelineBinding
                || !rhi::descriptorLayoutDefinitionMatches(layout_, *expected))
                return "RHI-SYNCHRONOUS-GRAPHICS-WRITE-LAYOUT";
            for (std::size_t j = 0u; j < i; ++j)
                if (elements[j].write.binding == elements[i].write.binding)
                    return "RHI-SYNCHRONOUS-GRAPHICS-WRITE-DUPLICATE";
            VulkanOriginalGraphicsBindingInspection::Observation observed;
            if (const auto* id = VulkanOriginalGraphicsBindingInspection::inspect(
                    {compute ? 2u : 1u, true, request.sampledColor},
                    device,
                    sources,
                    pipelineIndex,
                    set,
                    elements[i],
                    observed))
                return id;
            if (!request.sampledColor.empty()) {
                const auto owner = Dependencies::capture(*sources, elements[i].sourceIndex);
                if (!owner)
                    return "RHI-SYNCHRONOUS-GRAPHICS-WRITE-RESOURCE-SOURCE";
                if (const auto* view =
                        std::get_if<std::shared_ptr<const rhi::OriginalCommandTextureViewSource>>(
                            &*owner)) {
                    const auto& upload = request.sampledUploads[i];
                    if (const auto* id =
                            rhi::OriginalTextureUploadPublication::validateOriginal(upload))
                        return id;
                    if (const auto* id = upload->validateView(*view))
                        return id;
                    if (const auto* id = upload->validateReadVisibility(elements[i].stages))
                        return id;
                    const auto owners = rhi::OriginalTextureUploadPublication::requiredOwners(
                        *upload->originalProgram(), 1u);
                    if (owners > request.maxRetainedOwnerSlots - retainedOwners)
                        return "RHI-ORDINARY-SAMPLED-COLOR-UPLOAD-OWNER-CAPACITY";
                    retainedOwners += owners;
                    rhi::OriginalOrdinarySampledColorRead::Snapshot completed;
                    if (const auto* id =
                            rhi::OriginalOrdinarySampledColorRead::capture(**view, completed))
                        return id;
                } else if (request.sampledUploads[i])
                    return "RHI-ORDINARY-SAMPLED-COLOR-UPLOAD-NON-TEXTURE";
            }
        }
        try {
            core::CpuMemoryQuotaScope ownerScope(quotas[0]);
            auto candidate = core::makeShared<OriginalSynchronousPublication>(runtime);
            candidate->pipeline =
                std::get<std::shared_ptr<const Pipeline>>(sources->sources()[pipelineIndex]);
            candidate->arena = arena;
            candidate->quotas = quotas;
            candidate->quotaLimits = request.maxCpuBytes;
            candidate->revision = contentRevision();
            candidate->set = set;
            candidate->contractVersion = request.contractVersion;
            candidate->sampledColor = request.sampledColor;
            {
                core::CpuMemoryQuotaScope bindingScope(quotas[1]);
                candidate->bindings.reserve(count);
            }
            {
                core::CpuMemoryQuotaScope writeScope(quotas[2]);
                candidate->writes.resize(count);
            }
            std::uint64_t retainedBytes = 0u;
            for (std::size_t i = 0u; i < count; ++i) {
                auto owner = Dependencies::capture(*sources, elements[i].sourceIndex);
                if (!owner)
                    return "RHI-SYNCHRONOUS-GRAPHICS-WRITE-RESOURCE-SOURCE";
                candidate->bindings.push_back({elements[i], *owner});
                auto& binding = candidate->bindings.back();
                if (const auto* id = VulkanOriginalGraphicsBindingInspection::inspect(
                        {compute ? 2u : 1u, true, request.sampledColor},
                        device,
                        sources,
                        pipelineIndex,
                        set,
                        elements[i],
                        binding.native))
                    return id;
                if (!request.sampledColor.empty()) {
                    binding.sampledUpload = request.sampledUploads[i];
                    if (const auto* view = std::get_if<
                            std::shared_ptr<const rhi::OriginalCommandTextureViewSource>>(
                            &binding.owner))
                        if (const auto* id = rhi::OriginalOrdinarySampledColorRead::capture(
                                **view, binding.sampledColorRead))
                            return id;
                }
                const auto bytes = std::visit(
                    [](const auto& source) -> std::uint64_t {
                        using T = std::remove_const_t<
                            typename std::decay_t<decltype(source)>::element_type>;
                        if constexpr (std::is_same_v<T, rhi::OriginalCommandBufferLease>)
                            return source->originalObject()->allocation().estimatedSizeBytes;
                        else if constexpr (std::is_same_v<T, rhi::OriginalCommandTextureViewSource>)
                            return source->originalParentLease()
                                ->originalObject()
                                ->allocation()
                                .estimatedSizeBytes;
                        else
                            return 0u;
                    },
                    binding.owner);
                // Conservative sum counts repeated resources too. Vulkan values
                // originate in allocationFrom(VulkanRhiAllocation), not texel sizes.
                if (!bytes
                    && elements[i].write.resourceKind != rhi::DescriptorResourceKind::Sampler)
                    return "RHI-SYNCHRONOUS-GRAPHICS-WRITE-ALLOCATION-PROVENANCE";
                if (bytes > request.maxRetainedAllocationBytes - retainedBytes)
                    return "RHI-SYNCHRONOUS-GRAPHICS-WRITE-ALLOCATION-BUDGET";
                retainedBytes += bytes;
                if (binding.native.type == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE) {
                    const auto result = nativeResources_.createOriginalDescriptorImageView(
                        binding.native.imageView, binding.view);
                    if (result != VK_SUCCESS || !binding.view)
                        return "RHI-SYNCHRONOUS-GRAPHICS-WRITE-VIEW-CREATION";
                }
                binding.image = {binding.native.sampler, binding.view, binding.native.imageLayout};
                auto& write = candidate->writes[i];
                write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
                write.dstSet = nativePayload_->backendVulkanDescriptorSetHandle();
                write.dstBinding = elements[i].write.binding;
                write.descriptorCount = 1u;
                write.descriptorType = binding.native.type;
                if (elements[i].write.resourceKind == rhi::DescriptorResourceKind::Buffer)
                    write.pBufferInfo = &binding.native.buffer;
                else
                    write.pImageInfo = &binding.image;
            }
            originalSynchronous_ = std::move(candidate);
            return nullptr;
        } catch (const std::bad_alloc&) {
            return "RHI-SYNCHRONOUS-GRAPHICS-WRITE-CPU-BUDGET";
        }
    }

    const char* finishOriginalGeneralWriteImpl() noexcept override
    {
        if (!originalSynchronous_ || originalSynchronous_->committed)
            return "RHI-SYNCHRONOUS-GRAPHICS-WRITE-NO-CANDIDATE";
        if (const auto* id = originalSynchronousDiagnostic())
            return id;
        if (nativePayload_.use_count() != 1u)
            return "RHI-DESCRIPTOR-RECORDED-STORAGE-IN-USE";
        const auto update = functionFrom<PFN_vkUpdateDescriptorSets>(
            originalSynchronous_->runtime->getDeviceProcAddr("vkUpdateDescriptorSets"));
        if (!update)
            return "RHI-SYNCHRONOUS-GRAPHICS-WRITE-ENTRYPOINT";
        update(originalSynchronous_->runtime->logicalDevice(),
            static_cast<std::uint32_t>(originalSynchronous_->writes.size()),
            originalSynchronous_->writes.data(),
            0u,
            nullptr);
        for (auto& binding : originalSynchronous_->bindings) {
            const auto index =
                rhi::descriptorElementIndex(layout_, binding.element.write.binding, 0u);
            nativePayload_->imageViews[index] = std::exchange(binding.view, VK_NULL_HANDLE);
            nativePayload_->resources[index] =
                resourceRegistry_->payload(binding.element.write.resource);
            nativePayload_->bufferRanges[index] = {
                binding.native.buffer.offset, binding.native.buffer.range};
            lastWrites_[index] = binding.element.write;
            if (!written_[index])
                ++writtenCount_;
            written_[index] = true;
        }
        originalSynchronous_->committed = true;
        return nullptr;
    }

    const char* cancelOriginalGeneralWriteImpl() noexcept override
    {
        if (!originalSynchronous_ || originalSynchronous_->committed)
            return "RHI-SYNCHRONOUS-GRAPHICS-WRITE-NO-CANDIDATE";
        originalSynchronous_.reset();
        return nullptr;
    }

    const char* diagnoseOriginalGeneralSourceImpl(
        const std::shared_ptr<const rhi::RenderPipeline>& pipeline,
        const std::shared_ptr<const rhi::OriginalCommandResourceSources>& sources,
        std::uint32_t set,
        const rhi::OriginalCommandDescriptorSetFrozenElement* elements,
        std::size_t count,
        const std::shared_ptr<core::CpuMemoryQuota>& quota) const noexcept override
    {
        return diagnoseSynchronousSource(pipeline, sources, set, elements, count, quota);
    }

    const char* diagnoseOriginalGeneralSourceImpl(
        const std::shared_ptr<const rhi::ComputePipeline>& pipeline,
        const std::shared_ptr<const rhi::OriginalCommandResourceSources>& sources,
        std::uint32_t set,
        const rhi::OriginalCommandDescriptorSetFrozenElement* elements,
        std::size_t count,
        const std::shared_ptr<core::CpuMemoryQuota>& quota) const noexcept override
    {
        return diagnoseSynchronousSource(pipeline, sources, set, elements, count, quota);
    }

    template <class PipelineObject>
    const char* diagnoseSynchronousSource(const std::shared_ptr<const PipelineObject>& pipeline,
        const std::shared_ptr<const rhi::OriginalCommandResourceSources>& sources,
        std::uint32_t set,
        const rhi::OriginalCommandDescriptorSetFrozenElement* elements,
        std::size_t count,
        const std::shared_ptr<core::CpuMemoryQuota>& quota) const noexcept
    {
        if (!hasOriginalGeneralContent())
            return "RHI-SYNCHRONOUS-GRAPHICS-WRITE-UNCOMMITTED";
        if (const auto* id = originalSynchronousDiagnostic())
            return id;
        const auto& publication = *originalSynchronous_;
        const bool matchesPipeline = std::visit(
            [&](const auto& source) {
                using T = std::decay_t<decltype(source)>;
                if constexpr (std::is_same_v<T, std::monostate>)
                    return false;
                else
                    return source
                        && core::SharedOwnerProjection::sameOwner(
                            pipeline, source->originalPipeline());
            },
            publication.pipeline);
        if (!matchesPipeline || set != publication.set || !elements
            || count != publication.bindings.size())
            return "RHI-SYNCHRONOUS-GRAPHICS-SOURCE-PIPELINE-GROUP";
        if (const auto* id =
                rhi::OriginalCommandDescriptorDependencies::validateInventoryOwner(sources, quota))
            return id;
        for (const auto& owner : publication.quotas)
            if (core::SharedOwnerProjection::overlapsOwner(owner, quota))
                return "RHI-SYNCHRONOUS-GRAPHICS-SOURCE-QUOTA";
        for (std::size_t i = 0u; i < count; ++i) {
            const auto& original = publication.bindings[i];
            const auto& frozen = elements[i];
            const auto& e = frozen.declaration;
            const auto& p = original.element;
            if (!frozen.observation.matchesObject(*this)
                || !rhi::descriptorBindingWriteMatches(e.write, p.write)
                || e.sourceIndex != p.sourceIndex
                || e.registrationGeneration != p.registrationGeneration
                || e.bufferAccessOffset != p.bufferAccessOffset
                || e.bufferAccessBytes != p.bufferAccessBytes || e.stages != p.stages
                || e.access != p.access || e.dynamicOffset != p.dynamicOffset
                || !rhi::OriginalCommandDescriptorDependencies::matches(
                    *sources, e.sourceIndex, original.owner))
                return "RHI-SYNCHRONOUS-GRAPHICS-SOURCE-BINDING";
        }
        return nullptr;
    }

    std::shared_ptr<const rhi::OriginalCompletedDepthTextureSource>
    originalCompletedDepthPublication(
        std::uint32_t binding, std::uint32_t element) const noexcept override
    {
        const auto index = rhi::descriptorElementIndex(layout_, binding, element);
        return isCurrentAllocation() && nativePayload_->hasNativeSet()
            ? nativePayload_->backendVulkanDescriptorElementDepthContent(index)
            : nullptr;
    }

    std::shared_ptr<VulkanRhiNativeResourcePayload> nativePayload() const
    {
        if (originalSynchronous_)
            return {};
        // Cell descriptors have no native command consumer yet. Existing
        // completed-image/ordinary exporters cannot acquire that authority.
        for (const auto& publication : nativePayload_->completedTextures)
            if (publication.cellIdentity)
                return nullptr;
        return isCurrentAllocation() && nativePayload_->hasNativeSet() ? nativePayload_ : nullptr;
    }

    std::shared_ptr<VulkanRhiNativeResourcePayload> originalGraphicsPayload() const
    {
        return hasOriginalGeneralContent() && !originalSynchronousDiagnostic() ? nativePayload_
                                                                               : nullptr;
    }

    std::shared_ptr<VulkanRhiNativeResourcePayload> imageCellPayload(
        const rhi::BindlessLoweringPlan& plan) const
    {
        if (!rhi::semantics::OriginalBindlessPreparationLowering::hasImageCellBindingPlan(plan)
            || !isCurrentAllocation() || !nativePayload_->hasNativeSet())
            return {};
        bool storage = false;
        const bool produced =
            rhi::semantics::OriginalBindlessPreparationLowering::hasProducedImageReadPlan(plan);
        for (const auto& binding : layout_.bindings)
            for (std::uint32_t i = 0u; i < binding.arrayCount; ++i) {
                if (binding.stages != rhi::ShaderStage::Compute
                    || !validateBindingElement(binding.binding, i).success)
                    return {};
                const auto index = rhi::descriptorElementIndex(layout_, binding.binding, i);
                if (binding.type == rhi::DescriptorType::SampledTexture
                    || binding.type == rhi::DescriptorType::StorageTexture) {
                    const auto& proof = nativePayload_->completedTextures[index];
                    if (rhi::semantics::OriginalBindlessPreparationLowering::imageProofDiagnostic(
                            plan, binding, bool(proof.depthContent), bool(proof.cellIdentity)))
                        return {};
                    if (produced
                        && !rhi::OriginalTextureCellDescriptorContract::isProducedImageRead(
                            proof.cellRequest.contractVersion))
                        return {};
                    storage =
                        storage || produced || binding.type == rhi::DescriptorType::StorageTexture;
                }
            }
        return storage ? nativePayload_ : nullptr;
    }

    bool contextMatches(const std::shared_ptr<VulkanRhiRuntime>& runtime,
        const std::shared_ptr<VulkanRhiResourceRegistry>& registry) const noexcept
    {
        return runtime && runtime->valid() && !runtime->syntheticRuntime()
            && core::SharedOwnerProjection::sameOwner(runtime, nativeResources_.runtime())
            && core::SharedOwnerProjection::sameOwner(registry, resourceRegistry_)
            && isCurrentAllocation()
            && nativePayload_->backendVulkanDeviceHandle() == runtime->logicalDevice()
            && nativePayload_->backendVulkanDescriptorSetHandle()
            && nativePayload_->backendVulkanDescriptorSetLayoutHandle();
    }

    const char* validateOriginalLossSource(const std::shared_ptr<VulkanRhiRuntime>& runtime,
        const std::shared_ptr<VulkanRhiResourceRegistry>& registry) const noexcept
    {
        return contextMatches(runtime, registry) ? nullptr
                                                 : "RHI-VULKAN-DESCRIPTOR-LOSS-SET-SOURCE";
    }

    rhi::ValidationResult writeImpl(const rhi::DescriptorBindingWrite& write) override
    {
        if (originalSynchronous_)
            return {false, "RHI-SYNCHRONOUS-GRAPHICS-WRITE-IMMUTABLE"};
        const auto originalIndex =
            rhi::descriptorElementIndex(layout_, write.binding, write.arrayElement);
        if (originalIndex < nativePayload_->completedTextures.size()
            && nativePayload_->completedTextures[originalIndex].cellIdentity)
            return {false, "RHI-TEXTURE-CELL-DESCRIPTOR-ORIGINAL-PUBLICATION-REQUIRED"};
        if (!isCurrentAllocation()) {
            return {false,
                "RHI-DESCRIPTOR-ALLOCATION-STALE: Vulkan RHI descriptor set allocation is stale"};
        }
        const auto* binding = findBinding(layout_, write.binding);
        if (!binding) {
            return {false, "Vulkan RHI descriptor binding does not exist"};
        }
        if (binding->type != write.type) {
            return {false, "Vulkan RHI descriptor binding type mismatch"};
        }
        if (!write.resource.isValid()) {
            return {false, "Vulkan RHI descriptor write requires a resource id"};
        }
        if (write.physicalLowering.enabled) {
            return {false,
                "Vulkan RHI descriptor write cannot consume a degraded input-attachment lowering"};
        }
        const auto index = rhi::descriptorElementIndex(layout_, write.binding, write.arrayElement);
        if (index == UINT32_MAX || index >= written_.size())
            return {false,
                "RHI-DESCRIPTOR-ELEMENT-RANGE: Vulkan descriptor array element is outside layout"};
        const auto viewValidation = validateTextureViewContract(*binding, write);
        if (!viewValidation.success) {
            return viewValidation;
        }
        // The resource and selected element were revalidated above. Identical
        // array writes also preserve the recorded physical descriptor version.
        if (written_[index] && sameWrite(lastWrites_[index], write)) {
            return {true, ""};
        }
        // VkDescriptorSet updates can invalidate recorded buffers or race GPU
        // use. There is no implicit copy-on-write lowering here: preserve the
        // old physical version until all recording/retention owners release it.
        if (nativePayload_.use_count() != 1u) {
            return {false,
                "RHI-DESCRIPTOR-RECORDED-STORAGE-IN-USE: Vulkan set rewrite requires retirement"};
        }
        return publishValidatedWrite(write, index, {});
    }

    rhi::ValidationResult writeOriginalBufferRangeImpl(const rhi::DescriptorBindingWrite& write,
        const std::shared_ptr<const rhi::OriginalCommandBufferLease>& source) override
    {
        const auto runtime = nativeResources_.runtime();
        const auto original = vulkanRhiNativePayload(*source->originalObject());
        const auto registered =
            resourceRegistry_ ? resourceRegistry_->payload(write.resource) : nullptr;
        if (!runtime || !runtime->valid() || runtime->syntheticRuntime() || !original
            || !core::SharedOwnerProjection::sameOwner(original, registered)
            || original->backendVulkanDeviceHandle() != runtime->logicalDevice()
            || !original->backendVulkanBufferHandle())
            return {false, "RHI-BUFFER-RANGE-DESCRIPTOR-NATIVE-IDENTITY"};
        const auto& limits = runtime->descriptorIndexing().limits;
        const bool uniform = write.type == rhi::DescriptorType::UniformBuffer;
        const auto alignment = uniform ? limits.minUniformBufferOffsetAlignment
                                       : limits.minStorageBufferOffsetAlignment;
        const auto maximum = uniform ? limits.maxUniformBufferRange : limits.maxStorageBufferRange;
        if (!alignment || !maximum || write.bufferBindingRange.offsetBytes % alignment
            || write.bufferBindingRange.sizeBytes > maximum)
            return {false, "RHI-BUFFER-RANGE-DESCRIPTOR-NATIVE-LIMITS"};
        return writeImpl(write);
    }

    rhi::ValidationResult writeOriginalTextureCellImpl(const rhi::DescriptorBindingWrite& write,
        const std::shared_ptr<const rhi::OriginalCommandTextureViewSource>& source,
        const rhi::GpuTexture::ContentRangeExpectation& identity,
        const rhi::OriginalTextureCellDescriptorRequest& request) override
    {
        const auto* binding = findBinding(layout_, write.binding);
        const auto index = rhi::descriptorElementIndex(layout_, write.binding, write.arrayElement);
        if (!binding || index == UINT32_MAX || index >= written_.size())
            return {false, "RHI-TEXTURE-CELL-DESCRIPTOR-ELEMENT"};
        const VulkanCompletedTexturePublication publication{source, {}, {}, identity, request};
        const auto validation = validateCompletedTexture(*binding, write, publication);
        if (!validation.success)
            return validation;
        const auto& prior = nativePayload_->completedTextures[index];
        if (prior.source
            && (!prior.cellIdentity
                || !core::SharedOwnerProjection::sameOwner(prior.source, source)))
            return {false, "RHI-TEXTURE-CELL-DESCRIPTOR-SOURCE-REPLACEMENT"};
        if (nativePayload_.use_count() != 1u)
            return {false, "RHI-DESCRIPTOR-RECORDED-STORAGE-IN-USE"};
        return publishValidatedWrite(write, index, publication);
    }

    rhi::ValidationResult writeOriginalCompletedTextureImpl(
        const rhi::DescriptorBindingWrite& write,
        const std::shared_ptr<const rhi::OriginalCompletedDepthTextureSource>& source) override
    {
        const auto* binding = findBinding(layout_, write.binding);
        const auto index = rhi::descriptorElementIndex(layout_, write.binding, write.arrayElement);
        if (!binding || binding->type != rhi::DescriptorType::SampledTexture || index == UINT32_MAX
            || index >= written_.size() || !source)
            return {false, "RHI-COMPLETED-TEXTURE-DESCRIPTOR-ELEMENT"};
        const VulkanCompletedTexturePublication publication{
            source->originalViewSource(), {}, source};
        if (nativePayload_->completedTextures[index].cellIdentity)
            return {false, "RHI-TEXTURE-CELL-DESCRIPTOR-ORIGINAL-PUBLICATION-REQUIRED"};
        const auto validation = validateCompletedTexture(*binding, write, publication);
        if (!validation.success)
            return validation;
        if (written_[index] && sameWrite(lastWrites_[index], write)) {
            const auto& prior = nativePayload_->completedTextures[index];
            if (!core::SharedOwnerProjection::sameOwner(prior.source, publication.source))
                return {false, "RHI-COMPLETED-TEXTURE-DESCRIPTOR-SOURCE-REPLACEMENT"};
            if (core::SharedOwnerProjection::sameOwner(prior.depthContent, source))
                return {true, {}};
        }
        if (nativePayload_.use_count() != 1u)
            return {false,
                "RHI-DESCRIPTOR-RECORDED-STORAGE-IN-USE: Vulkan set rewrite requires retirement"};
        return publishValidatedWrite(write, index, publication);
    }

    rhi::ValidationResult writeOriginalCompletedTextureImpl(
        const rhi::DescriptorBindingWrite& write,
        const std::shared_ptr<const rhi::OriginalCommandTextureViewSource>& source,
        const rhi::GpuTexture::ContentExpectation& content) override
    {
        return writeOriginalCompletedTextureImpl(write,
            source,
            content,
            {1u, true, 1u, 1u, rhi::OriginalCommandTextureViewSource::completeRetainedOwnerCount});
    }

    rhi::ValidationResult writeOriginalCompletedTextureImpl(
        const rhi::DescriptorBindingWrite& write,
        const std::shared_ptr<const rhi::OriginalCommandTextureViewSource>& source,
        const rhi::GpuTexture::ContentExpectation& content,
        const rhi::OriginalCompletedTextureDescriptorRequest& request) override
    {
        const auto* binding = findBinding(layout_, write.binding);
        const auto index = rhi::descriptorElementIndex(layout_, write.binding, write.arrayElement);
        if (!binding || binding->type != rhi::DescriptorType::SampledTexture || index == UINT32_MAX
            || index >= written_.size())
            return {false, "RHI-COMPLETED-TEXTURE-DESCRIPTOR-ELEMENT"};
        VulkanCompletedTexturePublication publication{source, content};
        publication.colorPublicationVersion = request.contractVersion;
        if (request.contractVersion == 5u) {
            const auto runtime = nativeResources_.runtime();
            if (!runtime || !runtime->valid() || runtime->syntheticRuntime())
                return {false, "RHI-VULKAN-COMPLETED-HDR-NATIVE-RUNTIME"};
            const auto format = source->originalObject()->desc().format;
            if (format != rhi::TextureFormat::Rgba8Unorm
                && format != rhi::TextureFormat::Rgba16Float)
                return {false, "RHI-VULKAN-COMPLETED-HDR-FORMAT"};
            const auto vkGetPhysicalDeviceFormatProperties =
                reinterpret_cast<PFN_vkGetPhysicalDeviceFormatProperties>(
                    runtime->getInstanceProcAddr("vkGetPhysicalDeviceFormatProperties"));
            if (!vkGetPhysicalDeviceFormatProperties)
                return {false, "RHI-VULKAN-FORMAT-QUERY-ENTRYPOINT-MISSING"};
            VkFormatProperties properties{};
            vkGetPhysicalDeviceFormatProperties(runtime->physicalDevice(),
                format == rhi::TextureFormat::Rgba16Float ? VK_FORMAT_R16G16B16A16_SFLOAT
                                                          : VK_FORMAT_R8G8B8A8_UNORM,
                &properties);
            publication.colorFormatFeatures = properties.optimalTilingFeatures;
        }

        if (nativePayload_->completedTextures[index].cellIdentity)
            return {false, "RHI-TEXTURE-CELL-DESCRIPTOR-ORIGINAL-PUBLICATION-REQUIRED"};
        const auto validation = validateCompletedTexture(*binding, write, publication);
        if (!validation.success)
            return validation;
        if (written_[index] && sameWrite(lastWrites_[index], write)) {
            const auto& prior = nativePayload_->completedTextures[index];
            if (!core::SharedOwnerProjection::sameOwner(prior.source, source)
                || prior.colorPublicationVersion != publication.colorPublicationVersion)
                return {false, "RHI-COMPLETED-TEXTURE-DESCRIPTOR-SOURCE-REPLACEMENT"};
            return {true, {}};
        }
        if (nativePayload_.use_count() != 1u)
            return {false,
                "RHI-DESCRIPTOR-RECORDED-STORAGE-IN-USE: Vulkan set rewrite requires retirement"};
        return publishValidatedWrite(write, index, publication);
    }

    bool isCurrentAllocation() const override
    {
        return allocation_.success && arenaGeneration_.isCurrent();
    }

    bool hasWrittenBinding(std::uint32_t binding) const override
    {
        if (!isCurrentAllocation())
            return false;
        const auto* bindingDesc = findBinding(layout_, binding);
        if (!bindingDesc) {
            return false;
        }
        const auto offset = rhi::descriptorElementIndex(layout_, binding, 0u);
        for (std::uint32_t element = 0u; element < bindingDesc->arrayCount; ++element)
            if (written_[offset + element])
                return true;
        return false;
    }

    bool hasWrittenBindingElement(std::uint32_t binding, std::uint32_t element) const override
    {
        if (!isCurrentAllocation())
            return false;
        const auto index = rhi::descriptorElementIndex(layout_, binding, element);
        return index != UINT32_MAX && index < written_.size() && written_[index];
    }

    rhi::ValidationResult validateBinding(std::uint32_t binding) const override
    {
        if (!isCurrentAllocation()) {
            return {false,
                "RHI-DESCRIPTOR-ALLOCATION-STALE: Vulkan RHI descriptor set allocation is stale"};
        }
        const auto* desc = findBinding(layout_, binding);
        if (!desc) {
            return {false, "Vulkan RHI descriptor binding is not written"};
        }
        const auto offset = rhi::descriptorElementIndex(layout_, binding, 0u);
        bool written = false;
        for (std::uint32_t element = 0u; element < desc->arrayCount; ++element) {
            if (!written_[offset + element])
                continue;
            written = true;
            const auto validation = originalSynchronous_
                ? validateBindingElement(binding, element)
                : validateCurrentBindingElement(binding, element);
            if (!validation.success)
                return validation;
        }
        return written
            ? rhi::ValidationResult{true, {}}
            : rhi::ValidationResult{false, "Vulkan RHI descriptor binding is not written"};
    }

    rhi::ValidationResult validateBindingElement(
        std::uint32_t binding, std::uint32_t element) const override
    {
        if (originalSynchronous_) {
            if (const auto* id = originalScopedContentDiagnostic())
                return {false, id};
            return hasWrittenBindingElement(binding, element)
                ? rhi::ValidationResult{true, {}}
                : rhi::ValidationResult{false, "RHI-SYNCHRONOUS-GRAPHICS-WRITE-ELEMENT"};
        }
        if (!isCurrentAllocation())
            return {false,
                "RHI-DESCRIPTOR-ALLOCATION-STALE: Vulkan descriptor array validation after arena "
                "reset"};
        return validateCurrentBindingElement(binding, element);
    }

    rhi::ValidationResult validateResources(
        rhi::DescriptorContentRequirement content) const override
    {
        const char* unused = nullptr;
        return validateResourcesForUse(content, nullptr, unused, false);
    }

    rhi::ValidationResult validateResourcesForUse(rhi::DescriptorContentRequirement content,
        const core::MutationJournal* journal,
        const char*& stateDiagnostic,
        bool inspectState = true,
        rhi::CommandValidationMode mode = rhi::CommandValidationMode::Full,
        VulkanRhiResourceRegistry::DrawReadScope* drawRead = nullptr) const
    {
        if (!isCurrentAllocation())
            return {false, "RHI-DESCRIPTOR-ALLOCATION-STALE: descriptor set bind"};
        if (originalSynchronous_) {
            if (drawRead)
                drawRead->end();
            if (const auto* id = originalScopedContentDiagnostic())
                return {false, id};
            if (content == rhi::DescriptorContentRequirement::CompleteLayout)
                for (const auto written : written_)
                    if (!written)
                        return {false, "RHI-SYNCHRONOUS-GRAPHICS-WRITE-ELEMENT"};
            if (inspectState && !stateDiagnostic)
                stateDiagnostic = resourceUseDiagnostic(journal);
            return {true, {}};
        }
        const auto inspect = [&](const auto& observe) -> rhi::ValidationResult {
            std::uint32_t index = 0u;
            for (const auto& binding : layout_.bindings)
                for (std::uint32_t element = 0u; element < binding.arrayCount; ++element, ++index) {
                    if (content == rhi::DescriptorContentRequirement::WrittenElements
                        && !written_[index])
                        continue;
                    if (!written_[index])
                        return {false, "Vulkan descriptor array element is not written"};
                    const auto& write = lastWrites_[index];
                    // One fresh registry observation per consumption. It is never
                    // cached: public destruction, seals and logical access stay live.
                    const auto& publication = nativePayload_->completedTextures[index];
                    if (mode == rhi::CommandValidationMode::Runtime && drawRead && resourceRegistry_
                        && !publication.source) {
                        // The descriptor already owns the written payload. Verify the
                        // registry still identifies that exact owner before borrowing it.
                        const auto current = drawRead->observeRetained(*resourceRegistry_,
                            write.resource,
                            nativePayload_->resources[index],
                            binding.type == rhi::DescriptorType::StorageBuffer);
                        if (current.resource) {
                            if (current.resource->backendVulkanOriginalContentExclusive())
                                return {false, "RHI-TEXTURE-CONTENT-EXCLUSIVE-USE"};
                            const auto valid = validateRegisteredDescriptorViewLive(
                                current, write.resourceKind, binding.type);
                            if (!valid.success)
                                return valid;
                            if (inspectState && !stateDiagnostic)
                                stateDiagnostic = descriptorResourceStateDiagnostic(
                                    current, write.type, write.resourceState, journal);
                            continue;
                        }
                    }
                    const auto current = observe(write.resource);
                    rhi::ValidationResult result;
                    if (publication.source) {
                        result = validateCompletedTexture(binding, write, publication, &current);
                    } else {
                        if (current.resource
                            && current.resource->backendVulkanOriginalContentExclusive())
                            return {false, "RHI-TEXTURE-CONTENT-EXCLUSIVE-USE"};
                        result = validateRegisteredDescriptorViewLive(
                            current, write.resourceKind, binding.type);
                        if (result.success) {
                            const auto& prepared = nativePayload_->resources[index];
                            if (current.resource.get() != prepared.get()
                                || !core::SharedOwnerProjection::sameOwner(
                                    current.resource, prepared))
                                return {false, "RHI-VULKAN-DESCRIPTOR-RESOURCE-IDENTITY"};
                            // The successful write prepared shape for this exact
                            // retained immutable payload and binding. Full audits it.
                            if (mode == rhi::CommandValidationMode::Full)
                                result = validateRegisteredDescriptorViewShape(current,
                                    write.resourceKind,
                                    binding.type,
                                    binding.textureViewDimensionConstrained,
                                    binding.textureViewDimension,
                                    binding.depthTexture);
                        }
                    }
                    if (!result.success)
                        return result;
                    if (inspectState && !stateDiagnostic)
                        stateDiagnostic = resourceRegistry_
                            ? descriptorResourceStateDiagnostic(
                                  current, write.type, write.resourceState, journal)
                            : "RHI-VULKAN-DESCRIPTOR-RESOURCE-STATE-REGISTRY";
                }
            return {true, {}};
        };
        if (drawRead && resourceRegistry_)
            return inspect([&](rhi::GpuResourceId id) {
                return drawRead->observe(*resourceRegistry_, id);
            });
        return resourceRegistry_ ? resourceRegistry_->inspectResources(inspect)
                                 : inspect([](rhi::GpuResourceId) {
                                       return VulkanRhiResourceRegistry::ResourceObservation{};
                                   });
    }

    // Caller has checked the arena once for this synchronous consumption.
    // Resource/content validity is deliberately checked again on every call.
    rhi::ValidationResult validateCurrentBindingElement(
        std::uint32_t binding, std::uint32_t element) const
    {
        const auto index = rhi::descriptorElementIndex(layout_, binding, element);
        const auto* desc = findBinding(layout_, binding);
        if (!desc || index == UINT32_MAX || index >= written_.size())
            return {false, "Vulkan descriptor array element is not written"};
        return validateCurrentBindingElement(*desc, index);
    }

    rhi::ValidationResult validateCurrentBindingElement(
        const rhi::DescriptorBindingDesc& binding, std::uint32_t index) const
    {
        if (!written_[index])
            return {false, "Vulkan descriptor array element is not written"};
        const auto& publication = nativePayload_->completedTextures[index];
        if (publication.source)
            return validateCompletedTexture(binding, lastWrites_[index], publication);
        return validateTextureViewContract(binding, lastWrites_[index]);
    }

    const char* resourceUseDiagnostic(const core::MutationJournal* journal) const noexcept
    {
        if (!resourceRegistry_)
            return "RHI-VULKAN-DESCRIPTOR-RESOURCE-STATE-REGISTRY";
        for (std::size_t i = 0u; i < written_.size(); ++i) {
            if (!written_[i])
                continue;
            const auto& write = lastWrites_[i];
            if (const auto* id = descriptorResourceStateDiagnostic(
                    *resourceRegistry_, write.resource, write.type, write.resourceState, journal))
                return id;
        }
        return nullptr;
    }

    rhi::DescriptorSetStats stats() const override
    {
        rhi::DescriptorSetStats stats;
        stats.bindingCount = static_cast<std::uint32_t>(layout_.bindings.size());
        stats.writtenBindings = isCurrentAllocation() ? writtenCount_ : 0u;
        stats.backendFallbacksHiddenFromUpperLayer = true;
        stats.nativeHandleExposedToUpperLayer = false;
        return stats;
    }

    core::LifetimeEpoch::Ticket allocationEpochTicket() const noexcept override
    {
        return arenaGeneration_.ticket();
    }

    std::optional<rhi::DescriptorBindingWrite> successfulBindingWrite(
        std::uint32_t binding, std::uint32_t element) const noexcept override
    {
        const auto index = rhi::descriptorElementIndex(layout_, binding, element);
        return isCurrentAllocation() && index != UINT32_MAX && index < written_.size()
                && written_[index]
            ? std::optional<rhi::DescriptorBindingWrite>(lastWrites_[index])
            : std::nullopt;
    }

private:
    const char* originalSynchronousDiagnostic() const noexcept
    {
        if (!originalSynchronous_ || !originalSynchronous_->runtime->valid()
            || originalSynchronous_->runtime->syntheticRuntime() || !isCurrentAllocation())
            return "RHI-SYNCHRONOUS-GRAPHICS-WRITE-RETIRED";
        const auto& publication = *originalSynchronous_;
        if (contentRevision() != publication.revision + std::uint64_t(publication.committed))
            return "RHI-SYNCHRONOUS-GRAPHICS-WRITE-REVISION";
        if (const auto* id = std::visit(
                [](const auto& source) -> const char* {
                    using T = std::decay_t<decltype(source)>;
                    if constexpr (std::is_same_v<T, std::monostate>)
                        return "RHI-SYNCHRONOUS-GRAPHICS-WRITE-PIPELINE-SOURCE";
                    else
                        return std::remove_const_t<typename T::element_type>::validateOriginal(
                            source);
                },
                publication.pipeline))
            return id;
        const auto sourceQuota = std::visit(
            [](const auto& source) -> std::shared_ptr<core::CpuMemoryQuota> {
                using T = std::decay_t<decltype(source)>;
                if constexpr (std::is_same_v<T, std::monostate>)
                    return {};
                else
                    return source->originalMetadataQuota();
            },
            publication.pipeline);
        if (const auto* id = originalResourceRegistration().diagnostic())
            return id;
        if (const auto* id = publication.arena->originalResourceRegistration().diagnostic())
            return id;
        for (std::size_t i = 0u; i < publication.quotas.size(); ++i)
            if (!publication.quotas[i]
                || publication.quotas[i]->limitBytes() != publication.quotaLimits[i])
                return "RHI-SYNCHRONOUS-GRAPHICS-WRITE-QUOTA";
        for (const auto& binding : publication.bindings) {
            if (!publication.sampledColor.empty())
                if (const auto* view =
                        std::get_if<std::shared_ptr<const rhi::OriginalCommandTextureViewSource>>(
                            &binding.owner)) {
                    if (const auto* id = rhi::OriginalTextureUploadPublication::validateOriginal(
                            binding.sampledUpload))
                        return id;
                    if (const auto* id = binding.sampledUpload->validateView(*view))
                        return id;
                    if (const auto* id =
                            binding.sampledUpload->validateReadVisibility(binding.element.stages))
                        return id;
                    if (const auto* id = rhi::OriginalOrdinarySampledColorRead::validate(
                            **view, binding.sampledColorRead))
                        return id;
                }
            if (binding.element.write.type == rhi::DescriptorType::StorageBuffer) {
                const auto* buffer =
                    std::get_if<std::shared_ptr<const rhi::OriginalCommandBufferLease>>(
                        &binding.owner);
                if (!buffer || !*buffer || (*buffer)->originalObject()->gpuWritesSealed())
                    return "RHI-BUFFER-GPU-WRITES-SEALED";
            }
            if (const auto* id = rhi::OriginalCommandDescriptorDependencies::validateOwner(
                    binding.owner, binding.element.registrationGeneration, sourceQuota))
                return id;
            const auto payload = resourceRegistry_->payload(binding.element.write.resource);
            const auto expected = std::visit(
                [](const auto& source) {
                    return vulkanRhiNativePayload(*source->originalObject());
                },
                binding.owner);
            if (!payload || !core::SharedOwnerProjection::sameOwner(payload, expected)
                || payload->backendVulkanDeviceHandle() != publication.runtime->logicalDevice())
                return "RHI-SYNCHRONOUS-GRAPHICS-WRITE-RESOURCE-IDENTITY";
        }
        return nullptr;
    }

    static bool sameWrite(
        const rhi::DescriptorBindingWrite& lhs, const rhi::DescriptorBindingWrite& rhs) noexcept
    {
        return rhi::descriptorBindingWriteMatches(lhs, rhs);
    }

    rhi::ValidationResult validateTextureViewContract(
        const rhi::DescriptorBindingDesc& binding, const rhi::DescriptorBindingWrite& write) const
    {
        return validateRegisteredDescriptorView(resourceRegistry_,
            write.resource,
            write.resourceKind,
            binding.type,
            binding.textureViewDimensionConstrained,
            binding.textureViewDimension,
            binding.depthTexture);
    }

    rhi::ValidationResult validateCompletedTexture(const rhi::DescriptorBindingDesc& binding,
        const rhi::DescriptorBindingWrite& write,
        const VulkanCompletedTexturePublication& publication,
        const VulkanRhiResourceRegistry::ResourceObservation* observed = nullptr) const
    {
        const bool cell = bool(publication.cellIdentity);
        if (!publication.source
            || unsigned(bool(publication.content)) + unsigned(bool(publication.depthContent))
                    + unsigned(cell)
                != 1u)
            return {false, "RHI-COMPLETED-TEXTURE-DESCRIPTOR-PROVENANCE"};
        if (cell) {
            if (const auto* id =
                    rhi::OriginalTextureCellDescriptorContract::validateSource(publication.source,
                        *publication.cellIdentity,
                        publication.cellRequest.contractVersion))
                return {false, id};
            if (const auto* id = rhi::OriginalTextureCellDescriptorContract::validateBinding(
                    binding, write, publication.cellRequest.contractVersion))
                return {false, id};
        } else if (publication.depthContent) {
            if (const auto* id = rhi::OriginalCompletedTextureDescriptorContract::validateSource(
                    publication.depthContent, 4u))
                return {false, id};
            const auto& original = publication.depthContent->originalViewSource();
            if (original.get() != publication.source.get()
                || !core::SharedOwnerProjection::sameOwner(original, publication.source))
                return {false, "RHI-COMPLETED-TEXTURE-DESCRIPTOR-PROVENANCE"};
        } else if (const auto* id = rhi::OriginalCompletedTextureDescriptorContract::validateSource(
                       publication.source,
                       *publication.content,
                       publication.colorPublicationVersion))
            return {false, id};
        const auto runtime = nativeResources_.runtime();
        const auto view = vulkanRhiNativePayload(*publication.source->originalObject());
        const auto parent =
            vulkanRhiNativePayload(*publication.source->originalParentLease()->originalObject());
        const auto registered = observed ? *observed
            : resourceRegistry_          ? resourceRegistry_->observeResource(write.resource)
                                         : VulkanRhiResourceRegistry::ResourceObservation{};
        if (!runtime || !runtime->valid() || runtime->syntheticRuntime()
            || (!cell && write.type != rhi::DescriptorType::SampledTexture)
            || binding.type != write.type
            || write.resourceKind != rhi::DescriptorResourceKind::TextureView
            || write.resourceState
                != (cell && write.type == rhi::DescriptorType::StorageTexture
                        ? rhi::ResourceState::ShaderWrite
                        : rhi::ResourceState::ShaderRead)
            || binding.depthTexture != bool(publication.depthContent)
            || write.resource != publication.source->resource() || !view || !parent
            || !core::SharedOwnerProjection::sameOwner(view, registered.resource)
            || !core::SharedOwnerProjection::sameOwner(
                parent, view->backendVulkanTextureViewParentPayload())
            || !view->backendVulkanOriginalContentExclusive()
            || view->backendVulkanDeviceHandle() != runtime->logicalDevice()
            || parent->backendVulkanDeviceHandle() != runtime->logicalDevice()
            || !view->backendVulkanImageHandle()
            || view->backendVulkanImageHandle() != parent->backendVulkanImageHandle())
            return {false, "RHI-COMPLETED-TEXTURE-DESCRIPTOR-NATIVE-IDENTITY"};
        if (publication.colorPublicationVersion == 5u) {
            const auto format = publication.source->originalObject()->desc().format;
            if (format != rhi::TextureFormat::Rgba8Unorm
                && format != rhi::TextureFormat::Rgba16Float)
                return {false, "RHI-VULKAN-COMPLETED-HDR-FORMAT"};
            VkFormatFeatureFlags required =
                VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
            if (binding.sampledTextureFilterable)
                required |= VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
            if ((publication.colorFormatFeatures & required) != required)
                return {false, "RHI-VULKAN-COMPLETED-HDR-FORMAT-FEATURES"};
        }
        return validateRegisteredDescriptorViewShape(registered,
            write.resourceKind,
            binding.type,
            binding.textureViewDimensionConstrained,
            binding.textureViewDimension,
            binding.depthTexture);
    }

    rhi::ValidationResult publishValidatedWrite(const rhi::DescriptorBindingWrite& write,
        std::uint32_t index,
        const VulkanCompletedTexturePublication& publication)
    {
        if (originalSynchronous_)
            return {false, "RHI-SYNCHRONOUS-GRAPHICS-WRITE-IMMUTABLE"};
        const auto nativeWrite = writeNativeDescriptor(write);
        if (!nativeWrite.success)
            return nativeWrite;
        nativePayload_->resources[index] = resourceRegistry_->payload(write.resource);
        auto& retained = nativePayload_->completedTextures[index];
        retained.source = publication.source;
        retained.depthContent = publication.depthContent;
        retained.content.reset();
        if (publication.content)
            retained.content.emplace(*publication.content);
        retained.cellIdentity.reset();
        if (publication.cellIdentity)
            retained.cellIdentity.emplace(*publication.cellIdentity);
        retained.cellRequest = publication.cellRequest;
        retained.colorPublicationVersion = publication.colorPublicationVersion;
        retained.colorFormatFeatures = publication.colorFormatFeatures;
        if (!written_[index])
            ++writtenCount_;
        written_[index] = true;
        lastWrites_[index] = write;
        return {true, {}};
    }

    rhi::ValidationResult writeNativeDescriptor(const rhi::DescriptorBindingWrite& write)
    {
        if (!nativePayload_->hasNativeSet() || !nativeResources_.connected()) {
            return {true, ""};
        }
        const auto device = nativeResources_.runtime();
        if (device && device->syntheticRuntime()) {
            if (auto stats = nativeResources_.sharedStats()) {
                ++stats->nativeDescriptorWriteCount;
            }
            return {true, ""};
        }
        const auto descriptorSet = nativePayload_->backendVulkanDescriptorSetHandle();
        const auto resource =
            resourceRegistry_ ? resourceRegistry_->payload(write.resource) : nullptr;
        if (!device || !descriptorSet || !resource) {
            return {false, "Vulkan RHI native descriptor write requires tracked native payloads"};
        }
        const auto* binding = findBinding(layout_, write.binding);
        if (!binding) {
            return {false, "Vulkan RHI native descriptor binding does not exist"};
        }
        const auto bindingIndex =
            rhi::descriptorElementIndex(layout_, write.binding, write.arrayElement);
        auto* updateDescriptorSets = functionFrom<PFN_vkUpdateDescriptorSets>(
            device->getDeviceProcAddr("vkUpdateDescriptorSets"));
        if (!updateDescriptorSets) {
            return {false, "Vulkan RHI native descriptor write missing vkUpdateDescriptorSets"};
        }

        VkDescriptorBufferInfo bufferInfo{};
        VkDescriptorImageInfo imageInfo{};
        VkWriteDescriptorSet nativeWrite{};
        nativeWrite.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        nativeWrite.dstSet = descriptorSet;
        nativeWrite.dstBinding = write.binding;
        nativeWrite.dstArrayElement = write.arrayElement;
        nativeWrite.descriptorCount = 1;
        nativeWrite.descriptorType = descriptorTypeFor(write.type, binding->dynamicOffset);
        if (write.resourceKind == rhi::DescriptorResourceKind::Buffer) {
            const auto buffer = resource->backendVulkanBufferHandle();
            if (!buffer) {
                return {false, "Vulkan RHI native descriptor write requires a buffer payload"};
            }
            bufferInfo.buffer = buffer;
            bufferInfo.offset = write.bufferBindingRange.contractVersion == 2u
                ? write.bufferBindingRange.offsetBytes
                : 0u;
            bufferInfo.range = write.bufferBindingRange.contractVersion == 2u
                ? write.bufferBindingRange.sizeBytes
                : VK_WHOLE_SIZE;
            nativeWrite.pBufferInfo = &bufferInfo;
            nativePayload_->bufferRanges[bindingIndex] = {bufferInfo.offset, bufferInfo.range};
            if (std::getenv("ARP_FORWARD_PLUS_DESCRIPTOR_TRACE") != nullptr && write.binding >= 6u
                && write.binding <= 10u) {
                std::cerr << "[vulkan-descriptor-trace] set=" << descriptorSet
                          << " layout=" << nativePayload_->backendVulkanDescriptorSetLayoutHandle()
                          << " binding=" << write.binding << " resource=" << write.resource.value
                          << " vkBuffer=" << buffer << '\n';
            }
        } else if (write.resourceKind == rhi::DescriptorResourceKind::TextureView) {
            const auto image = resource->backendVulkanImageHandle();
            if (!image) {
                return {false, "Vulkan RHI native descriptor write requires an image payload"};
            }
            if (!resource->backendVulkanTextureViewDescAvailable()) {
                return {
                    false, "Vulkan RHI native descriptor write requires a texture view payload"};
            }
            const auto imageView = resource->backendVulkanImageViewHandle();
            if (!imageView)
                return {false, "Vulkan RHI native descriptor write requires an image view payload"};
            imageInfo.imageView = imageView;
            if (write.type == rhi::DescriptorType::StorageTexture
                || write.resourceState == rhi::ResourceState::ShaderWrite) {
                imageInfo.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
            } else if (write.type == rhi::DescriptorType::InputAttachment) {
                imageInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            } else {
                imageInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            }
            nativeWrite.pImageInfo = &imageInfo;

            updateDescriptorSets(device->logicalDevice(), 1, &nativeWrite, 0, nullptr);
            // Native views are owned by the retained TextureView payload. The
            // separate vector remains exclusively for original publication views.
            if (auto stats = nativeResources_.sharedStats()) {
                ++stats->nativeDescriptorWriteCount;
            }
            return {true, ""};
        } else if (write.resourceKind == rhi::DescriptorResourceKind::Sampler) {
            const auto sampler = resource->backendVulkanSamplerHandle();
            if (!sampler) {
                return {false, "Vulkan RHI native descriptor write requires a sampler payload"};
            }
            imageInfo.sampler = sampler;
            nativeWrite.pImageInfo = &imageInfo;
        } else {
            return {false, "Vulkan RHI native descriptor resource kind is unsupported"};
        }

        updateDescriptorSets(device->logicalDevice(), 1, &nativeWrite, 0, nullptr);
        if (auto stats = nativeResources_.sharedStats()) {
            ++stats->nativeDescriptorWriteCount;
        }
        return {true, ""};
    }

    rhi::DescriptorSetAllocation allocation_;
    rhi::DescriptorLayoutDesc layout_;
    core::LifetimeEpoch::Observation arenaGeneration_;
    std::shared_ptr<VulkanDescriptorStorage> nativePayload_;
    VulkanRhiNativeResourceAllocator nativeResources_;
    std::shared_ptr<VulkanRhiResourceRegistry> resourceRegistry_;
    core::pmr::Vector<bool> written_;
    std::uint32_t writtenCount_ = 0u;
    core::pmr::Vector<rhi::DescriptorBindingWrite> lastWrites_;
    std::shared_ptr<OriginalSynchronousPublication> originalSynchronous_;
};

class VulkanRhiDescriptorTable final : public rhi::DescriptorTable {
public:
    VulkanRhiDescriptorTable(rhi::DescriptorTableAllocation allocation,
        rhi::DescriptorTableDesc desc,
        const core::LifetimeEpoch& arenaGeneration,
        std::shared_ptr<VulkanRhiResourceRegistry> resourceRegistry,
        std::shared_ptr<rhi::semantics::DirectObjectBudgetLease> generationBudget)
        : allocation_(std::move(allocation)), desc_(std::move(desc)),
          arenaGeneration_(arenaGeneration.observe()),
          written_(desc_.capacity, false, &core::defaultCpuMemoryResource()),
          resourceRegistry_(std::move(resourceRegistry)),
          writes_(desc_.capacity, &core::defaultCpuMemoryResource()),
          generationBudget_(std::move(generationBudget))
    {}

    const rhi::DescriptorTableAllocation& allocation() const override { return allocation_; }

    const rhi::DescriptorTableDesc& desc() const override { return desc_; }

    rhi::ValidationResult writeImpl(const rhi::DescriptorTableWrite& write) override
    {
        if (!isCurrentAllocation()) {
            return {false,
                "RHI-DESCRIPTOR-ALLOCATION-STALE: Vulkan RHI descriptor table allocation is stale"};
        }
        if (write.index >= desc_.capacity) {
            return {false, "Vulkan RHI descriptor table index is out of range"};
        }
        if (write.type != desc_.type) {
            return {false, "Vulkan RHI descriptor table type mismatch"};
        }
        if (!write.resource.isValid()) {
            return {false, "Vulkan RHI descriptor table write requires a resource id"};
        }
        if (!resourceRegistry_ || !resourceRegistry_->payload(write.resource)) {
            return {false, "RHI-DESCRIPTOR-RESOURCE-NOT-LIVE: Vulkan table resource is unknown"};
        }
        const auto parent = validateView(write.resource, write.resourceKind);
        if (!parent.success)
            return parent;
        writes_[write.index] = write;
        if (!written_[write.index])
            ++writtenCount_;
        written_[write.index] = true;
        return {true, ""};
    }

    bool isCurrentAllocation() const override
    {
        return allocation_.success && arenaGeneration_.isCurrent();
    }

    bool hasWrittenDescriptor(std::uint32_t index) const override
    {
        return isCurrentAllocation() && index < written_.size() && written_[index];
    }

    rhi::ValidationResult validateDescriptor(std::uint32_t index) const override
    {
        if (!isCurrentAllocation()) {
            return {false,
                "RHI-DESCRIPTOR-ALLOCATION-STALE: Vulkan RHI descriptor table allocation is stale"};
        }
        if (!hasWrittenDescriptor(index)) {
            return {false, "Vulkan RHI descriptor table slot is not written"};
        }
        if (!resourceRegistry_ || !resourceRegistry_->payload(writes_[index].resource)) {
            return {false, "RHI-DESCRIPTOR-RESOURCE-NOT-LIVE: Vulkan table resource is unknown"};
        }
        return validateView(writes_[index].resource, writes_[index].resourceKind);
    }

    const char* resourceUseDiagnostic(const core::MutationJournal* journal) const noexcept
    {
        if (!resourceRegistry_)
            return "RHI-VULKAN-DESCRIPTOR-RESOURCE-STATE-REGISTRY";
        for (std::size_t i = 0u; i < written_.size(); ++i) {
            if (!written_[i])
                continue;
            const auto& write = writes_[i];
            if (const auto* id = descriptorResourceStateDiagnostic(*resourceRegistry_,
                    write.resource,
                    write.type,
                    rhi::ResourceState::ShaderRead,
                    journal))
                return id;
        }
        return nullptr;
    }

    rhi::DescriptorTableStats stats() const override
    {
        rhi::DescriptorTableStats stats;
        stats.capacity = desc_.capacity;
        stats.writtenDescriptors = isCurrentAllocation() ? writtenCount_ : 0u;
        stats.backendFallbacksHiddenFromUpperLayer = true;
        stats.nativeHandleExposedToUpperLayer = false;
        return stats;
    }

    core::LifetimeEpoch::Ticket allocationEpochTicket() const noexcept override
    {
        return arenaGeneration_.ticket();
    }

    std::optional<rhi::DescriptorTableWrite> successfulDescriptorWrite(
        std::uint32_t index) const noexcept override
    {
        return hasWrittenDescriptor(index)
            ? std::optional<rhi::DescriptorTableWrite>(writes_[index])
            : std::nullopt;
    }

private:
    rhi::DescriptorTableAllocation allocation_;

    rhi::ValidationResult validateView(
        rhi::GpuResourceId id, rhi::DescriptorResourceKind kind) const
    {
        return validateRegisteredDescriptorView(resourceRegistry_,
            id,
            kind,
            desc_.type,
            desc_.textureViewDimensionConstrained,
            desc_.textureViewDimension,
            desc_.depthTexture);
    }

    rhi::DescriptorTableDesc desc_;
    core::LifetimeEpoch::Observation arenaGeneration_;
    core::pmr::Vector<bool> written_;
    std::uint32_t writtenCount_ = 0u;
    std::shared_ptr<VulkanRhiResourceRegistry> resourceRegistry_;
    core::pmr::Vector<rhi::DescriptorTableWrite> writes_;
    std::shared_ptr<rhi::semantics::DirectObjectBudgetLease> generationBudget_;
};

class VulkanRhiDescriptorArena final : public rhi::DescriptorArena {
public:
    const char* validateOriginalLossSource(const std::shared_ptr<VulkanRhiRuntime>& runtime,
        const std::shared_ptr<VulkanRhiResourceRegistry>& registry) const noexcept
    {
        return runtime && runtime->valid() && !runtime->syntheticRuntime()
                && core::SharedOwnerProjection::sameOwner(runtime, nativeResources_.runtime())
                && core::SharedOwnerProjection::sameOwner(registry, resourceRegistry_)
                && requireNativeDescriptorAllocation_ && generation_.isActive()
            ? nullptr
            : "RHI-VULKAN-DESCRIPTOR-LOSS-ARENA-SOURCE";
    }

    VulkanRhiDescriptorArena(const rhi::DescriptorArenaDesc& desc,
        VulkanRhiNativeResourceAllocator nativeResources,
        std::shared_ptr<VulkanRhiResourceRegistry> resourceRegistry,
        bool requireNativeDescriptorAllocation,
        std::shared_ptr<rhi::semantics::DirectObjectBudgetTracker> directObjectBudget,
        std::shared_ptr<rhi::semantics::DirectObjectBudgetLease> generationBudget)
        : nativeResources_(std::move(nativeResources)),
          resourceRegistry_(std::move(resourceRegistry)),
          requireNativeDescriptorAllocation_(requireNativeDescriptorAllocation),
          directObjectBudget_(std::move(directObjectBudget)),
          generationBudget_(std::move(generationBudget))
    {
        stats_.maxSets = desc.maxSets;
        stats_.maxDescriptors = desc.maxDescriptors;
    }

    rhi::DescriptorSetAllocation allocateSet(const rhi::DescriptorLayoutDesc& layout) override
    {
        if (directObjectBudget_ && !generationBudget_)
            return {false, "RHI-DIRECT-DESCRIPTOR-GENERATION-BUDGET", 0u, 0u};
        if (!generation_.isActive()) {
            return {false, "RHI-DESCRIPTOR-GENERATION-EXHAUSTED", 0u, 0u};
        }
        rhi::DescriptorSetAllocation allocation;
        const auto validation = rhi::validateDescriptorLayout(layout);
        if (!validation.success) {
            allocation.diagnostics = validation.diagnostics;
            return allocation;
        }
        std::uint32_t descriptorCount = 0u;
        const auto count = rhi::countDescriptorElements(layout, descriptorCount);
        if (!count.success)
            return {false, count.diagnostics, 0u, 0u};
        if (stats_.allocatedSets >= stats_.maxSets
            || stats_.allocatedDescriptors > stats_.maxDescriptors
            || descriptorCount > stats_.maxDescriptors - stats_.allocatedDescriptors) {
            allocation.diagnostics = "Vulkan RHI descriptor arena capacity exceeded";
            return allocation;
        }
        allocation.success = true;
        allocation.setIndex = stats_.allocatedSets++;
        allocation.descriptorCapacity = descriptorCount;
        stats_.allocatedDescriptors += descriptorCount;
        return allocation;
    }

    ::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::DescriptorSet>> allocateDescriptorSet(
        const rhi::DescriptorSetDesc& desc) override
    try {
        using Output = ::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::DescriptorSet>>;
        auto copied = arp::rhi::DescriptorStateCopy::copy(desc);
        core::MutationSnapshot snapshot0(stats_);
        core::MutationJournal journal;
        if (!(snapshot0.prepare(journal)))
            throw core::DiagnosticError("RHI-DESCRIPTOR-ALLOCATION-JOURNAL");
        auto allocation = allocateSet(copied.layout);
        if (!allocation.success) {
            return Output::failure(allocation.diagnostics.c_str());
        }
        auto availableSets = stats_.maxSets - stats_.allocatedSets + 1u;
        if (allocation.descriptorCapacity)
            availableSets = std::min(availableSets,
                1u
                    + (stats_.maxDescriptors - stats_.allocatedDescriptors)
                        / allocation.descriptorCapacity);
        auto nativeDescriptor =
            nativeResources_.createDescriptorSet(copied.layout, pages_, availableSets);
        if (requireNativeDescriptorAllocation_
            && (!nativeDescriptor.success || !nativeDescriptor.payload)) {
            return Output::failure("RHI-VULKAN-DESCRIPTOR-NATIVE-CREATION-FAILED");
        }
        auto candidate = arp::core::makeUnique<VulkanRhiDescriptorSet>(std::move(allocation),
            std::move(copied.layout),
            generation_,
            nativeDescriptor.payload,
            nativeResources_,
            resourceRegistry_,
            generationBudget_);
        journal.commit();
        return Output::success(std::move(candidate));
    } catch (const std::bad_alloc&) {
        return ::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::DescriptorSet>>::failure(
            "RHI-DESCRIPTOR-ALLOCATION-CPU-ALLOCATION");
    }

    rhi::DescriptorTableAllocation allocateTable(const rhi::DescriptorTableDesc& desc) override
    {
        if (directObjectBudget_ && !generationBudget_)
            return {false, "RHI-DIRECT-DESCRIPTOR-GENERATION-BUDGET", 0u, 0u};
        if (!generation_.isActive()) {
            return {false, "RHI-DESCRIPTOR-GENERATION-EXHAUSTED", 0u, 0u};
        }
        rhi::DescriptorTableAllocation allocation;
        if (desc.label.empty() || desc.capacity == 0 || desc.stages == rhi::ShaderStage::None) {
            allocation.diagnostics = "Vulkan RHI descriptor table desc is invalid";
            return allocation;
        }
        const auto shape = rhi::validateDescriptorTextureRequirement(
            desc.type, desc.textureViewDimensionConstrained, desc.depthTexture);
        if (!shape.success)
            return {false, shape.diagnostics, 0u, 0u};
        if (stats_.allocatedTables >= stats_.maxSets
            || stats_.allocatedDescriptors > stats_.maxDescriptors
            || desc.capacity > stats_.maxDescriptors - stats_.allocatedDescriptors) {
            allocation.diagnostics = "Vulkan RHI descriptor arena table capacity exceeded";
            return allocation;
        }
        allocation.success = true;
        allocation.tableIndex = stats_.allocatedTables++;
        allocation.descriptorCapacity = desc.capacity;
        stats_.allocatedDescriptors += desc.capacity;
        return allocation;
    }

    ::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::DescriptorTable>> allocateDescriptorTable(
        const rhi::DescriptorTableDesc& desc) override
    try {
        using Output = ::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::DescriptorTable>>;
        auto copied = arp::rhi::DescriptorStateCopy::copy(desc);
        core::MutationSnapshot snapshot0(stats_);
        core::MutationJournal journal;
        if (!(snapshot0.prepare(journal)))
            throw core::DiagnosticError("RHI-DESCRIPTOR-ALLOCATION-JOURNAL");
        auto allocation = allocateTable(copied);
        if (!allocation.success) {
            return Output::failure(allocation.diagnostics.c_str());
        }
        auto candidate = arp::core::makeUnique<VulkanRhiDescriptorTable>(std::move(allocation),
            std::move(copied),
            generation_,
            resourceRegistry_,
            generationBudget_);
        journal.commit();
        return Output::success(std::move(candidate));
    } catch (const std::bad_alloc&) {
        return ::arp::rhi::Result<::arp::core::UniquePtr<::arp::rhi::DescriptorTable>>::failure(
            "RHI-DESCRIPTOR-ALLOCATION-CPU-ALLOCATION");
    }

    rhi::DescriptorArenaStats stats() const override { return stats_; }

    rhi::Status reset() override
    try {
        generation_.advance();
        pages_.clear();
        stats_.allocatedSets = 0;
        stats_.allocatedTables = 0;
        stats_.allocatedDescriptors = 0;
        generationBudget_.reset();
        if (!generation_.isActive())
            return rhi::Status::failure("RHI-DESCRIPTOR-GENERATION-EXHAUSTED");
        if (directObjectBudget_ && generation_.isActive()) {
            auto reservation = directObjectBudget_->reserve(
                rhi::semantics::DirectObjectBudgetKind::DescriptorArena, stats_.maxDescriptors);
            if (reservation.success)
                generationBudget_ = core::makeShared<rhi::semantics::DirectObjectBudgetLease>(
                    std::move(reservation.lease));
            else
                return rhi::Status::failure("RHI-DIRECT-DESCRIPTOR-GENERATION-BUDGET");
        }
        return rhi::Status::success();
    } catch (const std::bad_alloc&) {
        return rhi::Status::failure("RHI-DESCRIPTOR-RESET-CPU-ALLOCATION");
    }

    core::LifetimeEpoch::Ticket allocationEpochTicket() const noexcept override
    {
        return generation_.ticket();
    }

private:
    core::pmr::Vector<std::shared_ptr<VulkanRhiDescriptorPoolPage>> pages_{
        &core::defaultCpuMemoryResource()};
    rhi::DescriptorArenaStats stats_;
    core::LifetimeEpoch generation_;
    VulkanRhiNativeResourceAllocator nativeResources_;
    std::shared_ptr<VulkanRhiResourceRegistry> resourceRegistry_;
    bool requireNativeDescriptorAllocation_ = false;
    std::shared_ptr<rhi::semantics::DirectObjectBudgetTracker> directObjectBudget_;
    std::shared_ptr<rhi::semantics::DirectObjectBudgetLease> generationBudget_;
};

} // namespace

rhi::Result<arp::core::UniquePtr<rhi::DescriptorArena>> createVulkanRhiDescriptorArena(
    const rhi::DescriptorArenaDesc& desc,
    VulkanRhiNativeResourceAllocator nativeResources,
    std::shared_ptr<VulkanRhiResourceRegistry> resourceRegistry,
    bool requireNativeDescriptorAllocation,
    std::shared_ptr<rhi::semantics::DirectObjectBudgetTracker> directObjectBudget)
{
    using Output = rhi::Result<arp::core::UniquePtr<rhi::DescriptorArena>>;
    if (desc.maxSets == 0 || desc.maxDescriptors == 0) {
        return Output::failure("RHI-VULKAN-DESCRIPTOR-ARENA-CREATION-FAILED");
    }
    std::shared_ptr<rhi::semantics::DirectObjectBudgetLease> generationBudget;
    if (directObjectBudget) {
        auto reservation = directObjectBudget->reserve(
            rhi::semantics::DirectObjectBudgetKind::DescriptorArena, desc.maxDescriptors);
        if (!reservation.success) {
            return Output::failure("RHI-DIRECT-DESCRIPTOR-BUDGET");
        }
        generationBudget =
            core::makeShared<rhi::semantics::DirectObjectBudgetLease>(std::move(reservation.lease));
    }
    return Output::success(
        arp::core::makeUnique<VulkanRhiDescriptorArena>(arp::rhi::DescriptorStateCopy::copy(desc),
            std::move(nativeResources),
            std::move(resourceRegistry),
            requireNativeDescriptorAllocation,
            std::move(directObjectBudget),
            std::move(generationBudget)));
}

std::shared_ptr<VulkanRhiNativeResourcePayload> prepareVulkanOriginalImageCellDescriptors(
    const rhi::BindlessSnapshot& snapshot)
{
    const auto* set = dynamic_cast<const VulkanRhiDescriptorSet*>(snapshot.descriptorSet());
    return set ? set->imageCellPayload(snapshot.plan()) : nullptr;
}

std::shared_ptr<VulkanRhiNativeResourcePayload> vulkanRhiImageCellPayload(
    const rhi::DescriptorSet& descriptor, const rhi::BindlessLoweringPlan& plan)
{
    const auto* set = dynamic_cast<const VulkanRhiDescriptorSet*>(&descriptor);
    return set ? set->imageCellPayload(plan) : nullptr;
}

std::shared_ptr<VulkanRhiNativeResourcePayload> vulkanRhiNativePayload(
    const rhi::DescriptorSet& descriptorSet)
{
    const auto* vulkanDescriptorSet = dynamic_cast<const VulkanRhiDescriptorSet*>(&descriptorSet);
    return vulkanDescriptorSet ? vulkanDescriptorSet->nativePayload() : nullptr;
}

std::shared_ptr<VulkanRhiNativeResourcePayload> vulkanOriginalSynchronousDescriptorPayload(
    const std::shared_ptr<const rhi::OriginalCommandDescriptorSetSource>& source)
{
    if (rhi::OriginalCommandDescriptorSetSource::validateOriginal(source)
        || (source->sourceContractVersion() != 5u && source->sourceContractVersion() != 7u))
        return {};
    const auto* set = dynamic_cast<const VulkanRhiDescriptorSet*>(source->originalObject());
    return set ? set->originalGraphicsPayload() : nullptr;
}

std::shared_ptr<VulkanRhiNativeResourcePayload> vulkanOriginalGraphicsDescriptorPayload(
    const std::shared_ptr<const rhi::OriginalCommandDescriptorSetSource>& source)
{
    if (rhi::OriginalCommandDescriptorSetSource::validateOriginal(source)
        || source->sourceContractVersion() != 5u)
        return {};
    const auto* set = dynamic_cast<const VulkanRhiDescriptorSet*>(source->originalObject());
    return set ? set->originalGraphicsPayload() : nullptr;
}

const char* validateVulkanOriginalDescriptorLossSource(const rhi::DescriptorArena& arena,
    const std::shared_ptr<VulkanRhiRuntime>& runtime,
    const std::shared_ptr<VulkanRhiResourceRegistry>& registry) noexcept
{
    const auto* original = dynamic_cast<const VulkanRhiDescriptorArena*>(&arena);
    return original ? original->validateOriginalLossSource(runtime, registry)
                    : "RHI-VULKAN-DESCRIPTOR-LOSS-ARENA-SOURCE";
}

bool vulkanRhiDescriptorSetContextMatches(const rhi::DescriptorSet& set,
    const std::shared_ptr<VulkanRhiRuntime>& runtime,
    const std::shared_ptr<VulkanRhiResourceRegistry>& registry) noexcept
{
    const auto* original = dynamic_cast<const VulkanRhiDescriptorSet*>(&set);
    return original && original->contextMatches(runtime, registry);
}

const char* validateVulkanOriginalDescriptorLossSource(const rhi::DescriptorSet& set,
    const std::shared_ptr<VulkanRhiRuntime>& runtime,
    const std::shared_ptr<VulkanRhiResourceRegistry>& registry) noexcept
{
    const auto* original = dynamic_cast<const VulkanRhiDescriptorSet*>(&set);
    return original ? original->validateOriginalLossSource(runtime, registry)
                    : "RHI-VULKAN-DESCRIPTOR-LOSS-SET-SOURCE";
}

rhi::ValidationResult validateVulkanDescriptorBinding(
    const rhi::DescriptorSet& object, rhi::CommandValidationMode mode)
{
    const auto* set = dynamic_cast<const VulkanRhiDescriptorSet*>(&object);
    const char* unused = nullptr;
    VulkanRhiResourceRegistry::DrawReadScope scope;
    return set ? set->validateResourcesForUse(rhi::DescriptorContentRequirement::WrittenElements,
                     nullptr,
                     unused,
                     false,
                     mode,
                     mode == rhi::CommandValidationMode::Runtime ? &scope : nullptr)
               : rhi::ValidationResult{false, "RHI-VULKAN-DESCRIPTOR-RESOURCE-STATE-IDENTITY"};
}

rhi::ValidationResult validateVulkanDescriptorConsumption(const rhi::DescriptorSet& object,
    const core::MutationJournal* journal,
    const char*& stateDiagnostic,
    rhi::CommandValidationMode mode,
    VulkanRhiResourceRegistry::DrawReadScope* drawRead)
{
    const auto* set = dynamic_cast<const VulkanRhiDescriptorSet*>(&object);
    return set ? set->validateResourcesForUse(rhi::DescriptorContentRequirement::WrittenElements,
                     journal,
                     stateDiagnostic,
                     true,
                     mode,
                     drawRead)
               : rhi::ValidationResult{false, "RHI-VULKAN-DESCRIPTOR-RESOURCE-STATE-IDENTITY"};
}

rhi::ValidationResult validateVulkanDescriptorConsumption(const rhi::DescriptorTable& object,
    const core::MutationJournal* journal,
    const char*& stateDiagnostic,
    rhi::CommandValidationMode,
    VulkanRhiResourceRegistry::DrawReadScope* drawRead)
{
    if (drawRead)
        drawRead->end();
    const auto live = rhi::validateDescriptorResources(
        object, rhi::DescriptorContentRequirement::WrittenElements);
    if (!live.success)
        return live;
    const auto* table = dynamic_cast<const VulkanRhiDescriptorTable*>(&object);
    if (!table)
        return {false, "RHI-VULKAN-DESCRIPTOR-RESOURCE-STATE-IDENTITY"};
    if (!stateDiagnostic)
        stateDiagnostic = table->resourceUseDiagnostic(journal);
    return {true, {}};
}

} // namespace arp::rhi_vulkan
