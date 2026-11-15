#pragma once

#include "rhi/gpu_resource_types.h"
#include "rhi/gpu_result.h"

#include <cstdint>

namespace arp::rhi {

enum class PipelineStage : std::uint32_t {
    None = 0,
    TopOfPipe = 1u << 0,
    Transfer = 1u << 1,
    VertexShader = 1u << 2,
    FragmentShader = 1u << 3,
    ComputeShader = 1u << 4,
    ColorAttachmentOutput = 1u << 5,
    DepthStencil = 1u << 6,
    Present = 1u << 7,
    DrawIndirect = 1u << 8,
    // Fixed-function vertex/instance fetch and index fetch, not shader execution.
    VertexInput = 1u << 9
};

inline PipelineStage operator|(PipelineStage lhs, PipelineStage rhs)
{
    return static_cast<PipelineStage>(
        static_cast<std::uint32_t>(lhs) | static_cast<std::uint32_t>(rhs));
}

inline PipelineStage operator&(PipelineStage lhs, PipelineStage rhs)
{
    return static_cast<PipelineStage>(
        static_cast<std::uint32_t>(lhs) & static_cast<std::uint32_t>(rhs));
}

enum class ResourceAccess : std::uint32_t {
    None = 0,
    TransferRead = 1u << 0,
    TransferWrite = 1u << 1,
    ShaderRead = 1u << 2,
    ShaderWrite = 1u << 3,
    ColorAttachmentRead = 1u << 4,
    ColorAttachmentWrite = 1u << 5,
    DepthStencilRead = 1u << 6,
    DepthStencilWrite = 1u << 7,
    PresentRead = 1u << 8,
    IndirectCommandRead = 1u << 9,
    VertexAttributeRead = 1u << 10,
    IndexRead = 1u << 11
};

inline ResourceAccess operator|(ResourceAccess lhs, ResourceAccess rhs)
{
    return static_cast<ResourceAccess>(
        static_cast<std::uint32_t>(lhs) | static_cast<std::uint32_t>(rhs));
}

inline ResourceAccess operator&(ResourceAccess lhs, ResourceAccess rhs)
{
    return static_cast<ResourceAccess>(
        static_cast<std::uint32_t>(lhs) & static_cast<std::uint32_t>(rhs));
}

struct ResourceBarrierDesc {
    GpuResourceId resource;
    TextureSubresourceRange textureSubresources;
    ResourceState before = ResourceState::Undefined;
    ResourceState after = ResourceState::Undefined;
    PipelineStage sourceStages = PipelineStage::None;
    PipelineStage destinationStages = PipelineStage::None;
    ResourceAccess sourceAccess = ResourceAccess::None;
    ResourceAccess destinationAccess = ResourceAccess::None;
};

/// An access-only dependency for one resource. Unlike ResourceBarrierDesc it
/// deliberately does not carry before/after states and never changes logical
/// resource-state metadata.
struct ResourceMemoryBarrierDesc {
    GpuResourceId resource;
    PipelineStage sourceStages = PipelineStage::None;
    PipelineStage destinationStages = PipelineStage::None;
    ResourceAccess sourceAccess = ResourceAccess::None;
    ResourceAccess destinationAccess = ResourceAccess::None;
};

struct AliasingBarrierDesc {
    GpuResourceId beforeResource;
    GpuResourceId afterResource;
    std::uint32_t aliasGroup = 0;
    PipelineStage sourceStages = PipelineStage::None;
    PipelineStage destinationStages = PipelineStage::None;
    ResourceAccess sourceAccess = ResourceAccess::None;
    ResourceAccess destinationAccess = ResourceAccess::None;
    std::uint32_t sourceQueueRole = 0;
    std::uint32_t destinationQueueRole = 0;
    bool ownershipHandoff = false;
};

class ResourceBarrierResult final {
public:
    ResourceBarrierResult(Status status,
        GpuResourceId resource = {},
        ResourceState before = ResourceState::Undefined,
        ResourceState after = ResourceState::Undefined,
        bool subresourceAware = false,
        bool stageAccessAware = false,
        PipelineStage sourceStages = PipelineStage::None,
        PipelineStage destinationStages = PipelineStage::None,
        ResourceAccess sourceAccess = ResourceAccess::None,
        ResourceAccess destinationAccess = ResourceAccess::None) noexcept
        : resource(resource), before(before), after(after), subresourceAware(subresourceAware),
          stageAccessAware(stageAccessAware), sourceStages(sourceStages),
          destinationStages(destinationStages), sourceAccess(sourceAccess),
          destinationAccess(destinationAccess), status_(std::move(status))
    {}

