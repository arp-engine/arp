#include "rhi/frontend/command/original_prepared_command_device.h"
#include "rhi/frontend/descriptor/descriptor_buffer_write_validation.h"
#include "rhi/frontend/memory/allocation_lifetime.h"
#include "rhi/frontend/pipeline/pipeline_creation_authority.h"
#include "rhi/frontend/pipeline/pipeline_creation_validation.h"
#include "rhi/frontend/pipeline/pipeline_graphics_input.h"
#include "rhi/frontend/pipeline/pipeline_single_entry_input.h"
#include "rhi/gpu_device.h"

namespace arp::rhi {

Result<std::shared_ptr<ComputePipeline>> OriginalRegisteredPipeline::createCompute(
    GpuDevice& device,
    const std::shared_ptr<const OriginalSingleEntryPipelineInput>& input,
    const std::shared_ptr<PipelineLayout>& layout,
    const ComputePipelineDesc& desc,
    const OriginalSynchronousComputeCreationBudget& creationBudget,
    const OriginalAcceptedPipelineFactoryBudget& wrapperBudget,
    const std::shared_ptr<core::CpuMemoryQuota>& ownerQuota,
    const std::shared_ptr<core::CpuMemoryQuota>& nativeQuota,
    const std::shared_ptr<core::CpuMemoryQuota>& wrapperQuota)
{
    const auto creation = device.createOriginalSynchronousComputeCreation(
        input, layout, desc, creationBudget, ownerQuota, nativeQuota);
    if (!creation)
        return Result<std::shared_ptr<ComputePipeline>>::failure(creation.status());
    return shareAcceptedOriginal(device.createOriginalArtifactComputePipeline(
        creation.value(), wrapperBudget, wrapperQuota));
}

Result<std::shared_ptr<RenderPipeline>> OriginalRegisteredPipeline::createGraphics(
    GpuDevice& device,
    const OriginalRenderPassPreparationRequest& request,
    const std::shared_ptr<const OriginalGraphicsPipelineInput>& input,
    const std::shared_ptr<PipelineLayout>& layout,
    const RenderPipelineDesc& desc,
    const OriginalSynchronousGraphicsCreationBudget& creationBudget,
    const OriginalAcceptedPipelineFactoryBudget& wrapperBudget,
    const std::shared_ptr<core::CpuMemoryQuota>& ownerQuota,
    const std::shared_ptr<core::CpuMemoryQuota>& nativeQuota,
    const std::shared_ptr<core::CpuMemoryQuota>& wrapperQuota)
{
    const char* diagnostic = nullptr;
    auto* extension = OriginalPreparedCommandDeviceExtension::query(device, request, diagnostic);
    if (!extension)
        return Result<std::shared_ptr<RenderPipeline>>::failure(diagnostic);
    const auto creation =
        extension->createGraphics(input, layout, desc, creationBudget, ownerQuota, nativeQuota);
    if (!creation)
        return Result<std::shared_ptr<RenderPipeline>>::failure(creation.status());
    return shareAcceptedOriginal(device.createOriginalArtifactGraphicsPipeline(
        creation.value(), wrapperBudget, wrapperQuota));
}

const char* OriginalRegisteredPipeline::independentAcceptedCpuQuotaDiagnostic(
    const std::shared_ptr<core::CpuMemoryQuota>& quota) const noexcept
{
    if (const auto* id = originalResourceRegistration().independentCpuQuotaDiagnostic(quota))
        return id;
    if (!originalWrapperQuota_ || originalWrapperQuota_->limitBytes() != originalWrapperCpuBytes_)
        return "RHI-ORIGINAL-PIPELINE-WRAPPER-QUOTA";
    if (core::SharedOwnerProjection::overlapsOwner(quota, originalWrapperQuota_)
        || (originalComputeCreation_ && originalComputeCreation_->usesCpuQuotaDomain(quota))
        || (originalGraphicsCreation_ && originalGraphicsCreation_->usesCpuQuotaDomain(quota)))
        return "RHI-ORIGINAL-PIPELINE-QUOTA-DOMAIN";
    return nullptr;
}

const char* OriginalRegisteredPipeline::originalArtifactComputeDiagnostic() const noexcept
{
    if (const auto* id = originalFullDefinitionDiagnostic())
        return id;
    if (const auto* id =
            OriginalComputePipelineCreation::validateOriginal(originalComputeCreation_))
        return id;
    if (const auto* id = acceptedWrapperSealDiagnostic(originalComputeCreation_))
        return id;
    if (originalComputeCreation_->originalLayout() != originalLayoutOwner_)
        return "RHI-ORIGINAL-COMPUTE-CREATION-LAYOUT";
    return nullptr;
}

const char* OriginalRegisteredPipeline::originalArtifactGraphicsDiagnostic() const noexcept
{
    if (const auto* id = originalFullDefinitionDiagnostic())
        return id;
    if (const auto* id =
            OriginalGraphicsPipelineCreation::validateOriginal(originalGraphicsCreation_))
        return id;
    if (const auto* id = acceptedWrapperSealDiagnostic(originalGraphicsCreation_))
        return id;
    if (originalGraphicsCreation_->originalLayout() != originalLayoutOwner_)
        return "RHI-ORIGINAL-GRAPHICS-CREATION-LAYOUT";
    return nullptr;
}

const char* OriginalRegisteredPipeline::originalFullDefinitionDiagnostic() const noexcept
{
    if (const auto* id = originalResourceRegistration().diagnostic())
        return id;
    if (!originalLayoutOwner_ || !originalLayoutOwner_->sharedOwnerMatches(originalLayoutOwner_))
        return "RHI-ORIGINAL-PIPELINE-LAYOUT-OWNER";
    if (!originalResourceRegistration().matchesParent(
            originalLayoutOwner_->originalResourceRegistration()))
        return "RHI-ORIGINAL-PIPELINE-DEFINITION-PARENT";
    const auto kind = originalRegisteredKind();
    const auto* render = originalRenderPipelineDefinition();
    const auto* compute = originalComputePipelineDefinition();
    if ((kind == OriginalRegisteredResourceKind::GraphicsPipeline && (!render || compute))
        || (kind == OriginalRegisteredResourceKind::ComputePipeline && (!compute || render)))
        return "RHI-ORIGINAL-PIPELINE-FULL-DEFINITION-MISSING";
    if (!originalPackageOwner_
        || (render
            && (render->layout != originalLayoutOwner_.get()
                || render->shaderPackage != originalPackageOwner_.get()))
        || (compute
            && (compute->layout != originalLayoutOwner_.get()
                || compute->shaderPackage != originalPackageOwner_.get())))
        return "RHI-ORIGINAL-PIPELINE-DEFINITION-RELATIONSHIP";
    return nullptr;
}

const char* OriginalRegisteredPipeline::acceptedWrapperSealDiagnostic(
    const std::shared_ptr<const OriginalComputePipelineCreation>& creation) const noexcept
{
    return creation
            && core::SharedOwnerProjection::sameOwner(
                acceptedComputeWrapperCreation_.lock(), creation)
        ? nullptr
        : "RHI-ACCEPTED-COMPUTE-FACTORY-WRAPPER-SEAL";
}

const char* OriginalRegisteredPipeline::acceptedWrapperSealDiagnostic(
    const std::shared_ptr<const OriginalGraphicsPipelineCreation>& creation) const noexcept
{
    return creation
            && core::SharedOwnerProjection::sameOwner(
                acceptedGraphicsWrapperCreation_.lock(), creation)
        ? nullptr
        : "RHI-ACCEPTED-GRAPHICS-FACTORY-WRAPPER-SEAL";
}

const char* OriginalRegisteredPipeline::originalDescriptorBufferBindingDiagnostic(
    const OriginalDescriptorBufferBindingRequest& request,
    DescriptorType type,
    std::uint64_t bufferBytes,
    std::uint32_t dynamicOffset) const noexcept
{
    if (const auto* id = OriginalDescriptorBufferBindingContract::validateRequest(request))
        return id;
    const auto kind = originalRegisteredKind();
    if (kind == OriginalRegisteredResourceKind::ComputePipeline) {
        if (const auto* id = originalArtifactComputeDiagnostic())
            return id;
    } else if (kind == OriginalRegisteredResourceKind::GraphicsPipeline) {
        if (const auto* id = originalArtifactGraphicsDiagnostic())
            return id;
    } else
        return "RHI-ORIGINAL-DESCRIPTOR-BUFFER-PIPELINE-KIND";
    return OriginalDescriptorBufferBindingContract::validateBinding(
        type, bufferBytes, dynamicOffset, originalDescriptorBufferLimits_);
}

const char* OriginalSynchronousComputeCreationContract::validateProfile(
    const ComputePipelineDesc& d) noexcept
{
    if (!d.layout || !d.shaderPackage)
        return "RHI-SYNC-COMPUTE-CREATION-INPUT";
    const auto& layout = d.layout->desc();
    if (d.shaderPackage->entrypoints.size() != 1u || d.computeShader.stage != ShaderStage::Compute
        || !layout.descriptorTables.empty() || !layout.pushConstantRanges.empty()
        || layout.descriptorSets.size() != 1u || layout.descriptorSets.front().set != 0u
        || layout.descriptorLayouts.size() != 1u)
        return "RHI-SYNC-COMPUTE-CREATION-PROFILE";
    for (const auto& binding : layout.descriptorLayouts.front().bindings)
        if (binding.stages != ShaderStage::Compute || binding.arrayCount != 1u
            || binding.dynamicOffset || binding.tableBacked
            || (binding.type != DescriptorType::UniformBuffer
                && binding.type != DescriptorType::ReadOnlyStorageBuffer
                && binding.type != DescriptorType::StorageBuffer
                && binding.type != DescriptorType::SampledTexture))
            return "RHI-SYNC-COMPUTE-CREATION-PROFILE";
    return nullptr;
}

const char* OriginalSynchronousGraphicsCreationContract::validateProfile(
    const RenderPipelineDesc& d) noexcept
{
    if (!d.layout || !d.shaderPackage)
        return "RHI-SYNC-GRAPHICS-CREATION-INPUT";
    if (!d.layout->desc().descriptorTables.empty() || d.renderPassCompatibility.enabled()
        || d.subpassIndex || d.topology == PrimitiveTopology::PatchList || d.patchControlPointCount
        || !d.tessellationControlShader.entryPoint.empty()
        || !d.tessellationEvaluationShader.entryPoint.empty() || !d.vertexBuffers.empty()
        || d.colorTargets.size() != 1u || d.multisample.sampleCount != 1u
        || d.depthStencil.depthBiasClamp != 0.0f)
        return "RHI-SYNC-GRAPHICS-CREATION-PROFILE";
    for (const auto& layout : d.layout->desc().descriptorLayouts)
        for (const auto& binding : layout.bindings)
            if (binding.type != DescriptorType::SampledTexture
                && binding.type != DescriptorType::Sampler
                && binding.type != DescriptorType::UniformBuffer
                && binding.type != DescriptorType::ReadOnlyStorageBuffer)
                return "RHI-SYNC-GRAPHICS-CREATION-PROFILE";
    return nullptr;
}

} // namespace arp::rhi
