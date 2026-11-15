#pragma once
#include "rhi/backends/metal/metal_original_buffer_limits.h"
#include "rhi/frontend/diagnostics/telemetry_direct_objects.h"
#include "rhi/frontend/memory/memory_direct_object_budget.h"
#include "rhi/frontend/model/pipeline_creation_requirements.h"
#include "rhi/frontend/pipeline/pipeline_creation_authority.h"
#include "rhi/frontend/pipeline/pipeline_graphics_input.h"
#include "rhi/frontend/resource/resource_device_lifetime.h"
#include "rhi/frontend/resource/resource_device_native_loss.h"
#include "rhi/frontend/resource/resource_loss_validation.h"
#include "rhi/gpu_result.h"
#include "rhi/semantics/native_backend_capabilities.h"

namespace arp::rhi_metal {
struct MetalRhiNativePipelinePayload;
class MetalRhiDevice;

class MetalOriginalArtifactGraphicsCreation final : public rhi::OriginalGraphicsPipelineCreation {
    friend class MetalRhiDevice;
    friend class MetalAcceptedOriginalGraphicsPipelineFactory;

    class ConstructionKey {
        friend class MetalOriginalArtifactGraphicsCreation;
        ConstructionKey() = default;

    public:
        ConstructionKey(const ConstructionKey&) = default;
    };

public:
    using Budget = rhi::OriginalSynchronousGraphicsCreationBudget;
    MetalOriginalArtifactGraphicsCreation(ConstructionKey,
        std::shared_ptr<const rhi::OriginalGraphicsPipelineInput>,
        std::shared_ptr<rhi::PipelineLayout>,
        const rhi::RenderPipelineDesc&,
        Budget,
        std::shared_ptr<core::CpuMemoryQuota>,
        rhi::OriginalDeviceLifetimeTicket,
        rhi::OriginalDeviceNativeLossObservation,
        rhi::semantics::DirectObjectBudgetLease);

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
        const rhi::semantics::NativeBackendCapabilityContract&,
        const std::shared_ptr<const rhi::OriginalGraphicsPipelineInput>&,
        const std::shared_ptr<rhi::PipelineLayout>&,
        const rhi::RenderPipelineDesc&,
        Budget,
        const std::shared_ptr<core::CpuMemoryQuota>&,
        const std::shared_ptr<core::CpuMemoryQuota>&,
        rhi::semantics::DirectObjectBudgetLease);

    const std::shared_ptr<const rhi::OriginalGraphicsPipelineInput> input_;
    const std::shared_ptr<rhi::PipelineLayout> layout_;
    const Budget budget_;
    const std::shared_ptr<core::CpuMemoryQuota> nativeQuota_;
    const rhi::OriginalDeviceLifetimeTicket lifetime_;
    const rhi::OriginalDeviceNativeLossObservation loss_;
    rhi::RenderPipelineDesc definition_;
    rhi::semantics::DirectObjectBudgetLease reservation_;
    std::shared_ptr<MetalRhiNativePipelinePayload> payload_;
    mutable const char* failure_ = nullptr;
};
class MetalRhiDevice;

class MetalAcceptedOriginalGraphicsPipelineFactory final {
    friend class MetalRhiDevice;
    static const char* validate(const rhi::GpuDevice&, const rhi::RenderPipeline&) noexcept;
    static core::UniquePtr<rhi::RenderPipeline> create(const rhi::GpuDevice&,
        const rhi::semantics::NativeBackendCapabilityContract&,
        const rhi::RenderPipelineDesc&,
        const std::shared_ptr<const rhi::OriginalGraphicsPipelineCreation>&,
        const std::shared_ptr<core::CpuMemoryQuota>&,
        const char*&);
};
} // namespace arp::rhi_metal