    ResourceBarrierResult(Status status,
        GpuResourceId resource,
        const ResourceBarrierDesc& desc,
        bool subresourceAware = false) noexcept
        : ResourceBarrierResult(std::move(status),
              resource,
              desc.before,
              desc.after,
              subresourceAware,
              desc.sourceStages != PipelineStage::None
                  || desc.destinationStages != PipelineStage::None,
              desc.sourceStages,
              desc.destinationStages,
              desc.sourceAccess,
              desc.destinationAccess)
    {}

    bool ok() const noexcept { return status_.ok(); }

    explicit operator bool() const noexcept { return ok(); }

    const Status& status() const noexcept { return status_; }

    ResourceBarrierResult withFailure(Status status) const
    {
        if (status)
            throw core::DiagnosticError("RHI-BARRIER-FAILURE-STATUS-REQUIRED");
        auto result = *this;
        result.status_ = std::move(status);
        return result;
    }

    GpuResourceId resource;
    ResourceState before = ResourceState::Undefined;
    ResourceState after = ResourceState::Undefined;
    bool subresourceAware = false;
    bool stageAccessAware = false;
    PipelineStage sourceStages = PipelineStage::None;
    PipelineStage destinationStages = PipelineStage::None;
    ResourceAccess sourceAccess = ResourceAccess::None;
    ResourceAccess destinationAccess = ResourceAccess::None;

private:
    Status status_;
};

inline PipelineStage pipelineStageForResourceState(const ResourceState state)
{
    switch (state) {
    case ResourceState::Undefined:
        return PipelineStage::TopOfPipe;
    case ResourceState::CopySrc:
    case ResourceState::CopyDst:
        return PipelineStage::Transfer;
    case ResourceState::ShaderRead:
        return PipelineStage::VertexShader | PipelineStage::FragmentShader
            | PipelineStage::ComputeShader;
    case ResourceState::ShaderWrite:
        return PipelineStage::ComputeShader;
    case ResourceState::ColorAttachment:
        return PipelineStage::ColorAttachmentOutput;
    case ResourceState::DepthAttachment:
        return PipelineStage::DepthStencil;
    case ResourceState::Present:
        return PipelineStage::Present;
    }
    return PipelineStage::TopOfPipe;
}

inline ResourceAccess resourceAccessForState(const ResourceState state)
{
    switch (state) {
    case ResourceState::Undefined:
        return ResourceAccess::None;
    case ResourceState::CopySrc:
        return ResourceAccess::TransferRead;
    case ResourceState::CopyDst:
        return ResourceAccess::TransferWrite;
    case ResourceState::ShaderRead:
        return ResourceAccess::ShaderRead;
    case ResourceState::ShaderWrite:
        return ResourceAccess::ShaderWrite;
    case ResourceState::ColorAttachment:
        return ResourceAccess::ColorAttachmentWrite;
    case ResourceState::DepthAttachment:
        return ResourceAccess::DepthStencilWrite;
    case ResourceState::Present:
        return ResourceAccess::PresentRead;
    }
    return ResourceAccess::None;
}

inline ResourceBarrierDesc makeInferredResourceBarrier(const GpuResourceId resource,
    const TextureSubresourceRange& range,
    const ResourceState before,
    const ResourceState after)
{
    ResourceBarrierDesc desc{
        resource,
        range,
        before,
        after,
        pipelineStageForResourceState(before),
        pipelineStageForResourceState(after),
        resourceAccessForState(before),
        resourceAccessForState(after),
    };
    return desc;
}

} // namespace arp::rhi
