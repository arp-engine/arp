#include "rhi/backends/vulkan/vulkan_original_graphics_pipeline.h"

#include "rhi/backends/vulkan/vulkan_backend_objects.h"
#include "rhi/backends/vulkan/vulkan_original_compute_pipeline.h"
#include "rhi/frontend/diagnostics/telemetry_direct_objects.h"
#include "rhi/frontend/pipeline/pipeline_creation_authority.h"
#include "rhi/frontend/pipeline/pipeline_graphics_input.h"
#include "rhi/frontend/pipeline/pipeline_issuers.h"
#include "rhi/frontend/pipeline/pipeline_state_copy.h"
#include "shader/spirv_instruction_view.h"

namespace arp::rhi_vulkan {

VulkanOriginalArtifactGraphicsCreation::VulkanOriginalArtifactGraphicsCreation(ConstructionKey,
    std::shared_ptr<const rhi::OriginalGraphicsPipelineInput> input,
    std::shared_ptr<rhi::PipelineLayout> layout,
    const rhi::RenderPipelineDesc& definition,
    Budget budget,
    std::shared_ptr<core::CpuMemoryQuota> nativeQuota,
    std::shared_ptr<VulkanRhiRuntime> runtime)
    : rhi::OriginalGraphicsPipelineCreation(rhi::PipelineCreationIssuer::graphics(layout)),
      input_(std::move(input)), layout_(std::move(layout)), budget_(budget),
      nativeQuota_(std::move(nativeQuota)), runtime_(std::move(runtime)),
      device_(runtime_->logicalDevice()),
      definition_(rhi::RenderPipelineStateCopy::copy(definition))
{}

rhi::Result<std::shared_ptr<const rhi::OriginalGraphicsPipelineCreation>>
VulkanOriginalArtifactGraphicsCreation::create(const rhi::GpuDevice& device,
    VulkanRhiNativeResourceAllocator& allocator,
    const std::shared_ptr<const rhi::OriginalGraphicsPipelineInput>& input,
    const std::shared_ptr<rhi::PipelineLayout>& layout,
    const rhi::RenderPipelineDesc& authored,
    Budget budget,
    const std::shared_ptr<core::CpuMemoryQuota>& ownerQuota,
    const std::shared_ptr<core::CpuMemoryQuota>& nativeQuota,
    rhi::semantics::DirectObjectBudgetLease lease)
{
    using CreationResult =
        rhi::Result<std::shared_ptr<const rhi::OriginalGraphicsPipelineCreation>>;
    const char* diagnostic = nullptr;
    diagnostic = Contract::validateBudget(budget);
    if (diagnostic || (diagnostic = rhi::OriginalGraphicsPipelineInput::validateOriginal(input)))
        return CreationResult::failure(diagnostic);
    if (!layout || !layout->sharedOwnerMatches(layout)) {
        diagnostic = "RHI-SYNC-GRAPHICS-CREATION-LAYOUT-OWNER";
        return CreationResult::failure(diagnostic);
    }
    if ((diagnostic = device.validateOriginalResourceRegistration(*layout)))
        return CreationResult::failure(diagnostic);
    if (authored.layout != layout.get() || authored.shaderPackage != &input->package()) {
        diagnostic = "RHI-SYNC-GRAPHICS-CREATION-INPUT";
        return CreationResult::failure(diagnostic);
    }
    if ((diagnostic = Contract::validateProfile(authored)))
        return CreationResult::failure(diagnostic);
    if (authored.label.size() > budget.maxLabelBytes) {
        diagnostic = "RHI-SYNC-GRAPHICS-CREATION-LABEL-CAPACITY";
        return CreationResult::failure(diagnostic);
    }
    if (!ownerQuota || ownerQuota->limitBytes() != budget.maxCpuOwnerBytes || !nativeQuota
        || nativeQuota->limitBytes() != budget.maxCpuNativeBytes) {
        diagnostic = "RHI-SYNC-GRAPHICS-CREATION-QUOTA";
        return CreationResult::failure(diagnostic);
    }
    const std::array domains{ownerQuota, nativeQuota, input->quota(), input->artifact()->quota()};
    if (!core::SharedOwnerProjection::hasIndependentOwners(domains.size(),
            [&](std::size_t i) -> const auto& {
                return domains[i];
            })
        || device.overlapsOriginalDeviceCpuOwner(ownerQuota)
        || device.overlapsOriginalDeviceCpuOwner(nativeQuota)
        || layout->originalResourceRegistration().independentCpuQuotaDiagnostic(ownerQuota)
        || layout->originalResourceRegistration().independentCpuQuotaDiagnostic(nativeQuota)) {
        diagnostic = "RHI-SYNC-GRAPHICS-CREATION-QUOTA-DOMAIN";
        return CreationResult::failure(diagnostic);
    }
    auto runtime = allocator.runtime();
    Contract::Facts facts;
    facts.device = runtime && runtime->valid() && !runtime->syntheticRuntime()
        && runtime->logicalDevice() != VK_NULL_HANDLE && !runtime->coreQueueCapabilityDiagnostic();
    facts.methods = facts.device;
    for (const auto* name : {"vkCreateShaderModule",
             "vkDestroyShaderModule",
             "vkCreateDescriptorSetLayout",
             "vkDestroyDescriptorSetLayout",
             "vkCreatePipelineLayout",
             "vkDestroyPipelineLayout",
             "vkCreateRenderPass",
             "vkDestroyRenderPass",
             "vkCreateGraphicsPipelines",
             "vkDestroyPipeline"})
        if (facts.device && !runtime->getDeviceProcAddr(name))
            facts.methods = false;
    const auto decision = Contract::lowering(device.backend(), budget, facts);
    if (!decision.creationEligible) {
        diagnostic = decision.diagnostic;
        return CreationResult::failure(diagnostic);
    }
    const auto target = rhi::OriginalGraphicsPipelineInput::selectTarget(input, device.backend());
    if (target.diagnostic || target.sourceCount != 2u || target.combinedModule
        || target.validatorOnly) {
        diagnostic = target.diagnostic ? target.diagnostic : "RHI-SYNC-GRAPHICS-CREATION-TARGET";
        return CreationResult::failure(diagnostic);
    }
    const auto firstBytes = target.sources[0]->size(), secondBytes = target.sources[1]->size();
    if (firstBytes > budget.maxTargetBytes || secondBytes > budget.maxTargetBytes - firstBytes) {
        diagnostic = "RHI-SYNC-GRAPHICS-CREATION-TARGET-CAPACITY";
        return CreationResult::failure(diagnostic);
    }
    for (std::size_t stage = 0u; stage < 2u; ++stage) {
        const auto& bytes = *target.sources[stage];
        shader::SpirvInstructionView module(bytes.data(), bytes.size());
        if ((diagnostic = module.diagnostic()))
            return CreationResult::failure(diagnostic);
        std::uint32_t entries = 0u;
        for (auto offset = shader::SpirvInstructionView::headerWords;
            offset < module.sizeWords();) {
            shader::SpirvInstructionView::Instruction instruction;
            if (!module.read(offset, instruction)) {
                diagnostic = "RHI-SYNC-GRAPHICS-CREATION-SPIRV-INSTRUCTION";
                return CreationResult::failure(diagnostic);
            }
            // OpCapability = 17. Unknown optional capabilities fail before
            // any native creation; driver acceptance is not a capability fact.
            if (instruction.opcode() == 17u) {
                if (instruction.operands() != 1u) {
                    diagnostic = "RHI-SYNC-GRAPHICS-CREATION-SPIRV-CAPABILITY";
                    return CreationResult::failure(diagnostic);
                }
                diagnostic = rhi::semantics::PipelineCreationLowering::
                    synchronousVulkanGraphicsShaderCapability(
                        instruction.operand(0u), runtime->shaderDrawParametersEnabled());
                if (diagnostic)
                    return CreationResult::failure(diagnostic);
            }
            // SPIR-V OpEntryPoint = 15, ExecutionModel Vertex = 0, Fragment = 4.
            if (instruction.opcode() == 15u) {
                ++entries;
                const auto& entry = stage ? authored.fragmentShader : authored.vertexShader;
                // Entry point interfaces are trailing operands, identified by
                // exact literal length rather than inferred from reflection.
                const auto stringWords =
                    (entry.entryPoint.size() + sizeof(std::uint32_t)) / sizeof(std::uint32_t);
                if (instruction.operands() < 2u + stringWords
                    || instruction.operand(0u) != (stage ? 4u : 0u)
                    || !instruction.stringEquals(
                        2u, entry.entryPoint, instruction.operands() - 2u - stringWords)) {
                    diagnostic = "RHI-SYNC-GRAPHICS-CREATION-SPIRV-ENTRY";
                    return CreationResult::failure(diagnostic);
                }
            }
            offset = instruction.next();
        }
        if (entries != 1u) {
            diagnostic = "RHI-SYNC-GRAPHICS-CREATION-SPIRV-ENTRY";
            return CreationResult::failure(diagnostic);
        }
    }
    try {
        core::CpuMemoryQuotaScope ownerScope(ownerQuota);
        auto receipt = core::makeUnique<VulkanOriginalArtifactGraphicsCreation>(
            ConstructionKey{}, input, layout, authored, budget, nativeQuota, runtime);
        {
            core::CpuMemoryQuotaScope nativeScope(nativeQuota);
            const auto report =
                validateVulkanOriginalGraphicsDefinition(input, receipt->definition_);
            if (!report.success) {
                diagnostic = "RHI-SYNC-GRAPHICS-CREATION-DEFINITION";
                return CreationResult::failure(diagnostic);
            }
            auto token =
                core::makeShared<rhi::semantics::DirectObjectBudgetLease>(std::move(lease));
            std::array<core::pmr::Vector<std::uint32_t>, 2u> words{
                core::pmr::Vector<std::uint32_t>{&core::defaultCpuMemoryResource()},
                core::pmr::Vector<std::uint32_t>{&core::defaultCpuMemoryResource()}};
            for (std::size_t i = 0u; i < words.size(); ++i) {
                const auto& bytes = *target.sources[i];
                core::UnsignedElementSpan source(bytes.data(),
                    bytes.size(),
                    core::UnsignedElementSpan::Width::Uint32,
                    core::UnsignedElementSpan::ByteOrder::LittleEndian);
                words[i].resize(source.size());
                for (std::size_t j = 0u; j < words[i].size(); ++j)
                    source.read(j, words[i][j]);
            }
            auto native = allocator.createRenderPipelineFromBytes(receipt->definition_,
                words[0].data(),
                words[0].size(),
                words[1].data(),
                words[1].size());
            if (!native.success || !native.payload) {
                diagnostic = "RHI-SYNC-GRAPHICS-CREATION-NATIVE-FAILED";
                return CreationResult::failure(diagnostic);
            }
            native.payload->directObjectBudgetReleaseToken = std::move(token);
            receipt->payload_ = std::move(native.payload);
        }
        if ((diagnostic = receipt->validate()))
            return CreationResult::failure(diagnostic);
        return CreationResult::success(shareOriginal(std::move(receipt)));
    } catch (const std::bad_alloc&) {
        diagnostic = "RHI-SYNC-GRAPHICS-CREATION-ALLOCATION";
        return CreationResult::failure(diagnostic);
    }
}

const char* VulkanOriginalArtifactGraphicsCreation::validate() const noexcept
{
    if (const auto* id = Contract::validateBudget(budget_))
        return id;
    if (!originalMetadataQuota()
        || originalMetadataQuota()->limitBytes() != budget_.maxCpuOwnerBytes || !nativeQuota_
        || nativeQuota_->limitBytes() != budget_.maxCpuNativeBytes)
        return "RHI-SYNC-GRAPHICS-CREATION-QUOTA-LIMIT";
    if (const auto* id = rhi::OriginalGraphicsPipelineInput::validateOriginal(input_))
        return id;
    if (!layout_ || !layout_->sharedOwnerMatches(layout_))
        return "RHI-SYNC-GRAPHICS-CREATION-LAYOUT-OWNER";
    if (const auto* id = layout_->originalResourceRegistration().diagnostic())
        return id;
    if (!runtime_ || !runtime_->valid() || runtime_->syntheticRuntime() || !device_
        || runtime_->coreQueueCapabilityDiagnostic() || runtime_->logicalDevice() != device_
        || !payload_ || payload_->backendVulkanDeviceHandle() != device_
        || !payload_->backendVulkanRenderPipelineHandle()
        || !payload_->backendVulkanRenderPipelineLayoutHandle())
        return "RHI-SYNC-GRAPHICS-CREATION-NATIVE-IDENTITY";
    return definition_.layout == layout_.get() && definition_.shaderPackage == &input_->package()
        ? nullptr
        : "RHI-SYNC-GRAPHICS-CREATION-DEFINITION-IDENTITY";
}

bool VulkanOriginalArtifactGraphicsCreation::usesCpuQuotaDomain(
    const std::shared_ptr<core::CpuMemoryQuota>& quota) const noexcept
{
    for (const auto& domain : std::array{
             originalMetadataQuota(), nativeQuota_, input_->quota(), input_->artifact()->quota()})
        if (core::SharedOwnerProjection::overlapsOwner(quota, domain))
            return true;
    return false;
}

const char* VulkanOriginalGraphicsBindingInspection::inspect(Contract::Request request,
    const rhi::GpuDevice& device,
    const std::shared_ptr<const rhi::OriginalCommandResourceSources>& sources,
    std::size_t pipelineSourceIndex,
    std::uint32_t logicalSet,
    const rhi::OriginalCommandDescriptorSetElement& element,
    Observation& output) noexcept
{
    output = {};
    const auto decision = Contract::lowering(device.backend(), request);
    if (!decision.inspectionAvailable)
        return decision.diagnostic;
    return request.contractVersion == 2u ? inspectOriginal<true>(device,
                                               sources,
                                               pipelineSourceIndex,
                                               logicalSet,
                                               element,
                                               output,
                                               request.sampledColor)
                                         : inspectOriginal<false>(device,
                                               sources,
                                               pipelineSourceIndex,
                                               logicalSet,
                                               element,
                                               output,
                                               request.sampledColor);
}

template <bool compute>
const char* VulkanOriginalGraphicsBindingInspection::inspectOriginal(const rhi::GpuDevice& device,
    const std::shared_ptr<const rhi::OriginalCommandResourceSources>& sources,
    std::size_t pipelineSourceIndex,
    std::uint32_t logicalSet,
    const rhi::OriginalCommandDescriptorSetElement& element,
    Observation& output,
    rhi::semantics::OriginalOrdinarySampledColorContract::Intent sampledColor) noexcept
{
    std::shared_ptr<const Contract::PipelineSource<compute>> source;
    if (const auto* id =
            Contract::inspectPipeline<compute>(device, sources, pipelineSourceIndex, source))
        return id;
    const auto& pipeline = source->originalPipeline();
    const auto receipt = [&] {
        if constexpr (compute)
            return std::dynamic_pointer_cast<const VulkanOriginalArtifactComputeCreation>(
                pipeline->originalComputeCreation());
        else
            return std::dynamic_pointer_cast<const VulkanOriginalArtifactGraphicsCreation>(
                pipeline->originalGraphicsCreation());
    }();
    if (!receipt)
        return "RHI-GRAPHICS-BINDING-INSPECTION-ISSUER";
    if (const auto* id = receipt->validate())
        return id;
    const auto& runtime = receipt->runtime_;
    if (!runtime || !runtime->valid() || runtime->syntheticRuntime()
        || runtime->coreQueueCapabilityDiagnostic())
        return "RHI-GRAPHICS-BINDING-INSPECTION-RUNTIME";
    Contract::BindingInputs inputs;
    if (const auto* id =
            Contract::inspectBinding<compute>(device, sources, source, logicalSet, element, inputs))
        return id;
    const auto* binding = inputs.binding;
    const auto& owner = inputs.resource;
    const auto native = vulkanRhiNativePayload(*pipeline);
    if (!native || native->backendVulkanDeviceHandle() != runtime->logicalDevice()
        || !(compute ? native->backendVulkanComputePipelineHandle()
                     : native->backendVulkanRenderPipelineHandle())
        || !(compute ? native->backendVulkanComputePipelineLayoutHandle()
                     : native->backendVulkanRenderPipelineLayoutHandle()))
        return "RHI-GRAPHICS-BINDING-INSPECTION-NATIVE-PIPELINE";
    Observation observed;
    observed.device = runtime->logicalDevice();
    observed.pipeline = compute ? native->backendVulkanComputePipelineHandle()
                                : native->backendVulkanRenderPipelineHandle();
    observed.layout = compute ? native->backendVulkanComputePipelineLayoutHandle()
                              : native->backendVulkanRenderPipelineLayoutHandle();
    observed.set = logicalSet;
    observed.binding = binding->binding;
    const auto* id = std::visit(
        [&](const auto& resource) -> const char* {
            using T = std::remove_const_t<typename std::decay_t<decltype(resource)>::element_type>;
            const auto payload = vulkanRhiNativePayload(*resource->originalObject());
            if (!payload || payload->backendVulkanDeviceHandle() != observed.device)
                return "RHI-GRAPHICS-BINDING-INSPECTION-NATIVE-RESOURCE";
            if constexpr (std::is_same_v<T, rhi::OriginalCommandBufferLease>) {
                if (binding->type == rhi::DescriptorType::StorageBuffer
                    && resource->originalObject()->gpuWritesSealed())
                    return "RHI-BUFFER-GPU-WRITES-SEALED";
                rhi::DescriptorBufferBindingRangeContract::Resolved range;
                if (const auto* error = rhi::DescriptorBufferBindingRangeContract::resolve(
                        element.write.bufferBindingRange, resource->layout().sizeBytes, 0u, range))
                    return error;
                const auto& limits = runtime->descriptorIndexing().limits;
                const bool uniform = binding->type == rhi::DescriptorType::UniformBuffer;
                const auto alignment = uniform ? limits.minUniformBufferOffsetAlignment
                                               : limits.minStorageBufferOffsetAlignment;
                const auto maximum =
                    uniform ? limits.maxUniformBufferRange : limits.maxStorageBufferRange;
                if (!alignment || !maximum || !range.sizeBytes || range.offsetBytes % alignment
                    || range.sizeBytes > maximum || !payload->backendVulkanBufferHandle())
                    return "RHI-GRAPHICS-BINDING-INSPECTION-BUFFER-LIMITS";
                // The existing artifact loader owns these SPIR-V declaration
                // proofs. No WGSL minimum, guessed C++ size or reparsing is used.
                const auto entries = [&] {
                    const auto& artifact = receipt->originalInput()->artifact();
                    if constexpr (compute)
                        return std::array{
                            artifact, std::shared_ptr<const shader::SingleEntryShaderArtifact>{}};
                    else
                        return std::array{artifact->vertex(), artifact->fragment()};
                }();
                const auto stages = compute
                    ? std::array{rhi::ShaderStage::Compute, rhi::ShaderStage::None}
                    : std::array{rhi::ShaderStage::Vertex, rhi::ShaderStage::Fragment};
                Contract::BufferExtent extent;
                if (const auto* error = Contract::inspectBufferExtent(
                        entries, stages, logicalSet, *binding, range.sizeBytes, extent))
                    return error;
                const auto& first = extent.declaration;
                observed.runtimeElementCount = extent.runtimeElementCount;
                if (first.hasRuntimeArray) {
                    observed.runtimeStrideBytes = first.runtimeArrayStrideBytes;
                }
                observed.staticOccupiedBytes = first.staticOccupiedExtentBytes;
                observed.type =
                    uniform ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
                observed.buffer = VkDescriptorBufferInfo{
                    payload->backendVulkanBufferHandle(), range.offsetBytes, range.sizeBytes};
            } else if constexpr (std::is_same_v<T, rhi::OriginalCommandTextureViewSource>) {
                const auto& parent = resource->originalParentLease();
                if (sources->originalLeaseIndex(parent) == SIZE_MAX)
                    return "RHI-GRAPHICS-BINDING-INSPECTION-VIEW-PARENT-SOURCE";
                if (const auto* error =
                        device.validateOriginalResourceRegistration(*parent->originalObject()))
                    return error;
                const auto parentPayload = vulkanRhiNativePayload(*parent->originalObject());
                const auto* view = payload->backendVulkanOriginalTextureViewDesc();
                if (!parentPayload || !view
                    || !resource->originalViewLease()->layout().matches(*view)
                    || !core::SharedOwnerProjection::sameOwner(
                        parentPayload, payload->backendVulkanTextureViewParentPayload())
                    || parentPayload->backendVulkanDeviceHandle() != observed.device
                    || !payload->backendVulkanImageHandle()
                    || payload->backendVulkanImageHandle()
                        != parentPayload->backendVulkanImageHandle()
                    || payload->backendVulkanImageFormat() == VK_FORMAT_UNDEFINED
                    || view->dimension != rhi::TextureViewDimension::Texture2D
                    || (view->aspect != rhi::TextureAspect::Color
                        && view->aspect != rhi::TextureAspect::Depth))
                    return "RHI-GRAPHICS-BINDING-INSPECTION-VIEW-PARENT-IDENTITY";
                if (const auto* error = Contract::validateTexture(parent->originalObject()->desc(),
                        *view,
                        binding->depthTexture,
                        sampledColor))
                    return error;
                const auto vkGetPhysicalDeviceFormatProperties =
                    reinterpret_cast<PFN_vkGetPhysicalDeviceFormatProperties>(
                        runtime->getInstanceProcAddr("vkGetPhysicalDeviceFormatProperties"));
                if (!vkGetPhysicalDeviceFormatProperties)
                    return "RHI-VULKAN-FORMAT-QUERY-ENTRYPOINT-MISSING";
                VkFormatProperties properties{};
                vkGetPhysicalDeviceFormatProperties(
                    runtime->physicalDevice(), payload->backendVulkanImageFormat(), &properties);
                const auto required = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT
                    | (binding->sampledTextureFilterable
                            ? VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT
                            : 0u);
                if ((properties.optimalTilingFeatures & required) != required)
                    return "RHI-GRAPHICS-BINDING-INSPECTION-FORMAT-FEATURES";
                observed.type = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
                // Match ResourceState::ShaderRead in the ordinary barrier and
                // existing descriptor lowering, including sampled depth.
                observed.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
                observed.imageView.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
                observed.imageView.image = payload->backendVulkanImageHandle();
                observed.imageView.viewType = VK_IMAGE_VIEW_TYPE_2D;
                observed.imageView.format = payload->backendVulkanImageFormat();
                observed.imageView.components = {VK_COMPONENT_SWIZZLE_IDENTITY,
                    VK_COMPONENT_SWIZZLE_IDENTITY,
                    VK_COMPONENT_SWIZZLE_IDENTITY,
                    VK_COMPONENT_SWIZZLE_IDENTITY};
                observed.imageView.subresourceRange = VkImageSubresourceRange{
                    view->aspect == rhi::TextureAspect::Depth ? VK_IMAGE_ASPECT_DEPTH_BIT
                                                              : VK_IMAGE_ASPECT_COLOR_BIT,
                    view->baseMipLevel,
                    view->mipLevelCount,
                    view->baseArrayLayer,
                    view->arrayLayerCount};
            } else {
                if (!payload->backendVulkanSamplerHandle())
                    return "RHI-GRAPHICS-BINDING-INSPECTION-NATIVE-SAMPLER";
                observed.type = VK_DESCRIPTOR_TYPE_SAMPLER;
                observed.sampler = payload->backendVulkanSamplerHandle();
            }
            return nullptr;
        },
        *owner);
    if (id)
        return id;
    observed.available = true;
    output = observed;
    return nullptr;
}

} // namespace arp::rhi_vulkan
