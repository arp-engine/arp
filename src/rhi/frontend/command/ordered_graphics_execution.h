#pragma once

#include "core/container/array_view.h"
#include "rhi/frontend/submission/submit_result.h"
#include "rhi/gpu_swapchain.h"
#include "rhi/semantics/client_texture_upload.h"
#include "rhi/semantics/graphics_workload_requirements.h"
#include "rhi/semantics/prepared_graphics_commands.h"

namespace arp::rhi {
class GpuDevice;
class DeviceRuntime;

struct OrderedGraphicsTarget {
    GpuTexture* color = nullptr;
    GpuTexture* depthStencil = nullptr;
};

struct OrderedGraphicsExecutionRequest {
    std::uint32_t contractVersion = 0;
    bool prototypeOptIn = false;
    std::uint32_t maxSubmissions = 0;
    std::uint64_t maxCpuMetadataBytes = 0;
    semantics::GraphicsWorkloadRequirements requirements;
};

// An original issuer-owned execution entry, never a writable admission report.
// It grants no completion/readback/external publication. Implementing Payload
// cannot forge it: construction uses the private, operation-specific runtime key.
class OriginalOrderedGraphicsExecution final {
    friend class DeviceRuntime;

    class ConstructionKey {
        friend class DeviceRuntime;
        ConstructionKey() = default;

    public:
        ConstructionKey(const ConstructionKey&) = default;
    };

public:
    class Payload {
    public:
        virtual ~Payload() = default;
        virtual const char* diagnostic(const GpuDevice&) const noexcept = 0;
        virtual const char* metadataQuotaDiagnostic(
            const std::shared_ptr<core::CpuMemoryQuota>&) const noexcept = 0;
        virtual Result<core::UniquePtr<CommandEncoder>> prepare(
            core::ArrayView<std::shared_ptr<RenderPipeline>>,
            core::ArrayView<OrderedGraphicsTarget>,
            const semantics::PreparedGraphicsCommandsRequest&,
            const std::shared_ptr<core::CpuMemoryQuota>&) = 0;
        virtual SubmitResult submit(const CommandBuffer&) = 0;

        virtual const char* reuseDiagnostic(const GpuTexture&) const noexcept = 0;
        virtual const char* reuseDiagnostic(const GpuBuffer&) const noexcept = 0;
        virtual Result<const RenderPipelineDesc*> pipelineDefinition(
            const RenderPipeline&) const = 0;
        virtual CommandValidationResult uploadTexture(
            GpuTexture&, const semantics::ClientTextureUpload&) = 0;
        virtual Status recycleCanvas(
            Swapchain&, const AcquiredFrame&, core::UniquePtr<GpuTexture>&) = 0;
        virtual Result<core::UniquePtr<Swapchain>> createCanvas(const SwapchainDesc&) = 0;
    };

    OriginalOrderedGraphicsExecution(ConstructionKey,
        core::UniquePtr<Payload> payload,
        const semantics::GraphicsWorkloadRequirements& requirements)
        : payload_(std::move(payload)), requirements_(requirements)
    {}

    OriginalOrderedGraphicsExecution(const OriginalOrderedGraphicsExecution&) = delete;
    OriginalOrderedGraphicsExecution& operator=(const OriginalOrderedGraphicsExecution&) = delete;

    const char* diagnostic(const GpuDevice& device) const noexcept
    {
        return payload_->diagnostic(device);
    }

    const auto& requirements() const noexcept { return requirements_; }

    const char* metadataQuotaDiagnostic(
        const std::shared_ptr<core::CpuMemoryQuota>& quota) const noexcept
    {
        return payload_->metadataQuotaDiagnostic(quota);
    }

    Result<core::UniquePtr<CommandEncoder>> prepare(
        core::ArrayView<std::shared_ptr<RenderPipeline>> pipelines,
        core::ArrayView<OrderedGraphicsTarget> targets,
        const semantics::PreparedGraphicsCommandsRequest& request,
        const std::shared_ptr<core::CpuMemoryQuota>& quota)
    {
        return payload_->prepare(pipelines, targets, request, quota);
    }

    SubmitResult submit(const CommandBuffer& command) { return payload_->submit(command); }

    // Original L2 facts only. Neither this borrow nor a successful CPU reuse
    // check grants GPU completion, native handles or an external publication.
    Result<const RenderPipelineDesc*> pipelineDefinition(const RenderPipeline& pipeline) const
    {
        return payload_->pipelineDefinition(pipeline);
    }

    const char* resourceReuseDiagnostic(const GpuBuffer& buffer) const noexcept
    {
        return payload_->reuseDiagnostic(buffer);
    }

    const char* resourceReuseDiagnostic(const GpuTexture& texture) const noexcept
    {
        return payload_->reuseDiagnostic(texture);
    }

    CommandValidationResult uploadTexture(
        GpuTexture& texture, const semantics::ClientTextureUpload& upload)
    {
        return payload_->uploadTexture(texture, upload);
    }

    Status recycleCanvas(
        Swapchain& canvas, const AcquiredFrame& frame, core::UniquePtr<GpuTexture>& image)
    {
        return payload_->recycleCanvas(canvas, frame, image);
    }

    Result<core::UniquePtr<Swapchain>> createCanvas(const SwapchainDesc& desc)
    {
        return payload_->createCanvas(desc);
    }

private:
    core::UniquePtr<Payload> payload_;
    const semantics::GraphicsWorkloadRequirements requirements_;
};
} // namespace arp::rhi
