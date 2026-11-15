#pragma once
#include "rhi/frontend/descriptor/descriptor_buffer_write_validation.h"
#include "rhi/frontend/pipeline/pipeline_creation_authority.h"
#include "rhi/gpu_pipeline.h"

namespace arp::rhi_metal {
class MetalOriginalArtifactComputeCreation;
class MetalOriginalArtifactGraphicsCreation;
class MetalAcceptedOriginalComputePipelineFactory;
class MetalAcceptedOriginalGraphicsPipelineFactory;
} // namespace arp::rhi_metal

namespace arp::rhi_vulkan {
class VulkanOriginalArtifactComputeCreation;
class VulkanOriginalArtifactGraphicsCreation;
class VulkanAcceptedOriginalComputePipelineFactory;
class VulkanAcceptedOriginalGraphicsPipelineFactory;
} // namespace arp::rhi_vulkan

namespace arp::rhi_webgpu {
class WebGpuOriginalArtifactComputeCreation;
class WebGpuOriginalArtifactGraphicsCreation;
class WebGpuAcceptedOriginalComputePipelineFactory;
class WebGpuAcceptedOriginalGraphicsPipelineFactory;
} // namespace arp::rhi_webgpu

namespace arp::rhi {
// Private construction authority only: no registry mutation, payload access,
// quota bypass, execution promotion or host-controlled completion.
class PipelineCreationIssuer final {
    friend class rhi_metal::MetalOriginalArtifactComputeCreation;
    friend class rhi_metal::MetalOriginalArtifactGraphicsCreation;
    friend class rhi_vulkan::VulkanOriginalArtifactComputeCreation;
    friend class rhi_vulkan::VulkanOriginalArtifactGraphicsCreation;
    friend class rhi_webgpu::WebGpuOriginalArtifactComputeCreation;
    friend class rhi_webgpu::WebGpuOriginalArtifactGraphicsCreation;

    static PipelineCreationAuthority compute(const std::shared_ptr<PipelineLayout>& layout) noexcept
    {
        return {OriginalRegisteredResourceKind::ComputePipeline,
            layout,
            layout ? layout->originalResourceRegistration() : OriginalResourceRegistrationTicket{}};
    }

    static PipelineCreationAuthority graphics(
        const std::shared_ptr<PipelineLayout>& layout) noexcept
    {
        return {OriginalRegisteredResourceKind::GraphicsPipeline,
            layout,
            layout ? layout->originalResourceRegistration() : OriginalResourceRegistrationTicket{}};
    }
};

// Native factories must still prove payload/device identity before calling.
// This operation can seal only a fresh exact-layout wrapper to a live original
// creation. The sealed registration carries the original device generation.
class PipelinePublicationIssuer final {
    friend class rhi_metal::MetalAcceptedOriginalComputePipelineFactory;
    friend class rhi_metal::MetalAcceptedOriginalGraphicsPipelineFactory;
    friend class rhi_vulkan::VulkanAcceptedOriginalComputePipelineFactory;
    friend class rhi_vulkan::VulkanAcceptedOriginalGraphicsPipelineFactory;
    friend class rhi_webgpu::WebGpuAcceptedOriginalComputePipelineFactory;
    friend class rhi_webgpu::WebGpuAcceptedOriginalGraphicsPipelineFactory;

    template <class Pipeline, class Creation>
    static const char* validate(const Pipeline& pipeline,
        const std::shared_ptr<const Creation>& creation,
        const OriginalDescriptorBufferBindingContract::Limits& limits) noexcept
    {
        if (const auto* id = Creation::validateOriginal(creation))
            return id;
        if (pipeline.layout() != creation->originalLayout().get() || pipeline.originalLayoutOwner_
            || pipeline.originalPackageOwner_ || !pipeline.acceptedComputeWrapperCreation_.expired()
            || !pipeline.acceptedGraphicsWrapperCreation_.expired())
            return "RHI-PIPELINE-PUBLICATION-AUTHORITY-IDENTITY";
        return OriginalDescriptorBufferBindingContract::validateLimits(limits);
    }

    static const char* seal(ComputePipeline& pipeline,
        const std::shared_ptr<const OriginalComputePipelineCreation>& creation,
        const OriginalDescriptorBufferBindingContract::Limits& limits) noexcept
    {
        if (const auto* id = validate(pipeline, creation, limits))
            return id;
        pipeline.originalDescriptorBufferLimits_ = limits;
        pipeline.acceptedComputeWrapperCreation_ = creation;
        return nullptr;
    }

    static const char* seal(RenderPipeline& pipeline,
        const std::shared_ptr<const OriginalGraphicsPipelineCreation>& creation,
        const OriginalDescriptorBufferBindingContract::Limits& limits) noexcept
    {
        if (const auto* id = validate(pipeline, creation, limits))
            return id;
        pipeline.originalDescriptorBufferLimits_ = limits;
        pipeline.acceptedGraphicsWrapperCreation_ = creation;
        return nullptr;
    }

    static std::shared_ptr<const OriginalComputePipelineCreation> computeCreation(
        const ComputePipeline& pipeline) noexcept
    {
        return pipeline.acceptedComputeWrapperCreation_.lock();
    }

    static std::shared_ptr<const OriginalGraphicsPipelineCreation> graphicsCreation(
        const RenderPipeline& pipeline) noexcept
    {
        return pipeline.acceptedGraphicsWrapperCreation_.lock();
    }

    template <class Creation>
    static const char* sealDiagnostic(const OriginalRegisteredPipeline& pipeline,
        const std::shared_ptr<const Creation>& creation) noexcept
    {
        return pipeline.acceptedWrapperSealDiagnostic(creation);
    }
};
} // namespace arp::rhi
