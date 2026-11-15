#include "rhi/backends/vulkan/vulkan_backend_objects.h"
#include "rhi/backends/vulkan/vulkan_native_resources.h"
#include "rhi/backends/vulkan/vulkan_original_compute_pipeline.h"
#include "rhi/backends/vulkan/vulkan_original_graphics_pipeline.h"
#include "rhi/frontend/bindless/bindless_shader_package.h"
#include "rhi/frontend/bindless/bindless_snapshot.h"
#include "rhi/frontend/command/command_draw_validation.h"
#include "rhi/frontend/descriptor/descriptor_buffer_write_validation.h"
#include "rhi/frontend/diagnostics/telemetry_direct_objects.h"
#include "rhi/frontend/pipeline/pipeline_creation_authority.h"
#include "rhi/frontend/pipeline/pipeline_creation_validation.h"
#include "rhi/frontend/pipeline/pipeline_definition_identity.h"
#include "rhi/frontend/pipeline/pipeline_graphics_input.h"
#include "rhi/frontend/pipeline/pipeline_issuers.h"
#include "rhi/frontend/pipeline/pipeline_push_constant_abi_identity.h"
#include "rhi/frontend/pipeline/pipeline_shader_interface_validation.h"
#include "rhi/frontend/pipeline/pipeline_single_entry_input.h"
#include "rhi/frontend/pipeline/pipeline_state_copy.h"
#include "rhi/frontend/pipeline/pipeline_validation_report_builder.h"
#include "rhi/gpu_bindless.h"
#include "rhi/semantics/bindless_original_preparation_lowering.h"
#include "rhi/semantics/subpass_input_lowering.h"
#include "shader/generated_shader_artifact_set.h"
#include "shader/shader_pipeline_reflection_validator.h"
#include "shader/shader_reflection_cache.h"

#include <algorithm>
#include <memory>
#include <utility>

namespace arp::rhi_vulkan {

namespace {

std::uint32_t descriptorBindingCount(const rhi::PipelineLayoutDesc& desc)
{
    std::uint32_t count = 0;
    for (const auto& layout : desc.descriptorLayouts) {
        count += static_cast<std::uint32_t>(layout.bindings.size());
    }
    return count;
}

std::uint32_t countPushConstantBytes(const rhi::PipelineLayoutDesc& desc)
{
    std::uint32_t total = 0;
    for (const auto& range : desc.pushConstantRanges) {
        total += range.sizeBytes;
    }
    return total;
}

rhi::ValidationResult validateVulkanReflectionArtifact(const rhi::ShaderPackageDesc& package)
{
    const auto input = rhi::validateGeneratedShaderPackageInput(package);
    if (!input.success)
        return input;
    const auto& cachedReflection = package.generatedArtifactSet->module().reflection;
    const auto& packageReflection = package.reflection;
    for (const auto& entrypoint : package.entrypoints) {
        const auto found = std::find_if(cachedReflection.entryPoints.begin(),
            cachedReflection.entryPoints.end(),
            [&](const auto& candidate) {
                return candidate.name == entrypoint.entryPoint
                    && rhi::shaderStageFromCompilerStage(candidate.stage) == entrypoint.stage;
            });
        if (found == cachedReflection.entryPoints.end()) {
            return {false, "Vulkan RHI reflection artifact is missing a package entrypoint"};
        }
    }
    if (cachedReflection.pushConstantSizeBytes != packageReflection.pushConstantByteCount) {
        return {false, "Vulkan RHI reflection push-constant size disagrees with package metadata"};
    }
    if (cachedReflection.pushConstantContractVersion
        != packageReflection.pushConstantContractVersion) {
        return {
            false, "Vulkan RHI reflection push-constant contract disagrees with package metadata"};
    }
    if (cachedReflection.pushConstantStages != packageReflection.pushConstantStages) {
        return {false, "Vulkan RHI reflection push-constant stages disagree with package metadata"};
    }
    if (!rhi::ShaderPushConstantAbiIdentity::matchesMembers(
            cachedReflection.pushConstantMembers, packageReflection.pushConstantMembers)) {
        return {
            false, "Vulkan RHI reflection push-constant members disagree with package metadata"};
    }
    if (cachedReflection.bindings.size() != packageReflection.descriptorBindings.size()) {
        auto diagnostics = std::pmr::string(
            "Vulkan RHI reflection descriptor count disagrees with package metadata: artifact=");
        diagnostics += std::to_string(cachedReflection.bindings.size());
        diagnostics += " package=";
        diagnostics += std::to_string(packageReflection.descriptorBindings.size());
        return {false, std::move(diagnostics)};
    }
    for (const auto& cachedBinding : cachedReflection.bindings) {
        const auto found = std::find_if(packageReflection.descriptorBindings.begin(),
            packageReflection.descriptorBindings.end(),
            [&](const auto& candidate) {
                return candidate.set == cachedBinding.set
                    && candidate.binding == cachedBinding.binding;
            });
        if (found == packageReflection.descriptorBindings.end()
            || rhi::descriptorTypeFromShaderBinding(cachedBinding.type) != found->type
            || cachedBinding.arrayCount != found->arrayCount
            || cachedBinding.stageMask != static_cast<std::uint32_t>(found->stages)
            || cachedBinding.subpassAttachmentIndex != found->subpassAttachmentIndex
            || cachedBinding.depthTexture != found->depthTexture) {
            return {
                false, "Vulkan RHI reflection artifact disagrees with logical descriptor metadata"};
        }
    }
    return {true, {}};
}

class VulkanRhiPipelineLayout final : public rhi::PipelineLayout {
public:
    explicit VulkanRhiPipelineLayout(
        rhi::PipelineLayoutDesc desc, rhi::semantics::DirectObjectBudgetLease budgetLease)
        : desc_(std::move(desc)), pushConstantBytes_(countPushConstantBytes(desc_)),
          budgetLease_(std::move(budgetLease))
    {}

