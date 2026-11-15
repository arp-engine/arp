#pragma once

#include "renderer/render_graph/render_graph.h"
#include "rhi/conformance/sampled_workload.h"
#include "rhi/conformance/storage_mrt_workload.h"

namespace arp::tests {
using render_graph::FrameGraph;
using render_graph::TextureHandle;

struct ConformanceRecorderDesc {
    std::uint32_t contractVersion = 0, maxPreparedFrames = 0;
    bool prototypeOptIn = false;
    std::uint64_t maxCpuMetadataBytes = 0;
    std::shared_ptr<core::CpuMemoryQuota> quota;
};

// Cold, bounded test preparation through production factories. Recording shares
// immutable resources; output expectations never authorize native commands.
class ConformanceSampledRecorder final {
    class ConstructionKey {
        friend class ConformanceSampledRecorder;
        ConstructionKey() = default;

    public:
        ConstructionKey(const ConstructionKey&) = default;
    };
    struct PreparedFrame;

public:
    ConformanceSampledRecorder(ConstructionKey,
        std::shared_ptr<rhi::RenderPipeline>,
        std::shared_ptr<core::CpuMemoryQuota>);
    ~ConformanceSampledRecorder();
    static core::UniquePtr<ConformanceSampledRecorder> prepare(rhi::GpuDevice&,
        std::shared_ptr<rhi::RenderPipeline>,
        const rhi::ConformanceSampledWorkload&,
        const ConformanceRecorderDesc&,
        core::pmr::String& diagnostic,
        std::shared_ptr<rhi::RenderPipeline> intermediate = {});
    static rhi::RenderPipelineDesc pipelineDefinition(
        const rhi::PipelineLayout&, const rhi::ShaderPackageDesc&, rhi::TextureFormat);
    void record(std::size_t frameIndex,
        FrameGraph&,
        TextureHandle,
        rhi::CommandEncoderDesc = {"Conformance.Sampled"});

private:
    std::shared_ptr<rhi::RenderPipeline> pipeline_, intermediate_;
    std::shared_ptr<core::CpuMemoryQuota> quota_;
    core::pmr::Vector<std::shared_ptr<PreparedFrame>> frames_{&core::defaultCpuMemoryResource()};
};

// One cold preparation owns the resources; each graph retains its frame.
class ConformanceStorageMrtRecorder final {
    class ConstructionKey {
        friend class ConformanceStorageMrtRecorder;
        ConstructionKey() = default;

    public:
        ConstructionKey(const ConstructionKey&) = default;
    };
    struct PreparedFrame;

public:
    ConformanceStorageMrtRecorder(ConstructionKey,
        std::shared_ptr<rhi::RenderPipeline>,
        std::shared_ptr<rhi::ComputePipeline>,
        std::shared_ptr<core::CpuMemoryQuota>);
    ~ConformanceStorageMrtRecorder();
    static rhi::PipelineLayoutDesc layoutDefinition(const rhi::ShaderPackageDesc&);
    static rhi::ComputePipelineDesc computeDefinition(
        const rhi::PipelineLayout&, const rhi::ShaderPackageDesc&);
    static rhi::RenderPipelineDesc pipelineDefinition(
        const rhi::PipelineLayout&, const rhi::ShaderPackageDesc&, rhi::TextureFormat);
    static core::UniquePtr<ConformanceStorageMrtRecorder> prepare(rhi::GpuDevice&,
        std::shared_ptr<rhi::RenderPipeline>,
        std::shared_ptr<rhi::ComputePipeline>,
        const rhi::ConformanceStorageMrtWorkload&,
        const ConformanceRecorderDesc&,
        core::pmr::String& diagnostic);
    void record(std::size_t frameIndex,
        FrameGraph&,
        TextureHandle target,
        rhi::CommandEncoderDesc recording = {});

private:
    std::shared_ptr<rhi::RenderPipeline> pipeline_;
    std::shared_ptr<rhi::ComputePipeline> compute_;
    std::shared_ptr<core::CpuMemoryQuota> quota_;
    core::pmr::Vector<std::shared_ptr<PreparedFrame>> frames_{&core::defaultCpuMemoryResource()};
};
} // namespace arp::tests
