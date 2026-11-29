#include "renderer/animation/gpu_animation_graph.h"

#include "rhi/frontend/command/command_sources.h"
#include "rhi/gpu_bindless.h"
#include "rhi/gpu_extensions.h"

#include <algorithm>

namespace arp::renderer {
namespace {
using Lease = rhi::OriginalCommandBufferLease;
using Assembly = rhi::OriginalCommandSourceAssembly;
using Buffers = std::array<core::SharedPtr<const Lease>, 8>;
using SurfaceBuffers = std::array<core::SharedPtr<const Lease>, 6>;

rhi::Status inspectPass(const GpuAnimationGraphContext& c,
    std::size_t pipelineSource,
    std::size_t descriptorSource,
    const core::SharedPtr<rhi::ComputePipeline>& expectedPipeline,
    core::ArrayView<core::SharedPtr<const Lease>> buffers,
    core::ArrayView<std::uint64_t> sizes,
    std::uint32_t expectedMask)
{
    core::SharedPtr<const rhi::ComputePipeline> pipeline;
    if (const auto* id =
            Assembly::inspectComputePipeline(c.sources, c.device, pipelineSource, pipeline))
        return rhi::Status::failure(id);
    if (!core::SharedOwnerProjection::sameOwner(pipeline, expectedPipeline))
        return rhi::Status::failure("RENDER-ANIMATION-GRAPH-PIPELINE-POSITION");
    if (descriptorSource >= Assembly::size(c.execution.sources()))
        return rhi::Status::failure("RENDER-ANIMATION-GRAPH-DESCRIPTOR-POSITION");
    const auto* descriptor =
        std::get_if<core::SharedPtr<const rhi::OriginalCommandDescriptorSetSource>>(
            &c.execution.sources().sources()[descriptorSource]);
    if (!descriptor || !*descriptor || (*descriptor)->frozenPipelineSourceIndex() != pipelineSource
        || (*descriptor)->frozenLogicalSet() != 0
        || !(*descriptor)->matchesCanonicalSources(c.execution.sources()))
        return rhi::Status::failure("RENDER-ANIMATION-GRAPH-DESCRIPTOR-POSITION");
    if (const auto* id =
            rhi::OriginalCommandDescriptorSetSource::validateOriginal(*descriptor, c.device))
        return rhi::Status::failure(id);
    std::uint32_t mask = 0;
    for (const auto& frozen : (*descriptor)->frozenElements()) {
        const auto& e = frozen.declaration;
        const auto binding = e.write.binding;
        if (binding >= buffers.size() || !(expectedMask & (1u << binding))
            || (mask & (1u << binding)))
            return rhi::Status::failure("RENDER-ANIMATION-GRAPH-DESCRIPTOR-BINDING");
        mask |= 1u << binding;
        const auto* buffer = std::get_if<core::SharedPtr<const Lease>>(&frozen.resourceOwner);
        if (!buffer || !core::SharedOwnerProjection::sameOwner(*buffer, buffers[binding])
            || e.write.bufferBindingRange.offsetBytes
            || e.write.bufferBindingRange.sizeBytes != sizes[binding] || e.bufferAccessOffset
            || e.bufferAccessBytes != sizes[binding]
            || e.stages != rhi::PipelineStage::ComputeShader)
            return rhi::Status::failure("RENDER-ANIMATION-GRAPH-DESCRIPTOR-BUFFER");
    }
    if (mask != expectedMask)
        return rhi::Status::failure("RENDER-ANIMATION-GRAPH-DESCRIPTOR-BINDING");
    return rhi::Status::success();
}

rhi::Status inspect(
    const GpuAnimationGraphContext& c, Buffers& buffers, SurfaceBuffers& surfaceBuffers)
{
    if (c.contractVersion != 1 || !c.prototypeOptIn)
        return rhi::Status::failure("RENDER-ANIMATION-GRAPH-OPT-IN");
    if (!c.pipelines.created())
        return rhi::Status::failure("RENDER-ANIMATION-GRAPH-PIPELINES");
    if (const auto* id = c.clip.validateJobs(c.jobs, c.historyJoints, c.batch, c.budget))
        return rhi::Status::failure(id);
    if (c.batch.reserved0 || c.batch.reserved1)
        return rhi::Status::failure("RENDER-ANIMATION-GRAPH-RESERVED");
    const std::array<std::uint64_t, 8> sizes{sizeof(GpuAnimationBatch),
        c.clip.joints().size() * sizeof(GpuAnimationJoint),
        c.clip.tracks().size() * sizeof(GpuAnimationTracks),
        std::max<std::size_t>(1, c.clip.keys().size()) * sizeof(GpuAnimationKey),
        c.jobs.size() * sizeof(GpuAnimationJob),
        std::max<std::size_t>(1, c.historyJoints) * sizeof(GpuAnimationLocal),
        std::uint64_t(c.batch.totalJoints) * 2 * sizeof(GpuAnimationLocal),
        std::uint64_t(c.batch.totalJoints) * sizeof(GpuAnimationPalette)};
    const auto& sources = c.sources;
    if (!sources || sources.get() != &c.execution.sources())
        return rhi::Status::failure("RENDER-ANIMATION-GRAPH-SOURCE-OWNER");
    if (const auto* id = Assembly::validate(sources, c.device))
        return rhi::Status::failure(id);
    for (std::size_t i = 0; i < buffers.size(); ++i) {
        if (const auto* id = Assembly::inspectBuffer(sources, c.device, c.buffers[i], buffers[i]))
            return rhi::Status::failure(id);
        const auto& object = *buffers[i]->originalObject();
        const auto& desc = object.desc();
        const auto usage =
            i == 0 ? rhi::ResourceUsage::UniformBuffer : rhi::ResourceUsage::StorageBuffer;
        if (desc.sizeBytes != sizes[i] || (desc.usage & usage) == rhi::ResourceUsage::None
            || !object.hostWritesSealed() || (i < 5 && !object.gpuWritesSealed())
            || (i >= 6 && object.gpuWritesSealed()))
            return rhi::Status::failure("RENDER-ANIMATION-GRAPH-BUFFER-SHAPE");
        for (std::size_t j = 0; j < i; ++j)
            if (buffers[j]->resource() == buffers[i]->resource())
                return rhi::Status::failure("RENDER-ANIMATION-GRAPH-BUFFER-ALIAS");
    }
    for (std::size_t i = 0; i < 2; ++i)
        if (const auto status = inspectPass(c,
                c.pipelineSources[i],
                c.descriptorSources[i],
                i == 0 ? c.pipelines.sample() : c.pipelines.palette(),
                buffers,
                sizes,
                i == 0 ? 0x7fu : 0xd3u);
            !status)
            return status;
    if (c.surface) {
        const auto& surface = *c.surface;
        if (const auto* id = validateGpuAnimationSurfaces(surface.records,
                surface.mappedJoints,
                surface.uvMatrices,
                surface.batch,
                surface.budget))
            return rhi::Status::failure(id);
        const auto* limits = static_cast<const rhi::BindlessCrossExtension*>(
            c.device.queryInterface(rhi::kExtensionBindlessCross));
        if (!limits || !limits->capabilities().limitsQueried
            || surface.budget.uniformOffsetAlignment
                != limits->capabilities().uniformBufferOffsetAlignment
            || sizeof(GpuSkinningPalette) > limits->capabilities().maxUniformBufferBindingSize)
            return rhi::Status::failure("RENDER-ANIMATION-SURFACE-DEVICE-LIMITS");
        if (!c.pipelines.surface() || surface.buffers[2] != c.buffers[7]
            || surface.batch.poseCount != c.batch.totalJoints
            || surface.descriptorSource == c.descriptorSources[0]
            || surface.descriptorSource == c.descriptorSources[1])
            return rhi::Status::failure("RENDER-ANIMATION-SURFACE-GRAPH-INPUT");
        const std::array<std::uint64_t, 6> surfaceSizes{sizeof(GpuAnimationSurfaceBatch),
            surface.records.size() * sizeof(GpuAnimationSurfaceRecord),
            sizes[7],
            surface.mappedJoints.size() * sizeof(std::uint32_t),
            std::max<std::size_t>(1, surface.uvMatrices.size()) * sizeof(core::Mat4),
            std::uint64_t(surface.batch.outputRows) * 16};
        for (std::size_t i = 0; i < surfaceBuffers.size(); ++i) {
            if (const auto* id = Assembly::inspectBuffer(
                    c.sources, c.device, surface.buffers[i], surfaceBuffers[i]))
                return rhi::Status::failure(id);
            const auto& object = *surfaceBuffers[i]->originalObject();
            const auto usage = i == 0 ? rhi::ResourceUsage::UniformBuffer
                : i == 5 ? rhi::ResourceUsage::StorageBuffer | rhi::ResourceUsage::UniformBuffer
                         : rhi::ResourceUsage::StorageBuffer;
            if (object.desc().sizeBytes != surfaceSizes[i] || (object.desc().usage & usage) != usage
                || !object.hostWritesSealed() || (i != 2 && i != 5 && !object.gpuWritesSealed())
                || (i == 5 && object.gpuWritesSealed()))
                return rhi::Status::failure("RENDER-ANIMATION-SURFACE-GRAPH-SHAPE");
            if (i != 2)
                for (const auto& buffer : buffers)
                    if (buffer->resource() == surfaceBuffers[i]->resource())
                        return rhi::Status::failure("RENDER-ANIMATION-SURFACE-GRAPH-ALIAS");
            for (std::size_t j = 0; j < i; ++j)
                if (surfaceBuffers[j]->resource() == surfaceBuffers[i]->resource())
                    return rhi::Status::failure("RENDER-ANIMATION-SURFACE-GRAPH-ALIAS");
        }
        if (const auto status = inspectPass(c,
                surface.pipelineSource,
                surface.descriptorSource,
                c.pipelines.surface(),
                surfaceBuffers,
                surfaceSizes,
                0x3fu);
            !status)
            return status;
    }
    if (c.descriptorSources[0] == c.descriptorSources[1])
        return rhi::Status::failure("RENDER-ANIMATION-GRAPH-DESCRIPTOR-POSITION");
    if (c.observer)
        if (const auto* id = c.observer->validateSubmission(c.token))
            return rhi::Status::failure(id);
    return rhi::Status::success();
}
} // namespace

rhi::Status GpuAnimationGraph::validate(const GpuAnimationGraphContext& c)
{
    Buffers buffers;
    SurfaceBuffers surfaceBuffers;
    return inspect(c, buffers, surfaceBuffers);
}

rhi::Status GpuAnimationGraph::contribute(
    const GpuAnimationGraphContext& c, GpuAnimationGraphOutputs& output)
{
    output = {};
    Buffers buffers;
    SurfaceBuffers surfaceBuffers;
    if (const auto status = inspect(c, buffers, surfaceBuffers); !status)
        return status;
    auto& graph = c.execution.graph();
    std::array<render_graph::BufferHandle, 8> handles;
    for (std::size_t i = 0; i < buffers.size(); ++i)
        handles[i] = graph.importBufferRef(
            {buffers[i], const_cast<rhi::GpuBuffer*>(buffers[i]->originalObject())});
    const rhi::Extent3D groups{
        std::uint32_t((c.clip.joints().size() + 63) / 64), c.batch.jobCount, 1};
    auto sample = c.execution.compute(
        "Animation.SampleLocal", c.pipelineSources[0], c.descriptorSources[0], groups);
    for (std::size_t i = 0; i < 6; ++i)
        sample.read(handles[i], rhi::ResourceState::ShaderRead);
    sample.write(handles[6], rhi::ResourceState::ShaderWrite);
    auto palette = c.execution.compute(
        "Animation.BuildPalette", c.pipelineSources[1], c.descriptorSources[1], groups);
    for (const auto i : {0u, 1u, 4u})
        palette.read(handles[i], rhi::ResourceState::ShaderRead);
    // The original palette entry retains RWStructuredBuffer at binding 6.
    // Honor its admitted read/write footprint even though this kernel only
    // loads it. Do not forge a read-only descriptor from source-level intent.
    palette.write(handles[6], rhi::ResourceState::ShaderWrite);
    palette.write(handles[7], rhi::ResourceState::ShaderWrite).externalSideEffects();
    output = {handles[6], handles[7], {}};
    if (c.surface) {
        const auto& surface = *c.surface;
        std::array<render_graph::BufferHandle, 6> surfaceHandles;
        for (std::size_t i = 0; i < surfaceHandles.size(); ++i) {
            if (i == 2) {
                surfaceHandles[i] = handles[7];
                continue;
            }
            const auto& lease = surfaceBuffers[i];
            surfaceHandles[i] = graph.importBufferRef(
                {lease, const_cast<rhi::GpuBuffer*>(lease->originalObject())});
        }
        auto exporter = c.execution.compute("Animation.WriteSurfacePalette",
            surface.pipelineSource,
            surface.descriptorSource,
            {1, surface.batch.surfaceCount, 1});
        for (std::size_t i = 0; i < 5; ++i)
            exporter.read(surfaceHandles[i], rhi::ResourceState::ShaderRead);
        exporter.write(surfaceHandles[5], rhi::ResourceState::ShaderWrite).externalSideEffects();
        if (c.observer)
            exporter.onSubmitted(*c.observer, c.token);
        output.surfacePalettes = surfaceHandles[5];
    } else if (c.observer)
        palette.onSubmitted(*c.observer, c.token);
    return rhi::Status::success();
}
} // namespace arp::renderer