    const rhi::PipelineLayoutDesc& desc() const override { return desc_; }

    std::uint32_t descriptorSetCount() const override
    {
        return static_cast<std::uint32_t>(desc_.descriptorSets.size());
    }

    std::uint32_t descriptorTableCount() const override
    {
        return static_cast<std::uint32_t>(desc_.descriptorTables.size());
    }

    std::uint32_t pushConstantByteCount() const override { return pushConstantBytes_; }

    bool backendFallbacksHiddenFromUpperLayer() const override { return true; }

    bool nativeHandleExposedToUpperLayer() const override { return false; }

private:
    rhi::PipelineLayoutDesc desc_;
    std::uint32_t pushConstantBytes_ = 0;
    rhi::semantics::DirectObjectBudgetLease budgetLease_;
};

rhi::PipelineValidationReport basePipelineReport(const rhi::PipelineLayout* layout,
    const rhi::ShaderPackageDesc* shaderPackage,
    bool authorizedBindless = false,
    const std::shared_ptr<const rhi::OriginalGraphicsPipelineInput>& original = {},
    const std::shared_ptr<const rhi::OriginalSingleEntryPipelineInput>& computeOriginal = {})
{
    rhi::PipelineValidationReport report;
    report.backend = rhi::Backend::Vulkan;
    report.backendFallbacksHiddenFromUpperLayer = true;
    report.nativeHandleExposedToUpperLayer = false;
    if (!layout) {
        report.diagnostics = "Vulkan RHI pipeline requires a pipeline layout";
        return report;
    }
    if (!shaderPackage) {
        report.diagnostics = "Vulkan RHI pipeline requires a Slang shader package";
        return report;
    }

    report.descriptorLayoutCount =
        static_cast<std::uint32_t>(layout->desc().descriptorLayouts.size());
    report.descriptorSetCount = layout->descriptorSetCount();
    report.descriptorTableCount = layout->descriptorTableCount();
    report.pushConstantBytes = layout->pushConstantByteCount();
    report.entrypointCount = static_cast<std::uint32_t>(shaderPackage->entrypoints.size());
    report.descriptorBindingCount = descriptorBindingCount(layout->desc());

    if (original) {
        if (const auto* id =
                rhi::OriginalGraphicsPipelineInput::packageDiagnostic(original, *shaderPackage)) {
            report.diagnostics = id;
            return report;
        }
    }
    if (computeOriginal) {
        if (const auto* id = rhi::OriginalSingleEntryPipelineInput::packageDiagnostic(
                computeOriginal, *shaderPackage)) {
            report.diagnostics = id;
            return report;
        }
    }
    const auto shaderValidation = authorizedBindless
        ? rhi::validateAuthorizedBindlessShaderPackage(*shaderPackage)
        : rhi::validateShaderPackage(*shaderPackage);
    if (!shaderValidation.success) {
        report.diagnostics = shaderValidation.diagnostics;
        return report;
    }
    report.shaderPackageValidated = true;

    if (!authorizedBindless && !original && !computeOriginal) {
        const auto artifactValidation = validateVulkanReflectionArtifact(*shaderPackage);
        if (!artifactValidation.success) {
            report.diagnostics = artifactValidation.diagnostics;
            return report;
        }
    }

    const auto reflectionValidation = rhi::validatePipelineLayoutAgainstShaderReflection(
        layout->desc(), shaderPackage->reflection);
    if (!reflectionValidation.success) {
        report.diagnostics = reflectionValidation.diagnostics;
        return report;
    }
    report.reflectionMatched = true;
    return report;
}

class VulkanRhiRenderPipeline final : public rhi::RenderPipeline {
public:
    VulkanRhiRenderPipeline(const rhi::PipelineLayout* layout,
        rhi::ShaderReflectionDesc reflection,
        rhi::PipelineValidationReport report,
        std::shared_ptr<VulkanRhiNativeResourcePayload> nativePayload,
        std::shared_ptr<const rhi::BindlessAuthorization> authorization,
        arp::core::UniquePtr<rhi::PipelineLayout> ownedLayout,
        rhi::ShaderStage activeStages,
        rhi::PrimitiveTopology topology,
        rhi::OriginalBindlessGraphicsPassContract::PipelineState passState,
        const rhi::RenderPipelineDesc& definition,
        rhi::BindlessGraphicsPipelineEntries entries)
        : rhi::RenderPipeline(ownedLayout ? ownedLayout.get() : layout, &reflection),
          ownedLayout_(std::move(ownedLayout)), layout_(ownedLayout_ ? ownedLayout_.get() : layout),
          reflection_(std::move(reflection)), report_(std::move(report)),
          nativePayload_(std::move(nativePayload)), authorization_(std::move(authorization)),
          activeStages_(activeStages), topology_(topology), passState_(passState),
          vertexBuffers_(core::makeShared<const core::pmr::Vector<rhi::VertexBufferLayoutDesc>>(
              rhi::RenderPipelineStateCopy::copyVertexBuffers(definition.vertexBuffers))),
          vertexInput_(core::makeShared<rhi::VertexInputConsumptionContract>(*vertexBuffers_)),
          compatibility_(
              rhi::RenderPipelineStateCopy::copyCompatibility(definition.renderPassCompatibility)),
          subpassIndex_(definition.subpassIndex), graphicsEntries_(entries),
          generatedArtifactSet_(
              definition.shaderPackage ? definition.shaderPackage->generatedArtifactSet : nullptr)
    {}

