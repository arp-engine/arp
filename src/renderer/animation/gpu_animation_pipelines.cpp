#include "renderer/animation/gpu_animation_pipelines.h"

#include "renderer/animation/gpu_animation_clip.h"
#include "renderer/animation/gpu_animation_surface.h"
#include "rhi/frontend/pipeline/pipeline_creation_validation.h"
#include "rhi/gpu_device.h"

namespace arp::renderer {
namespace {
using D = rhi::DescriptorType;

// Identity, direction and declaration size come from the actual single-entry
// binary. No renderer-authored replacement reflection grants admission.
constexpr std::array<D, 8> types{D::UniformBuffer,
    D::ReadOnlyStorageBuffer,
    D::ReadOnlyStorageBuffer,
    D::ReadOnlyStorageBuffer,
    D::ReadOnlyStorageBuffer,
    D::ReadOnlyStorageBuffer,
    D::StorageBuffer,
    D::StorageBuffer};
constexpr std::array<std::uint64_t, 8> strides{sizeof(GpuAnimationBatch),
    sizeof(GpuAnimationJoint),
    sizeof(GpuAnimationTracks),
    sizeof(GpuAnimationKey),
    sizeof(GpuAnimationJob),
    sizeof(GpuAnimationLocal),
    sizeof(GpuAnimationLocal),
    sizeof(GpuAnimationPalette)};
constexpr std::array<const char*, 2> entries{"sampleLocalMain", "buildPaletteMain"};
constexpr std::array<std::uint32_t, 2> masks{0x7fu, 0xd3u};

const char* validateKernel(
    const core::SharedPtr<const rhi::OriginalSingleEntryPipelineInput>& input,
    const char* name,
    core::ArrayView<D> bindingTypes,
    core::ArrayView<std::uint64_t> bindingStrides,
    std::uint32_t mask) noexcept
{
    if (const auto* id = rhi::OriginalSingleEntryPipelineInput::validateOriginal(input))
        return id;
    const auto& package = input->package();
    if (package.entrypoints.size() != 1 || package.reflection.pushConstantByteCount)
        return "RENDER-ANIMATION-PIPELINE-ENTRY";
    const auto& entry = package.entrypoints.front();
    if (entry.entryPoint != name || entry.stage != rhi::ShaderStage::Compute
        || entry.computeWorkgroupSizeX != 64 || entry.computeWorkgroupSizeY != 1
        || entry.computeWorkgroupSizeZ != 1)
        return "RENDER-ANIMATION-PIPELINE-ENTRY";
    std::uint32_t found = 0;
    for (const auto& binding : package.reflection.descriptorBindings) {
        if (binding.set != 0 || binding.binding >= bindingTypes.size() || binding.arrayCount != 1
            || binding.stages != rhi::ShaderStage::Compute
            || binding.type != bindingTypes[binding.binding] || binding.depthTexture)
            return "RENDER-ANIMATION-PIPELINE-BINDING";
        const auto bit = 1u << binding.binding;
        if (!(mask & bit) || (found & bit))
            return "RENDER-ANIMATION-PIPELINE-BINDING";
        found |= bit;
        shader::SpirvBufferDeclarationLayout layout;
        if (const auto* id = shader::SingleEntryShaderArtifact::originalBufferDeclarationLayout(
                input->artifact(), 0, binding.binding, layout))
            return id;
        if (layout.descriptorCount != 1)
            return "RENDER-ANIMATION-PIPELINE-STORAGE";
        if (binding.binding == 0) {
            if (layout.hasRuntimeArray || layout.staticOccupiedExtentBytes != bindingStrides[0])
                return "RENDER-ANIMATION-PIPELINE-STORAGE";
        } else if (!layout.hasRuntimeArray || layout.runtimeArrayOffsetBytes != 0
            || layout.runtimeArrayStrideBytes != bindingStrides[binding.binding]
            || layout.runtimeElementOccupiedExtentBytes != bindingStrides[binding.binding])
            return "RENDER-ANIMATION-PIPELINE-STORAGE";
    }
    return found == mask ? nullptr : "RENDER-ANIMATION-PIPELINE-BINDING";
}
} // namespace

const char* GpuAnimationPipelines::validateInputs(
    const std::array<core::SharedPtr<const rhi::OriginalSingleEntryPipelineInput>, 2>&
        inputs) noexcept
{
    for (std::size_t i = 0; i < inputs.size(); ++i)
        if (const auto* id = validateKernel(inputs[i], entries[i], types, strides, masks[i]))
            return id;
    if (inputs[0]->artifact()->module().reflection.sourceSha256
        != inputs[1]->artifact()->module().reflection.sourceSha256)
        return "RENDER-ANIMATION-PIPELINE-SOURCE-VERSION";
    return nullptr;
}

const char* GpuAnimationPipelines::validateSurfaceInput(
    const core::SharedPtr<const rhi::OriginalSingleEntryPipelineInput>& input) noexcept
{
    constexpr std::array<D, 6> surfaceTypes{D::UniformBuffer,
        D::ReadOnlyStorageBuffer,
        D::ReadOnlyStorageBuffer,
        D::ReadOnlyStorageBuffer,
        D::ReadOnlyStorageBuffer,
        D::StorageBuffer};
    constexpr std::array<std::uint64_t, 6> surfaceStrides{sizeof(GpuAnimationSurfaceBatch),
        sizeof(GpuAnimationSurfaceRecord),
        sizeof(GpuAnimationPalette),
        sizeof(std::uint32_t),
        sizeof(core::Mat4),
        16};
    return validateKernel(input, "writeSurfacePaletteMain", surfaceTypes, surfaceStrides, 0x3fu);
}

rhi::Status GpuAnimationPipelines::create(const GpuAnimationPipelineCreateContext& c)
try {
    if (created())
        return rhi::Status::failure("RENDER-ANIMATION-PIPELINE-ALREADY-CREATED");
    if (const auto* id = validateInputs(c.inputs))
        return rhi::Status::failure(id);
    if (c.surfaceInput)
        if (const auto* id = validateSurfaceInput(c.surfaceInput))
            return rhi::Status::failure(id);
    if (!c.maxCpuPreparationBytes || !c.preparationQuota
        || c.preparationQuota->limitBytes() != c.maxCpuPreparationBytes)
        return rhi::Status::failure("RENDER-ANIMATION-PIPELINE-PREPARATION-QUOTA");
    // The approved synchronous creation and accepted wrapper profiles are
    // explicit. An unimplemented expanded profile is never silently selected.
    if (c.creation.contractVersion != 1 || c.wrapper.contractVersion != 2)
        return rhi::Status::failure("RENDER-ANIMATION-PIPELINE-CREATION-PROFILE");
    if (const auto* id =
            rhi::OriginalSynchronousComputeCreationContract::validateBudget(c.creation))
        return rhi::Status::failure(id);
    if (const auto* id =
            rhi::OriginalAcceptedComputePipelineFactoryContract::validateBudget(c.wrapper))
        return rhi::Status::failure(id);
    core::CpuMemoryQuotaScope preparation(c.preparationQuota);
    std::array<core::SharedPtr<rhi::ComputePipeline>, 3> next;
    for (std::size_t i = 0; i < (c.surfaceInput ? 3u : 2u); ++i) {
        const auto& input = i < 2 ? c.inputs[i] : c.surfaceInput;
        const auto& quotas = i < 2 ? c.quotas[i] : c.surfaceQuotas;
        const auto* entry = i < 2 ? entries[i] : "writeSurfacePaletteMain";
        rhi::DescriptorLayoutDesc bindings;
        bindings.name = entry;
        for (const auto& reflected : input->package().reflection.descriptorBindings)
            bindings.bindings.push_back({reflected.binding, reflected.type, reflected.stages});
        rhi::PipelineLayoutDesc layoutDesc;
        layoutDesc.descriptorSets.push_back({0u, bindings.name});
        layoutDesc.descriptorLayouts.push_back(std::move(bindings));
        auto createdLayout = c.device.createOriginalPipelineLayout(layoutDesc);
        if (!createdLayout)
            return createdLayout.status();
        auto layout = core::shareUnique(std::move(createdLayout).takeValue());
        rhi::ComputePipelineDesc desc;
        desc.label = entry;
        desc.layout = layout.get();
        desc.shaderPackage = &input->package();
        desc.computeShader = input->package().entrypoints.front();
        auto result = rhi::OriginalRegisteredPipeline::createCompute(c.device,
            input,
            layout,
            desc,
            c.creation,
            c.wrapper,
            quotas.owner,
            quotas.native,
            quotas.wrapper);
        if (!result)
            return result.status();
        next[i] = std::move(result).takeValue();
    }
    pipelines_ = std::move(next);
    return rhi::Status::success();
} catch (const std::bad_alloc&) {
    return rhi::Status::failure("RENDER-ANIMATION-PIPELINE-ALLOCATION");
}
} // namespace arp::renderer
