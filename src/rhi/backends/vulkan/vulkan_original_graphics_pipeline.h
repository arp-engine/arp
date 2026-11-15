#pragma once
#include "rhi/backends/vulkan/vulkan_native_resources.h"
#include "rhi/frontend/descriptor/descriptor_graphics_binding_inspection.h"
#include "rhi/frontend/diagnostics/telemetry_direct_objects.h"
#include "rhi/frontend/pipeline/pipeline_creation_authority.h"
#include "rhi/frontend/pipeline/pipeline_creation_validation.h"
#include "rhi/frontend/pipeline/pipeline_graphics_input.h"
#include "rhi/gpu_result.h"

namespace arp::rhi_vulkan {

class VulkanRhiDevice;

rhi::PipelineValidationReport validateVulkanOriginalGraphicsDefinition(
    const std::shared_ptr<const rhi::OriginalGraphicsPipelineInput>&,
    const rhi::RenderPipelineDesc&);

class VulkanOriginalArtifactGraphicsCreation final : public rhi::OriginalGraphicsPipelineCreation {
    friend class VulkanRhiDevice;
    friend class VulkanAcceptedOriginalGraphicsPipelineFactory;
    friend class VulkanOriginalGraphicsBindingInspection;

    class ConstructionKey {
        friend class VulkanOriginalArtifactGraphicsCreation;
        ConstructionKey() = default;

    public:
        ConstructionKey(const ConstructionKey&) = default;
    };

public:
    using Contract = rhi::OriginalSynchronousGraphicsCreationContract;
    using Budget = rhi::OriginalSynchronousGraphicsCreationBudget;

    VulkanOriginalArtifactGraphicsCreation(ConstructionKey,
        std::shared_ptr<const rhi::OriginalGraphicsPipelineInput>,
        std::shared_ptr<rhi::PipelineLayout>,
        const rhi::RenderPipelineDesc&,
        Budget,
        std::shared_ptr<core::CpuMemoryQuota>,
        std::shared_ptr<VulkanRhiRuntime>);

    const std::shared_ptr<const rhi::OriginalGraphicsPipelineInput>&
    originalInput() const noexcept override
    {
        return input_;
    }

    const std::shared_ptr<rhi::PipelineLayout>& originalLayout() const noexcept override
    {
        return layout_;
    }

    const rhi::RenderPipelineDesc& definition() const noexcept override { return definition_; }

    const char* validate() const noexcept override;
    bool usesCpuQuotaDomain(const std::shared_ptr<core::CpuMemoryQuota>&) const noexcept override;

private:
    static rhi::Result<std::shared_ptr<const rhi::OriginalGraphicsPipelineCreation>> create(
        const rhi::GpuDevice&,
        VulkanRhiNativeResourceAllocator&,
        const std::shared_ptr<const rhi::OriginalGraphicsPipelineInput>&,
        const std::shared_ptr<rhi::PipelineLayout>&,
        const rhi::RenderPipelineDesc&,
        Budget,
        const std::shared_ptr<core::CpuMemoryQuota>& ownerQuota,
        const std::shared_ptr<core::CpuMemoryQuota>& nativeQuota,
        rhi::semantics::DirectObjectBudgetLease);
    const std::shared_ptr<const rhi::OriginalGraphicsPipelineInput> input_;
    const std::shared_ptr<rhi::PipelineLayout> layout_;
    const Budget budget_;
    const std::shared_ptr<core::CpuMemoryQuota> nativeQuota_;
    const std::shared_ptr<VulkanRhiRuntime> runtime_;
    const VkDevice device_;
    rhi::RenderPipelineDesc definition_;
    std::shared_ptr<VulkanRhiNativeResourcePayload> payload_;
};

class VulkanAcceptedOriginalGraphicsPipelineFactory final {
public:
    static core::UniquePtr<rhi::RenderPipeline> create(const rhi::RenderPipelineDesc&,
        const std::shared_ptr<const rhi::OriginalGraphicsPipelineCreation>&,
        const std::shared_ptr<core::CpuMemoryQuota>&,
        const VulkanRhiRuntime*,
        const char*&);
};

std::shared_ptr<VulkanRhiNativeResourcePayload> vulkanOriginalSynchronousDescriptorPayload(
    const std::shared_ptr<const rhi::OriginalCommandDescriptorSetSource>&);

std::shared_ptr<VulkanRhiNativeResourcePayload> vulkanOriginalGraphicsDescriptorPayload(
    const std::shared_ptr<const rhi::OriginalCommandDescriptorSetSource>&);

// Native fields are borrowed only while the caller retains the same original
// inventory. Image views are described, never created here. No descriptor set,
// second source inventory, persistent owner or execution receipt is issued.
class VulkanOriginalGraphicsBindingInspection final {
public:
    using Contract = rhi::OriginalGraphicsBindingInspectionContract;

    struct Observation {
        bool available = false;
        VkDevice device = VK_NULL_HANDLE;
        VkPipeline pipeline = VK_NULL_HANDLE;
        VkPipelineLayout layout = VK_NULL_HANDLE;
        std::uint32_t set = 0u, binding = 0u;
        VkDescriptorType type = VK_DESCRIPTOR_TYPE_MAX_ENUM;
        VkDescriptorBufferInfo buffer{};
        VkImageViewCreateInfo imageView{};
        VkImageLayout imageLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        VkSampler sampler = VK_NULL_HANDLE;
        std::uint64_t staticOccupiedBytes = 0u, runtimeStrideBytes = 0u, runtimeElementCount = 0u;

        bool nativeExecutionProven() const noexcept { return false; }
    };

    static const char* inspect(Contract::Request,
        const rhi::GpuDevice&,
        const std::shared_ptr<const rhi::OriginalCommandResourceSources>&,
        std::size_t pipelineSourceIndex,
        std::uint32_t logicalSet,
        const rhi::OriginalCommandDescriptorSetElement&,
        Observation&) noexcept;

private:
    template <bool compute>
    static const char* inspectOriginal(const rhi::GpuDevice&,
        const std::shared_ptr<const rhi::OriginalCommandResourceSources>&,
        std::size_t,
        std::uint32_t,
        const rhi::OriginalCommandDescriptorSetElement&,
        Observation&,
        rhi::semantics::OriginalOrdinarySampledColorContract::Intent) noexcept;
};

} // namespace arp::rhi_vulkan