    const rhi::PipelineLayout* layout() const override { return layout_; }

    rhi::ShaderStage bindlessShaderStages() const noexcept override { return activeStages_; }

    const rhi::BindlessPackageModule* bindlessShaderModule(
        rhi::ShaderStage stage, std::uint32_t version) const noexcept override
    {
        return authorization_ ? graphicsEntries_.module(stage, version) : nullptr;
    }

    const char* bindlessOrdinaryBufferRequirement(rhi::ShaderStage stage,
        std::uint32_t set,
        std::uint32_t binding,
        rhi::ShaderBufferMemoryRequirement& output,
        std::uint32_t version) const noexcept override
    {
        output = {};
        if ((version != 1u && version != 2u) || !authorization_)
            return "RHI-BINDLESS-ORDINARY-RANGE-VERSION";
        return graphicsEntries_.bufferRequirement(stage, set, binding, false, output, version);
    }

    const char* bindlessOrdinaryBufferMemberMemory(rhi::ShaderStage stage,
        std::uint32_t set,
        std::uint32_t binding,
        rhi::ShaderBufferMemberMemory& output,
        std::uint32_t version) const noexcept override
    {
        output = {};
        if (!authorization_
            || authorization_->package().artifact().execution != rhi::BindlessExecution::Native
            || !nativePayload_
            || nativePayload_->backendVulkanRenderPipelineHandle() == VK_NULL_HANDLE)
            return "RHI-VULKAN-MEMBER-MEMORY-ORIGINAL-PIPELINE";
        return graphicsEntries_.bufferMemberMemory(stage, set, binding, true, output, version);
    }

    rhi::PrimitiveTopology primitiveTopology() const override { return topology_; }

    const core::pmr::Vector<rhi::VertexBufferLayoutDesc>* bindlessVertexBuffers(
        std::uint32_t version) const noexcept override
    {
        return version == 1u && authorization_ ? vertexBuffers_.get() : nullptr;
    }

    const auto& vertexBuffers() const noexcept { return vertexBuffers_; }

    const auto& vertexInput() const noexcept { return vertexInput_; }

    const rhi::PipelineValidationReport& validationReport() const override { return report_; }

    const rhi::ShaderReflectionDesc& shaderReflection() const override { return reflection_; }

    rhi::ShaderSourceLanguage shaderSourceLanguage() const override
    {
        return rhi::ShaderSourceLanguage::Slang;
    }

    bool backendFallbacksHiddenFromUpperLayer() const override { return true; }

    bool nativeHandleExposedToUpperLayer() const override { return false; }

    std::shared_ptr<const rhi::BindlessAuthorization>
    bindlessAuthorization() const noexcept override
    {
        return authorization_;
    }

    std::shared_ptr<VulkanRhiNativeResourcePayload> nativePayload() const { return nativePayload_; }

    const auto* originalBindlessPassState() const noexcept
    {
        return authorization_ ? &passState_ : nullptr;
    }

