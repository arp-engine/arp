#pragma once
#include "rhi/backends/metal/metal_original_buffer_limits.h"
#include "rhi/frontend/descriptor/descriptor_buffer_write_validation.h"
#include "rhi/frontend/diagnostics/telemetry_direct_objects.h"
#include "rhi/frontend/memory/memory_direct_object_budget.h"
#include "rhi/frontend/model/pipeline_creation_requirements.h"
#include "rhi/frontend/pipeline/pipeline_creation_authority.h"
#include "rhi/frontend/pipeline/pipeline_single_entry_input.h"
#include "rhi/frontend/resource/resource_device_lifetime.h"
#include "rhi/frontend/resource/resource_device_native_loss.h"
#include "rhi/frontend/resource/resource_loss_validation.h"
#include "rhi/gpu_result.h"
#include "rhi/semantics/native_backend_capabilities.h"

namespace arp::rhi_metal {
struct MetalRhiNativePipelinePayload;
class MetalRhiDevice;

class MetalOriginalArtifactComputeCreation final : public rhi::OriginalComputePipelineCreation {
    friend class MetalRhiDevice;
    friend class MetalAcceptedOriginalComputePipelineFactory;

    class ConstructionKey {
        friend class MetalOriginalArtifactComputeCreation;
        ConstructionKey() = default;

    public:
        ConstructionKey(const ConstructionKey&) = default;
    };

public:
    using Budget = rhi::OriginalSynchronousComputeCreationBudget;
    MetalOriginalArtifactComputeCreation(ConstructionKey,
        std::shared_ptr<const rhi::OriginalSingleEntryPipelineInput>,
        std::shared_ptr<rhi::PipelineLayout>,
        const rhi::ComputePipelineDesc&,
        Budget,
        std::shared_ptr<core::CpuMemoryQuota>,
        rhi::OriginalDeviceLifetimeTicket,
        rhi::OriginalDeviceNativeLossObservation,
        rhi::semantics::DirectObjectBudgetLease);

    const std::shared_ptr<const rhi::OriginalSingleEntryPipelineInput>&
    originalInput() const noexcept override
    {
        return input_;
    }

    const std::shared_ptr<rhi::PipelineLayout>& originalLayout() const noexcept override
    {
        return layout_;
    }

    const rhi::ComputePipelineDesc& definition() const noexcept override { return definition_; }

    const char* validate() const noexcept override;
    bool usesCpuQuotaDomain(const std::shared_ptr<core::CpuMemoryQuota>&) const noexcept override;

private:
    static rhi::Result<std::shared_ptr<const rhi::OriginalComputePipelineCreation>> create(
        const rhi::GpuDevice&,
        const rhi::semantics::NativeBackendCapabilityContract&,
        const std::shared_ptr<const rhi::OriginalSingleEntryPipelineInput>&,
        const std::shared_ptr<rhi::PipelineLayout>&,
        const rhi::ComputePipelineDesc&,
        Budget,
        const std::shared_ptr<core::CpuMemoryQuota>&,
        const std::shared_ptr<core::CpuMemoryQuota>&,
        rhi::semantics::DirectObjectBudgetLease);
    const std::shared_ptr<const rhi::OriginalSingleEntryPipelineInput> input_;
    const std::shared_ptr<rhi::PipelineLayout> layout_;
    const Budget budget_;
    const std::shared_ptr<core::CpuMemoryQuota> nativeQuota_;
    const rhi::OriginalDeviceLifetimeTicket lifetime_;
    const rhi::OriginalDeviceNativeLossObservation loss_;
    rhi::ComputePipelineDesc definition_;
    // Release the payload before its explicit direct-object reservation.
    rhi::semantics::DirectObjectBudgetLease reservation_;
    std::shared_ptr<MetalRhiNativePipelinePayload> payload_;
    mutable const char* failure_ = nullptr;
};
class MetalRhiDevice;

class MetalAcceptedOriginalComputePipelineFactory final {
    friend class MetalRhiDevice;
    static const char* validate(const rhi::GpuDevice&, const rhi::ComputePipeline&) noexcept;
    static core::UniquePtr<rhi::ComputePipeline> create(const rhi::GpuDevice&,
        const rhi::semantics::NativeBackendCapabilityContract&,
        const rhi::ComputePipelineDesc&,
        const std::shared_ptr<const rhi::OriginalComputePipelineCreation>&,
        const std::shared_ptr<core::CpuMemoryQuota>&,
        const char*&);
};
} // namespace arp::rhi_metal