    const char* passCompatibilityDiagnostic(
        const rhi::RenderPassDesc& pass, std::uint32_t subpassIndex) const noexcept
    {
        if (subpassIndex != subpassIndex_)
            return "RHI-VULKAN-PIPELINE-SUBPASS-INDEX-MISMATCH";
        // This recorder's existing VkAttachmentDescription lowering is sample1.
        // Pipeline creation alone does not authorize a different pass lowering.
        if (report_.sampleCount != 1u)
            return "RHI-VULKAN-PIPELINE-RENDER-PASS-ATTACHMENT-MISMATCH";
        using Issue = rhi::semantics::RenderPassCompatibilityIssue;
        switch (rhi::semantics::renderPassCompatibilityIssue(
            compatibility_, report_.colorFormats, report_.depthStencilFormat, pass)) {
        case Issue::None:
            return nullptr;
        case Issue::Attachment:
            return "RHI-VULKAN-PIPELINE-RENDER-PASS-ATTACHMENT-MISMATCH";
        case Issue::ColorFormat:
            return "RHI-VULKAN-PIPELINE-RENDER-PASS-COLOR-FORMAT-MISMATCH";
        case Issue::SubpassGraph:
            return "RHI-VULKAN-PIPELINE-SUBPASS-COMPATIBILITY-MISMATCH";
        }
        return "RHI-VULKAN-PIPELINE-SUBPASS-COMPATIBILITY-MISMATCH";
    }

private:
    arp::core::UniquePtr<rhi::PipelineLayout> ownedLayout_;
    const rhi::PipelineLayout* layout_ = nullptr;
    rhi::ShaderReflectionDesc reflection_;
    rhi::PipelineValidationReport report_;
    core::SharedPtr<const shader::GeneratedShaderArtifactSet> generatedArtifactSet_;
    std::shared_ptr<VulkanRhiNativeResourcePayload> nativePayload_;
    std::shared_ptr<const rhi::BindlessAuthorization> authorization_;
    rhi::ShaderStage activeStages_;
    rhi::PrimitiveTopology topology_;
    const rhi::OriginalBindlessGraphicsPassContract::PipelineState passState_;
    const std::shared_ptr<const core::pmr::Vector<rhi::VertexBufferLayoutDesc>> vertexBuffers_;
    const std::shared_ptr<const rhi::VertexInputConsumptionContract> vertexInput_;
    const rhi::RenderPassCompatibilityDesc compatibility_;
    const std::uint32_t subpassIndex_;
    const rhi::BindlessGraphicsPipelineEntries graphicsEntries_;
};

class VulkanRhiComputePipeline final : public rhi::ComputePipeline {
public:
    VulkanRhiComputePipeline(const rhi::PipelineLayout* layout,
        rhi::ShaderReflectionDesc reflection,
        rhi::PipelineValidationReport report,
        std::shared_ptr<VulkanRhiNativeResourcePayload> nativePayload,
        std::shared_ptr<const rhi::BindlessAuthorization> authorization,
        arp::core::UniquePtr<rhi::PipelineLayout> ownedLayout,
        core::SharedPtr<const shader::GeneratedShaderArtifactSet> generatedArtifactSet = {})
        : rhi::ComputePipeline(ownedLayout ? ownedLayout.get() : layout, &reflection),
          ownedLayout_(std::move(ownedLayout)), layout_(ownedLayout_ ? ownedLayout_.get() : layout),
          reflection_(std::move(reflection)), report_(std::move(report)),
          generatedArtifactSet_(std::move(generatedArtifactSet)),
          nativePayload_(std::move(nativePayload)), authorization_(std::move(authorization))
    {}

    const rhi::PipelineLayout* layout() const override { return layout_; }

    const rhi::PipelineValidationReport& validationReport() const override { return report_; }

    const rhi::ShaderReflectionDesc& shaderReflection() const override { return reflection_; }

    rhi::ShaderSourceLanguage shaderSourceLanguage() const override
    {
        return rhi::ShaderSourceLanguage::Slang;
    }

    bool backendFallbacksHiddenFromUpperLayer() const override { return true; }

    bool nativeHandleExposedToUpperLayer() const override { return false; }

    std::shared_ptr<const rhi::BindlessAuthorization>
    bindlessAuthorization() const noexcept override
    {
        return authorization_;
    }

    std::shared_ptr<VulkanRhiNativeResourcePayload> nativePayload() const { return nativePayload_; }

private:
    arp::core::UniquePtr<rhi::PipelineLayout> ownedLayout_;
    const rhi::PipelineLayout* layout_ = nullptr;
    rhi::ShaderReflectionDesc reflection_;
    rhi::PipelineValidationReport report_;
    core::SharedPtr<const shader::GeneratedShaderArtifactSet> generatedArtifactSet_;
    std::shared_ptr<VulkanRhiNativeResourcePayload> nativePayload_;
    std::shared_ptr<const rhi::BindlessAuthorization> authorization_;
};

} // namespace

arp::core::UniquePtr<rhi::PipelineLayout> createVulkanRhiPipelineLayout(
    const rhi::PipelineLayoutDesc& desc, rhi::semantics::DirectObjectBudgetLease budgetLease)
{
    if (!rhi::validatePipelineLayout(desc).success) {
        return nullptr;
    }
    return arp::core::makeUnique<VulkanRhiPipelineLayout>(
        arp::rhi::PipelineLayoutStateCopy::copy(desc), std::move(budgetLease));
}

rhi::PipelineValidationReport validateVulkanRhiRenderPipeline(const rhi::RenderPipelineDesc& desc)
{
    auto report = basePipelineReport(desc.layout, desc.shaderPackage);
    if (desc.topology == rhi::PrimitiveTopology::PatchList) {
        report.diagnostics = "RHI-VULKAN-PATCH-LIST-TESSELLATION-ABI-NOT-LOWERED";
        return report;
    }
    const auto stateValidation = rhi::validateRenderPipelineState(desc);
    rhi::PipelineValidationReportBuilder::validatedGraphicsState(report, stateValidation);
    if (!report.diagnostics.empty()) {
        return report;
    }
    if (!stateValidation.success) {
        report.diagnostics = stateValidation.diagnostics;
        return report;
    }
    report.success = true;
    return report;
}

rhi::PipelineValidationReport validateVulkanOriginalGraphicsDefinition(
    const std::shared_ptr<const rhi::OriginalGraphicsPipelineInput>& input,
    const rhi::RenderPipelineDesc& desc)
{
    rhi::PipelineValidationReport failed;
    failed.backend = rhi::Backend::Vulkan;
    if (const auto* id = rhi::OriginalGraphicsPipelineInput::validateOriginal(input)) {
        failed.diagnostics = id;
        return failed;
    }
    if (const auto* id = rhi::OriginalSynchronousGraphicsCreationContract::validateProfile(desc)) {
        failed.diagnostics = id;
        return failed;
    }
    using Declaration = rhi::PipelineShaderDeclarationContract;
    if (const auto* id = Declaration::validateOriginal(input,
            desc.layout->desc(),
            *desc.shaderPackage,
            2u,
            Declaration::Kind::GraphicsPipeline,
            [&](std::size_t index) -> const rhi::ShaderEntrypoint& {
                return index ? desc.fragmentShader : desc.vertexShader;
            })) {
        failed.diagnostics = id;
        return failed;
    }
    auto report = basePipelineReport(desc.layout, desc.shaderPackage, false, input);
    const auto state = rhi::validateRenderPipelineState(desc);
    rhi::PipelineValidationReportBuilder::validatedGraphicsState(report, state);
    if (!report.diagnostics.empty())
        return report;
    if (!state.success) {
        report.diagnostics = state.diagnostics;
        return report;
    }
    report.success = true;
    return report;
}

core::UniquePtr<rhi::RenderPipeline> VulkanAcceptedOriginalGraphicsPipelineFactory::create(
    const rhi::RenderPipelineDesc& desc,
    const std::shared_ptr<const rhi::OriginalGraphicsPipelineCreation>& creation,
    const std::shared_ptr<core::CpuMemoryQuota>& wrapperQuota,
    const VulkanRhiRuntime* runtime,
    const char*& diagnostic)
{
    diagnostic = rhi::OriginalGraphicsPipelineCreation::validateOriginal(creation);
    if (diagnostic)
        return {};
    const auto* receipt =
        dynamic_cast<const VulkanOriginalArtifactGraphicsCreation*>(creation.get());
    if (!receipt || !runtime || receipt->runtime_.get() != runtime) {
        diagnostic = "RHI-ACCEPTED-GRAPHICS-FACTORY-NATIVE-DEVICE";
        return {};
    }
    if (!rhi::PipelineDefinitionIdentity::matches(desc, receipt->definition())) {
        diagnostic = "RHI-ACCEPTED-GRAPHICS-FACTORY-DEFINITION";
        return {};
    }
    if (!wrapperQuota || receipt->usesCpuQuotaDomain(wrapperQuota)) {
        diagnostic = "RHI-ACCEPTED-GRAPHICS-FACTORY-QUOTA-DOMAIN";
        return {};
    }
    core::CpuMemoryQuotaScope scope(wrapperQuota);
    auto report = validateVulkanOriginalGraphicsDefinition(receipt->originalInput(), desc);
    if (!report.success) {
        diagnostic = "RHI-ACCEPTED-GRAPHICS-FACTORY-INTERFACE";
        return {};
    }
    auto wrapper = core::makeUnique<VulkanRhiRenderPipeline>(desc.layout,
        rhi::ShaderReflectionStateCopy::copy(desc.shaderPackage->reflection),
        std::move(report),
        receipt->payload_,
        nullptr,
        nullptr,
        rhi::ShaderStage::None,
        desc.topology,
        rhi::OriginalBindlessGraphicsPassContract::capturePipeline(desc),
        desc,
        rhi::BindlessGraphicsPipelineEntries{});
    const auto& limits = runtime->nativeLimits();
    if (limits.minUniformBufferOffsetAlignment > UINT32_MAX
        || limits.minStorageBufferOffsetAlignment > UINT32_MAX) {
        diagnostic = "RHI-ACCEPTED-GRAPHICS-FACTORY-DESCRIPTOR-LIMITS";
        return {};
    }
    const rhi::OriginalDescriptorBufferBindingContract::Limits descriptorLimits{1u,
        static_cast<std::uint32_t>(limits.minUniformBufferOffsetAlignment),
        static_cast<std::uint32_t>(limits.minStorageBufferOffsetAlignment),
        limits.maxUniformBufferRange,
        limits.maxStorageBufferRange};
    if ((diagnostic =
                rhi::OriginalDescriptorBufferBindingContract::validateLimits(descriptorLimits)))
        return {};
    if ((diagnostic = rhi::PipelinePublicationIssuer::seal(*wrapper, creation, descriptorLimits)))
        return {};
    return wrapper;
}

rhi::PipelineValidationReport validateVulkanOriginalComputeDefinition(
    const std::shared_ptr<const rhi::OriginalSingleEntryPipelineInput>& input,
    const rhi::ComputePipelineDesc& desc)
{
    rhi::PipelineValidationReport failed;
    failed.backend = rhi::Backend::Vulkan;
    if (const auto* id = rhi::OriginalSingleEntryPipelineInput::validateOriginal(input)) {
        failed.diagnostics = id;
        return failed;
    }
    if (const auto* id = rhi::OriginalSynchronousComputeCreationContract::validateProfile(desc)) {
        failed.diagnostics = id;
        return failed;
    }
    using Declaration = rhi::PipelineShaderDeclarationContract;
    if (const auto* id = Declaration::validateOriginal(input,
            desc.layout->desc(),
            *desc.shaderPackage,
            1u,
            Declaration::Kind::ComputePipeline,
            [&](std::size_t) -> const rhi::ShaderEntrypoint& {
                return desc.computeShader;
            })) {
        failed.diagnostics = id;
        return failed;
    }
    auto report = basePipelineReport(desc.layout, desc.shaderPackage, false, {}, input);
    if (!report.diagnostics.empty())
        return report;
    report.pipelineCacheKey = rhi::stableShaderPackageHash(*desc.shaderPackage);
    report.pipelineCacheKeyStable = report.pipelineCacheKey != 0u;
    report.selectedComputeWorkgroupSizeX = desc.computeShader.computeWorkgroupSizeX;
    report.selectedComputeWorkgroupSizeY = desc.computeShader.computeWorkgroupSizeY;
    report.selectedComputeWorkgroupSizeZ = desc.computeShader.computeWorkgroupSizeZ;
    report.success = true;
    return report;
}

core::UniquePtr<rhi::ComputePipeline> VulkanAcceptedOriginalComputePipelineFactory::create(
    const rhi::ComputePipelineDesc& desc,
    const std::shared_ptr<const rhi::OriginalComputePipelineCreation>& creation,
    const std::shared_ptr<core::CpuMemoryQuota>& wrapperQuota,
    const VulkanRhiRuntime* runtime,
    const char*& diagnostic)
{
    diagnostic = rhi::OriginalComputePipelineCreation::validateOriginal(creation);
    if (diagnostic)
        return {};
    const auto* receipt =
        dynamic_cast<const VulkanOriginalArtifactComputeCreation*>(creation.get());
    if (!receipt || !runtime || receipt->runtime_.get() != runtime) {
        diagnostic = "RHI-ACCEPTED-COMPUTE-FACTORY-NATIVE-DEVICE";
        return {};
    }
    if (!rhi::PipelineDefinitionIdentity::matches(desc, receipt->definition())) {
        diagnostic = "RHI-ACCEPTED-COMPUTE-FACTORY-DEFINITION";
        return {};
    }
    if (!wrapperQuota || receipt->usesCpuQuotaDomain(wrapperQuota)) {
        diagnostic = "RHI-ACCEPTED-COMPUTE-FACTORY-QUOTA-DOMAIN";
        return {};
    }
    core::CpuMemoryQuotaScope scope(wrapperQuota);
    auto report = validateVulkanOriginalComputeDefinition(receipt->originalInput(), desc);
    if (!report.success) {
        diagnostic = "RHI-ACCEPTED-COMPUTE-FACTORY-INTERFACE";
        return {};
    }
    auto wrapper = core::makeUnique<VulkanRhiComputePipeline>(desc.layout,
        rhi::ShaderReflectionStateCopy::copy(desc.shaderPackage->reflection),
        std::move(report),
        receipt->payload_,
        nullptr,
        nullptr);
    const auto& limits = runtime->nativeLimits();
    if (limits.minUniformBufferOffsetAlignment > UINT32_MAX
        || limits.minStorageBufferOffsetAlignment > UINT32_MAX) {
        diagnostic = "RHI-ACCEPTED-COMPUTE-FACTORY-DESCRIPTOR-LIMITS";
        return {};
    }
    const rhi::OriginalDescriptorBufferBindingContract::Limits descriptorLimits{1u,
        static_cast<std::uint32_t>(limits.minUniformBufferOffsetAlignment),
        static_cast<std::uint32_t>(limits.minStorageBufferOffsetAlignment),
        limits.maxUniformBufferRange,
        limits.maxStorageBufferRange};
    if ((diagnostic =
                rhi::OriginalDescriptorBufferBindingContract::validateLimits(descriptorLimits)))
        return {};
    if ((diagnostic = rhi::PipelinePublicationIssuer::seal(*wrapper, creation, descriptorLimits)))
        return {};
    return wrapper;
}

rhi::PipelineValidationReport validateVulkanRhiComputePipeline(const rhi::ComputePipelineDesc& desc)
{
    auto report = basePipelineReport(desc.layout, desc.shaderPackage);
    if (!report.diagnostics.empty()) {
        return report;
    }
    if (desc.computeShader.stage != rhi::ShaderStage::Compute) {
        report.diagnostics = "Vulkan RHI compute pipeline requires a compute entrypoint";
        return report;
    }
    report.pipelineCacheKey = rhi::stableShaderPackageHash(*desc.shaderPackage);
    report.pipelineCacheKeyStable = report.pipelineCacheKey != 0;
    report.success = true;
    return report;
}

rhi::PipelineValidationReport validateVulkanRhiAuthorizedBindlessComputePipeline(
    const rhi::ComputePipelineDesc& desc)
{
    auto report = basePipelineReport(desc.layout, desc.shaderPackage, true);
    if (!report.diagnostics.empty())
        return report;
    if (desc.computeShader.stage != rhi::ShaderStage::Compute) {
        report.diagnostics = "Vulkan RHI compute pipeline requires a compute entrypoint";
        return report;
    }
    report.pipelineCacheKey = rhi::stableShaderPackageHash(*desc.shaderPackage);
    report.pipelineCacheKeyStable = report.pipelineCacheKey != 0;
    report.success = true;
    return report;
}

rhi::PipelineValidationReport validateVulkanRhiAuthorizedBindlessRenderPipeline(
    const rhi::RenderPipelineDesc& desc)
{
    auto report = basePipelineReport(desc.layout, desc.shaderPackage, true);
    if (!report.diagnostics.empty())
        return report;
    if (desc.vertexShader.stage != rhi::ShaderStage::Vertex
        || (!desc.fragmentShader.entryPoint.empty()
            && desc.fragmentShader.stage != rhi::ShaderStage::Fragment)) {
        report.diagnostics = "Vulkan RHI bindless render pipeline entry stages are invalid";
        return report;
    }
    const auto stateValidation = rhi::validateRenderPipelineState(desc);
    report.colorTargetCount = stateValidation.colorTargetCount;
    report.sampleCount = stateValidation.sampleCount;
    report.colorFormats = stateValidation.colorFormats;
    report.depthStencilFormat = stateValidation.depthStencilFormat;
    report.blendStateValidated = stateValidation.blendStateValidated;
    report.colorWriteMaskValidated = stateValidation.colorWriteMaskValidated;
    report.stencilStateValidated = stateValidation.stencilStateValidated;
    report.depthBiasStateValidated = stateValidation.depthBiasStateValidated;
    report.rasterStateValidated = stateValidation.rasterStateValidated;
    report.topologyValidated = stateValidation.topologyValidated;
    report.msaaStateValidated = stateValidation.msaaStateValidated;
    report.resolveStateValidated = stateValidation.resolveStateValidated;
    report.viewportScissorStateValidated = stateValidation.viewportScissorStateValidated;
    report.depthOnlyStateValidated = stateValidation.depthOnlyStateValidated;
    report.unsupportedStateDiagnosed = stateValidation.unsupportedStateDiagnosed;
    report.pipelineCacheKey = stateValidation.pipelineCacheKey;
    report.pipelineCacheKeyStable =
        stateValidation.success && stateValidation.pipelineCacheKey != 0;
    if (!stateValidation.success) {
        report.diagnostics = stateValidation.diagnostics;
        return report;
    }
    report.success = true;
    return report;
}

rhi::Result<core::UniquePtr<rhi::RenderPipeline>> createVulkanRhiRenderPipeline(
    const rhi::RenderPipelineDesc& desc,
    VulkanRhiNativeResourceAllocator& allocator,
    std::shared_ptr<void> budgetLease)
{
    using Output = rhi::Result<core::UniquePtr<rhi::RenderPipeline>>;
    auto report = validateVulkanRhiRenderPipeline(desc);
    if (!report.success)
        return Output::failure(report.diagnostics.empty()
                ? "RHI-VULKAN-RENDER-PIPELINE-CREATION-FAILED"
                : report.diagnostics.c_str());
    auto native = allocator.createRenderPipeline(desc);
    if (!native.success || !native.payload)
        return Output::failure(native.diagnostics.empty()
                ? "RHI-VULKAN-RENDER-PIPELINE-CREATION-FAILED"
                : native.diagnostics.c_str());
    native.payload->directObjectBudgetReleaseToken = std::move(budgetLease);
    return Output::success(arp::core::makeUnique<VulkanRhiRenderPipeline>(desc.layout,
        desc.shaderPackage->reflection,
        std::move(report),
        std::move(native.payload),
        std::shared_ptr<const rhi::BindlessAuthorization>{},
        core::UniquePtr<rhi::PipelineLayout>{},
        rhi::ShaderStage::None,
        desc.topology,
        rhi::OriginalBindlessGraphicsPassContract::capturePipeline(desc),
        desc,
        rhi::BindlessGraphicsPipelineEntries{}));
}

arp::core::UniquePtr<rhi::RenderPipeline> createVulkanRhiAuthorizedBindlessRenderPipeline(
    const rhi::RenderPipelineDesc& desc,
    std::shared_ptr<VulkanRhiNativeResourcePayload> nativePayload,
    std::shared_ptr<const rhi::BindlessAuthorization> authorization,
    arp::core::UniquePtr<rhi::PipelineLayout> ownedLayout)
{
    if (!authorization || !authorization->current(authorization)
        || authorization->plan().execution != rhi::BindlessExecution::Native
        || !authorization->plan().executable || (ownedLayout && ownedLayout.get() != desc.layout))
        return nullptr;
    auto report = validateVulkanRhiAuthorizedBindlessRenderPipeline(desc);
    if (!report.success)
        return nullptr;
    rhi::BindlessGraphicsPipelineEntries entries;
    if (rhi::BindlessGraphicsPipelineEntries::capture(authorization->package(), desc, entries))
        return nullptr;
    return arp::core::makeUnique<VulkanRhiRenderPipeline>(desc.layout,
        desc.shaderPackage->reflection,
        std::move(report),
        std::move(nativePayload),
        std::move(authorization),
        std::move(ownedLayout),
        rhi::ShaderStage::Vertex
            | (desc.fragmentShader.entryPoint.empty() ? rhi::ShaderStage::None
                                                      : rhi::ShaderStage::Fragment),
        desc.topology,
        rhi::OriginalBindlessGraphicsPassContract::capturePipeline(desc),
        desc,
        entries);
}

const rhi::OriginalBindlessGraphicsPassContract::PipelineState*
vulkanRhiBindlessGraphicsPassPipelineState(const rhi::RenderPipeline& pipeline) noexcept
{
    const auto* original = dynamic_cast<const VulkanRhiRenderPipeline*>(&pipeline);
    return original ? original->originalBindlessPassState() : nullptr;
}

const char* vulkanRhiRenderPassPipelineDiagnostic(const rhi::RenderPipeline& pipeline,
    const rhi::RenderPassDesc& pass,
    std::uint32_t subpassIndex,
    std::shared_ptr<const core::pmr::Vector<rhi::VertexBufferLayoutDesc>>& vertexBuffers,
    std::shared_ptr<const rhi::VertexInputConsumptionContract>& vertexInput) noexcept
{
    const auto* original = dynamic_cast<const VulkanRhiRenderPipeline*>(&pipeline);
    if (!original)
        return "RHI-VULKAN-RENDER-PIPELINE-PAYLOAD-MISMATCH";
    if (const auto* id = original->passCompatibilityDiagnostic(pass, subpassIndex))
        return id;
    if (const auto* id = original->vertexInput()->diagnostic())
        return id;
    vertexBuffers = original->vertexBuffers();
    vertexInput = original->vertexInput();
    return nullptr;
}

rhi::Result<core::UniquePtr<rhi::ComputePipeline>> createVulkanRhiComputePipeline(
    const rhi::ComputePipelineDesc& desc,
    VulkanRhiNativeResourceAllocator& allocator,
    std::shared_ptr<void> budgetLease)
{
    using Output = rhi::Result<core::UniquePtr<rhi::ComputePipeline>>;
    auto report = validateVulkanRhiComputePipeline(desc);
    if (!report.success)
        return Output::failure(report.diagnostics.empty()
                ? "RHI-VULKAN-COMPUTE-PIPELINE-CREATION-FAILED"
                : report.diagnostics.c_str());
    auto native = allocator.createComputePipeline(desc);
    if (!native.success || !native.payload)
        return Output::failure(native.diagnostics.empty()
                ? "RHI-VULKAN-COMPUTE-PIPELINE-CREATION-FAILED"
                : native.diagnostics.c_str());
    native.payload->directObjectBudgetReleaseToken = std::move(budgetLease);
    return Output::success(arp::core::makeUnique<VulkanRhiComputePipeline>(desc.layout,
        desc.shaderPackage->reflection,
        std::move(report),
        std::move(native.payload),
        std::shared_ptr<const rhi::BindlessAuthorization>{},
        core::UniquePtr<rhi::PipelineLayout>{},
        desc.shaderPackage->generatedArtifactSet));
}

arp::core::UniquePtr<rhi::ComputePipeline> createVulkanRhiAuthorizedBindlessComputePipeline(
    const rhi::ComputePipelineDesc& desc,
    std::shared_ptr<VulkanRhiNativeResourcePayload> nativePayload,
    std::shared_ptr<const rhi::BindlessAuthorization> authorization,
    arp::core::UniquePtr<rhi::PipelineLayout> ownedLayout)
{
    if (!authorization || !authorization->current(authorization)
        || authorization->plan().execution != rhi::BindlessExecution::Native
        || (!authorization->plan().executable
            && !rhi::semantics::OriginalBindlessPreparationLowering::hasPlan(
                authorization->plan(), 6u)
            && !rhi::semantics::OriginalBindlessPreparationLowering::hasImageCellBindingPlan(
                authorization->plan()))
        || (ownedLayout && ownedLayout.get() != desc.layout))
        return nullptr;
    auto report = validateVulkanRhiAuthorizedBindlessComputePipeline(desc);
    if (!report.success)
        return nullptr;
    return arp::core::makeUnique<VulkanRhiComputePipeline>(desc.layout,
        desc.shaderPackage->reflection,
        std::move(report),
        std::move(nativePayload),
        std::move(authorization),
        std::move(ownedLayout),
        desc.shaderPackage->generatedArtifactSet);
}

std::shared_ptr<VulkanRhiNativeResourcePayload> vulkanRhiNativePayload(
    const rhi::RenderPipeline& pipeline)
{
    const auto* vulkanPipeline = dynamic_cast<const VulkanRhiRenderPipeline*>(&pipeline);
    return vulkanPipeline ? vulkanPipeline->nativePayload() : nullptr;
}

std::shared_ptr<VulkanRhiNativeResourcePayload> vulkanRhiNativePayload(
    const rhi::ComputePipeline& pipeline)
{
    const auto* vulkanPipeline = dynamic_cast<const VulkanRhiComputePipeline*>(&pipeline);
    return vulkanPipeline ? vulkanPipeline->nativePayload() : nullptr;
}

} // namespace arp::rhi_vulkan
