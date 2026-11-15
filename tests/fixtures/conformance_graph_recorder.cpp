#include "tests/fixtures/conformance_graph_recorder.h"

#include "core/diagnostics/diagnostic_error.h"
#include "rhi/frontend/pipeline/pipeline_definition_identity.h"
#include "rhi/gpu_device.h"

namespace arp::tests {
using namespace render_graph;
using namespace rhi;

struct ConformanceSampledRecorder::PreparedFrame {
    Extent2D extent;

    struct Draw {
        ConformanceSampledResource sourceA, sourceB, target;
        std::array<float, 8> push;
        bool indexed;
        core::UniquePtr<DescriptorSet> descriptors;
    };

    std::shared_ptr<GpuBuffer> vertices, indices, uniforms;
    std::array<std::shared_ptr<GpuTexture>, 4> sources;
    std::array<Color, 2> clears;
    std::array<core::UniquePtr<GpuTextureView>, 4> views;
    std::shared_ptr<GpuSampler> sampler;
    core::UniquePtr<DescriptorArena> arena;
    core::pmr::Vector<Draw> draws{&core::defaultCpuMemoryResource()};
};

ConformanceSampledRecorder::ConformanceSampledRecorder(ConstructionKey,
    std::shared_ptr<RenderPipeline> pipeline,
    std::shared_ptr<core::CpuMemoryQuota> quota)
    : pipeline_(std::move(pipeline)), quota_(std::move(quota))
{}

ConformanceSampledRecorder::~ConformanceSampledRecorder() = default;

RenderPipelineDesc ConformanceSampledRecorder::pipelineDefinition(
    const PipelineLayout& layout, const ShaderPackageDesc& package, TextureFormat format)
{
    if (package.entrypoints.size() != 2)
        throw core::DiagnosticError("RHI-CONFORMANCE-SAMPLED-SHADER-ENTRIES");
    RenderPipelineDesc state;
    state.label = "ConformanceSampledWorkload";
    state.layout = &layout;
    state.shaderPackage = &package;
    state.vertexShader = package.entrypoints[0];
    state.fragmentShader = package.entrypoints[1];
    state.colorFormat = format;
    state.colorTargets.push_back({format});
    state.dynamicViewportScissor = true;
    VertexBufferLayoutDesc stream;
    stream.slot = 3;
    stream.strideBytes = 9 * sizeof(float);
    stream.attributes = {{0, 0, VertexFormat::Float32x3},
        {1, 3 * sizeof(float), VertexFormat::Float32x2},
        {2, 5 * sizeof(float), VertexFormat::Float32x4}};
    state.vertexBuffers.push_back(std::move(stream));
    return state;
}

core::UniquePtr<ConformanceSampledRecorder> ConformanceSampledRecorder::prepare(GpuDevice& device,
    std::shared_ptr<RenderPipeline> pipeline,
    const ConformanceSampledWorkload& workload,
    const ConformanceRecorderDesc& desc,
    core::pmr::String& diagnostic,
    std::shared_ptr<RenderPipeline> intermediate)
{
    diagnostic = "RHI-CONFORMANCE-SAMPLED-PREPARATION-CONTRACT";
    if (desc.contractVersion != 1 || !desc.prototypeOptIn || !desc.maxPreparedFrames
        || !desc.maxCpuMetadataBytes || !desc.quota
        || desc.quota->limitBytes() != desc.maxCpuMetadataBytes
        || workload.frames().size() > desc.maxPreparedFrames || !pipeline || !pipeline->layout())
        return {};
    diagnostic = "RHI-CONFORMANCE-SAMPLED-SHADER-IDENTITY";
    const auto& reflection = pipeline->shaderReflection();
    if (reflection.sourceSha256 != workload.shaderSourceSha256()
        || reflection.pushConstantByteCount != 32 || reflection.descriptorBindings.size() != 5
        || pipeline->layout()->desc().descriptorLayouts.size() != 1)
        return {};
    bool needsIntermediate = false;
    for (const auto& frame : workload.frames())
        for (const auto& draw : frame.draws)
            needsIntermediate =
                needsIntermediate || draw.target != ConformanceSampledResource::Output;
    if (!intermediate && pipeline->validationReport().colorFormats.size() == 1
        && pipeline->validationReport().colorFormats[0] == TextureFormat::Rgba8Unorm)
        intermediate = pipeline;
    if (needsIntermediate
        && (!intermediate || intermediate->validationReport().colorFormats.size() != 1
            || intermediate->validationReport().colorFormats[0] != TextureFormat::Rgba8Unorm
            || !PipelineDefinitionIdentity::matches(intermediate->shaderReflection(), reflection)
            || !intermediate->layout()
            || !PipelineDefinitionIdentity::matches(
                intermediate->layout()->desc(), pipeline->layout()->desc()))) {
        diagnostic = "RHI-CONFORMANCE-SAMPLED-INTERMEDIATE-PIPELINE-FORMAT";
        return {};
    }
    try {
        core::CpuMemoryQuotaScope scope(desc.quota);
        auto result =
            core::makeUnique<ConformanceSampledRecorder>(ConstructionKey{}, pipeline, desc.quota);
        result->intermediate_ = std::move(intermediate);
        result->frames_.reserve(workload.frames().size());
        const auto createBuffer = [&](const BufferDesc& definition) {
            auto creation = device.createBuffer(definition);
            creation.status().requireSuccess();
            return core::shareUnique(std::move(creation).takeValue());
        };
        auto vertices = createBuffer({"Conformance.Vertices",
            sizeof(workload.vertices()),
            ResourceUsage::VertexBuffer | ResourceUsage::CopyDst,
            MemoryUsage::CpuToGpu,
            ResourceState::ShaderRead});
        // WebGPU queue.writeBuffer requires a four-byte size. The fourth
        // Uint16 is padding; all backends still draw the three authored indices.
        const std::array<std::uint16_t, 4> indexUpload{
            workload.indices()[0], workload.indices()[1], workload.indices()[2], 0u};
        auto indices = createBuffer({"Conformance.Indices",
            sizeof(indexUpload),
            ResourceUsage::IndexBuffer | ResourceUsage::CopyDst,
            MemoryUsage::CpuToGpu,
            ResourceState::ShaderRead});
        auto samplerCreation = device.createSampler({"Conformance.NearestClamp",
            SamplerFilter::Nearest,
            SamplerFilter::Nearest,
            SamplerAddressMode::ClampToEdge,
            SamplerAddressMode::ClampToEdge,
            SamplerAddressMode::ClampToEdge,
            CompareOp::Never,
            SamplerMipFilter::None,
            0});
        samplerCreation.status().requireSuccess();
        auto sampler = core::shareUnique(std::move(samplerCreation).takeValue());
        device.writeBuffer(*vertices, workload.vertices().data(), sizeof(workload.vertices()))
            .requireSuccess();
        device
            .writeIndexBuffer(*indices,
                indexUpload.data(),
                sizeof(indexUpload),
                IndexFormat::Uint16,
                indexUpload.size())
            .requireSuccess();
        for (const auto& input : workload.frames()) {
            auto frame = core::makeShared<PreparedFrame>();
            frame->extent = input.extent;
            frame->vertices = vertices;
            frame->indices = indices;
            frame->sampler = sampler;
            frame->uniforms = createBuffer({"Conformance.Uniforms",
                sizeof(input.uniforms),
                ResourceUsage::UniformBuffer | ResourceUsage::CopyDst,
                MemoryUsage::CpuToGpu,
                ResourceState::ShaderRead});
            device.writeBuffer(*frame->uniforms, input.uniforms.data(), sizeof(input.uniforms))
                .requireSuccess();
            frame->clears = {ConformanceClearFrame{input.extent, input.sourceA}.clearColor(),
                ConformanceClearFrame{input.extent, input.sourceB}.clearColor()};
            std::array<bool, 4> required{true, true};
            for (const auto& draw : input.draws)
                if (draw.target != ConformanceSampledResource::Output)
                    required[static_cast<std::size_t>(draw.target)] = true;
            constexpr std::array<const char*, 4> names{"Conformance.SourceA",
                "Conformance.SourceB",
                "Conformance.PingA",
                "Conformance.PingB"};
            for (std::size_t i = 0; i < frame->sources.size(); ++i) {
                if (!required[i])
                    continue;
                auto textureCreation0 = device.createTexture({names[i],
                    {input.extent.width, input.extent.height, 1},
                    TextureFormat::Rgba8Unorm,
                    TextureUsage::RenderAttachment | TextureUsage::Sampled,
                    MemoryUsage::GpuOnly,
                    ResourceState::Undefined});
                textureCreation0.status().requireSuccess();
                frame->sources[i] = core::shareUnique(std::move(textureCreation0).takeValue());
                TextureViewDesc view;
                view.format = TextureFormat::Rgba8Unorm;
                view.usage = TextureUsage::Sampled;
                view.aspect = TextureAspect::Color;
                auto textureCreation1 = device.createTextureView(*frame->sources[i], view);
                textureCreation1.status().requireSuccess();
                frame->views[i] = std::move(textureCreation1).takeValue();
            }
            const auto count = static_cast<std::uint32_t>(input.draws.size());
            auto objectCreation0 =
                device.createDescriptorArena({"Conformance.Descriptors", count, count * 5});
            objectCreation0.status().requireSuccess();
            frame->arena = std::move(objectCreation0).takeValue();
            frame->draws.reserve(count);
            for (const auto& draw : input.draws) {
                PreparedFrame::Draw prepared{
                    draw.sourceA, draw.sourceB, draw.target, draw.push, draw.indexed, {}};
                DescriptorSetDesc set;
                set.layout = pipeline->layout()->desc().descriptorLayouts[0];
                auto descriptorCreation0 = frame->arena->allocateDescriptorSet(set);
                descriptorCreation0.status().requireSuccess();
                prepared.descriptors = std::move(descriptorCreation0).takeValue();
                core::requireSuccessfulResult(prepared.descriptors->write({0,
                                                  DescriptorType::UniformBuffer,
                                                  frame->uniforms->id(),
                                                  DescriptorResourceKind::Buffer}),
                    "CONFORMANCE-UNIFORM-BINDING");
                for (std::uint32_t i = 0; i < 2; ++i) {
                    core::requireSuccessfulResult(
                        prepared.descriptors->write({1 + i * 2,
                            DescriptorType::SampledTexture,
                            frame->views[static_cast<std::size_t>(i ? draw.sourceB : draw.sourceA)]
                                ->id(),
                            DescriptorResourceKind::TextureView}),
                        "CONFORMANCE-SOURCE-BINDING");
                    core::requireSuccessfulResult(prepared.descriptors->write({2 + i * 2,
                                                      DescriptorType::Sampler,
                                                      sampler->id(),
                                                      DescriptorResourceKind::Sampler}),
                        "CONFORMANCE-SAMPLER-BINDING");
                }
                frame->draws.push_back(std::move(prepared));
            }
            result->frames_.push_back(std::move(frame));
        }
        diagnostic.clear();
        return result;
    } catch (const core::DiagnosticError& error) {
        diagnostic = error.what();
    } catch (const std::bad_alloc&) {
        diagnostic = "RHI-CONFORMANCE-SAMPLED-CPU-ALLOCATION";
    }
    return {};
}

void ConformanceSampledRecorder::record(
    std::size_t index, FrameGraph& graph, TextureHandle target, CommandEncoderDesc recording)
{
    if (index >= frames_.size())
        throw core::DiagnosticError("RHI-CONFORMANCE-SAMPLED-FRAME-INDEX");
    auto frame = frames_[index];
    recording.maxVertexBufferSlots = 4u; // The reflected vertex binding is slot 3.
    if (!recording.prototypeBatch) {
        // Ordinary recording reserves one immutable index observation. The
        // explicit Prototype batch owns its independent bounded index proof.
        if (!recording.maxResourceOwners) {
            // Inputs, source textures/views, sampler, target, pipeline and draw encodings.
            recording.maxResourceOwners = 3u + frame->sources.size() + frame->views.size() + 1u + 1u
                + 1u + frame->draws.size();
        }
        recording.maxIndexContentObservations = 1u;
        recording.maxIndexContentMetadataBytes =
            CommandEncoderDesc::indexContentMetadataBytesRequired(1u);
    }
    graph.setCommandEncoderDesc(std::move(recording));
    const auto extent = graph.texture(target).desc().extent;
    if (extent.width != frame->extent.width || extent.height != frame->extent.height)
        throw core::DiagnosticError("RHI-CONFORMANCE-SAMPLED-FRAME-EXTENT");
    std::array<TextureHandle, 5> sources;
    for (std::size_t i = 0; i < frame->sources.size(); ++i)
        if (frame->sources[i])
            sources[i] = graph.importTextureRef(frame->sources[i]);
    sources[static_cast<std::size_t>(ConformanceSampledResource::Output)] = target;
    const auto vertices = graph.importBufferRef(frame->vertices);
    const auto uniforms = graph.importBufferRef(frame->uniforms);
    const auto indices = graph.importBufferRef(frame->indices);
    for (std::size_t i = 0; i < frame->clears.size(); ++i) {
        graph.addPass(i ? "Conformance.SourceB" : "Conformance.SourceA")
            .writeAttachment(sources[i],
                ResourceState::ColorAttachment,
                LoadOp::Clear,
                StoreOp::Store,
                {},
                frame->clears[i])
            .executeRenderPass([](RenderPassContext&) {});
    }
    for (std::size_t drawIndex = 0; drawIndex < frame->draws.size(); ++drawIndex) {
        const auto& draw = frame->draws[drawIndex];
        auto pass = graph.addPass("Conformance.Sampled");
        pass.read(sources[static_cast<std::size_t>(draw.sourceA)], ResourceState::ShaderRead)
            .read(sources[static_cast<std::size_t>(draw.sourceB)], ResourceState::ShaderRead)
            .access(vertices,
                {ResourceState::ShaderRead,
                    PipelineStage::VertexInput,
                    rhi::ResourceAccess::VertexAttributeRead},
                0,
                frame->vertices->desc().sizeBytes)
            .access(uniforms,
                {ResourceState::ShaderRead,
                    PipelineStage::VertexShader | PipelineStage::FragmentShader,
                    rhi::ResourceAccess::ShaderRead},
                0,
                frame->uniforms->desc().sizeBytes)
            .writeAttachment(sources[static_cast<std::size_t>(draw.target)],
                ResourceState::ColorAttachment,
                LoadOp::Clear,
                StoreOp::Store,
                {},
                {0, 0, 0, 1});
        if (draw.indexed)
            pass.access(indices,
                {ResourceState::ShaderRead,
                    PipelineStage::VertexInput,
                    rhi::ResourceAccess::IndexRead},
                0,
                frame->indices->desc().sizeBytes);
        pass.executeRenderPass(
            [frame,
                pipeline =
                    draw.target == ConformanceSampledResource::Output ? pipeline_ : intermediate_,
                drawIndex](RenderPassContext& context) {
                const auto& draw = frame->draws[drawIndex];
                auto& encoder = context.renderPass();
                (encoder.setPipeline(*pipeline)).status().requireSuccess();
                (encoder.setViewport(
                     {0, 0, float(frame->extent.width), float(frame->extent.height), 0, 1}))
                    .status()
                    .requireSuccess();
                (encoder.setScissor({0, 0, frame->extent.width, frame->extent.height}))
                    .status()
                    .requireSuccess();
                (encoder.bindVertexBuffer(3, *frame->vertices)).status().requireSuccess();
                (encoder.bindDescriptorSet(0, *draw.descriptors)).status().requireSuccess();
                (encoder.pushConstants(ShaderStage::Vertex | ShaderStage::Fragment,
                     0,
                     sizeof(draw.push),
                     draw.push.data()))
                    .status()
                    .requireSuccess();
                if (draw.indexed) {
                    (encoder.bindIndexBuffer(*frame->indices, IndexFormat::Uint16))
                        .status()
                        .requireSuccess();
                    (encoder.drawIndexed(3, 1, 0, 0, 0)).status().requireSuccess();
                } else
                    (encoder.draw(3, 1, 0, 0)).status().requireSuccess();
            });
    }
}

using namespace rhi;

struct ConformanceStorageMrtRecorder::PreparedFrame {
    Extent2D extent;
    std::shared_ptr<GpuBuffer> input;
    std::shared_ptr<GpuTexture> color1, storage;
    core::UniquePtr<GpuTextureView> storageView, sampledView;
    core::UniquePtr<DescriptorArena> arena;
    core::UniquePtr<DescriptorSet> descriptors, computeDescriptors;
};

ConformanceStorageMrtRecorder::ConformanceStorageMrtRecorder(ConstructionKey,
    std::shared_ptr<RenderPipeline> pipeline,
    std::shared_ptr<ComputePipeline> compute,
    std::shared_ptr<core::CpuMemoryQuota> quota)
    : pipeline_(std::move(pipeline)), compute_(std::move(compute)), quota_(std::move(quota))
{}

ConformanceStorageMrtRecorder::~ConformanceStorageMrtRecorder() = default;

PipelineLayoutDesc ConformanceStorageMrtRecorder::layoutDefinition(const ShaderPackageDesc& package)
{
    auto desc = buildPipelineLayoutDescFromShaderReflection(package.reflection);
    for (auto& set : desc.descriptorLayouts)
        for (auto& binding : set.bindings)
            if (binding.type == DescriptorType::StorageTexture) {
                binding.storageTextureFormat = TextureFormat::Rgba16Float;
                binding.storageTextureAccess = StorageTextureAccess::WriteOnly;
            } else if (binding.type == DescriptorType::SampledTexture) {
                binding.sampledTextureFilterable = false;
            }
    return desc;
}

RenderPipelineDesc ConformanceStorageMrtRecorder::pipelineDefinition(
    const PipelineLayout& layout, const ShaderPackageDesc& package, TextureFormat format)
{
    if (package.entrypoints.size() != 2)
        throw core::DiagnosticError("RHI-CONFORMANCE-STORAGE-MRT-SHADER-ENTRIES");
    RenderPipelineDesc state;
    state.label = "ConformanceStorageMrtWorkload/1";
    state.layout = &layout;
    state.shaderPackage = &package;
    state.vertexShader = package.entrypoints[0];
    state.fragmentShader = package.entrypoints[1];
    state.colorFormat = format;
    state.colorTargets = {{format}, {TextureFormat::Rgba8Unorm}};
    state.dynamicViewportScissor = true;
    return state;
}

ComputePipelineDesc ConformanceStorageMrtRecorder::computeDefinition(
    const PipelineLayout& layout, const ShaderPackageDesc& package)
{
    if (package.entrypoints.size() != 1)
        throw core::DiagnosticError("RHI-CONFORMANCE-STORAGE-MRT-COMPUTE-ENTRIES");
    ComputePipelineDesc state;
    state.label = "Conformance.StorageFill";
    state.layout = &layout;
    state.shaderPackage = &package;
    state.computeShader = package.entrypoints[0];
    return state;
}

core::UniquePtr<ConformanceStorageMrtRecorder> ConformanceStorageMrtRecorder::prepare(
    GpuDevice& device,
    std::shared_ptr<RenderPipeline> pipeline,
    std::shared_ptr<ComputePipeline> compute,
    const ConformanceStorageMrtWorkload& workload,
    const ConformanceRecorderDesc& desc,
    core::pmr::String& diagnostic)
{
    diagnostic = "RHI-CONFORMANCE-STORAGE-MRT-PREPARATION-CONTRACT";
    if (desc.contractVersion != 1 || !desc.prototypeOptIn || !desc.maxPreparedFrames
        || !desc.maxCpuMetadataBytes || !desc.quota
        || desc.quota->limitBytes() != desc.maxCpuMetadataBytes
        || workload.frames().size() > desc.maxPreparedFrames)
        return {};
    if (const auto* id = workload.executionDiagnostic(device.capabilities())) {
        diagnostic = id;
        return {};
    }
    diagnostic = "RHI-CONFORMANCE-STORAGE-MRT-SHADER-IDENTITY";
    if (!pipeline || !pipeline->layout() || !compute || !compute->layout())
        return {};
    const auto& reflection = pipeline->shaderReflection();
    if (reflection.sourceSha256 != workload.shaderSourceSha256())
        return {};
    diagnostic = "RHI-CONFORMANCE-STORAGE-MRT-COMPUTE-SHADER-IDENTITY";
    if (compute->shaderReflection().sourceSha256 != workload.computeSourceSha256())
        return {};
    diagnostic = "RHI-CONFORMANCE-STORAGE-MRT-PIPELINE-ABI";
    if (!pipeline->validationReport().success || pipeline->validationReport().colorTargetCount != 2
        || pipeline->validationReport().colorFormats.size() != 2
        || pipeline->validationReport().colorFormats[1] != TextureFormat::Rgba8Unorm
        || !compute->validationReport().success)
        return {};
    diagnostic = "RHI-CONFORMANCE-STORAGE-MRT-DESCRIPTOR-ABI";
    if (reflection.pushConstantByteCount || reflection.descriptorBindings.size() != 2
        || pipeline->layout()->desc().descriptorLayouts.size() != 1
        || compute->shaderReflection().pushConstantByteCount
        || compute->shaderReflection().descriptorBindings.size() != 2
        || compute->layout()->desc().descriptorLayouts.size() != 1)
        return {};
    const auto& bindings = pipeline->layout()->desc().descriptorLayouts[0].bindings;
    const auto& computeBindings = compute->layout()->desc().descriptorLayouts[0].bindings;
    if (bindings.size() != 2 || computeBindings.size() != 2)
        return {};
    for (const auto& b : bindings) {
        if (b.arrayCount != 1 || b.stages != ShaderStage::Fragment || b.dynamicOffset
            || b.tableBacked)
            return {};
        if (b.binding == 0 && b.type == DescriptorType::ReadOnlyStorageBuffer)
            continue;
        if (b.binding == 1 && b.type == DescriptorType::SampledTexture
            && !b.sampledTextureFilterable)
            continue;
        return {};
    }
    for (const auto& b : computeBindings) {
        if (b.arrayCount != 1 || b.stages != ShaderStage::Compute || b.dynamicOffset
            || b.tableBacked)
            return {};
        if (b.binding == 0 && b.type == DescriptorType::ReadOnlyStorageBuffer)
            continue;
        if (b.binding == 1 && b.type == DescriptorType::StorageTexture
            && b.storageTextureFormat == TextureFormat::Rgba16Float
            && b.storageTextureAccess == StorageTextureAccess::WriteOnly)
            continue;
        return {};
    }
    try {
        core::CpuMemoryQuotaScope scope(desc.quota);
        auto result = core::makeUnique<ConformanceStorageMrtRecorder>(
            ConstructionKey{}, pipeline, compute, desc.quota);
        result->frames_.reserve(workload.frames().size());
        const auto createBuffer = [&](const BufferDesc& definition) {
            auto creation = device.createBuffer(definition);
            creation.status().requireSuccess();
            return core::shareUnique(std::move(creation).takeValue());
        };
        const auto createTexture = [&](const TextureDesc& definition) {
            auto creation = device.createTexture(definition);
            creation.status().requireSuccess();
            return core::shareUnique(std::move(creation).takeValue());
        };
        for (const auto& input : workload.frames()) {
            auto frame = core::makeShared<PreparedFrame>();
            frame->extent = input.extent;
            frame->input = createBuffer({"Conformance.StorageInput",
                sizeof(input.values),
                ResourceUsage::StorageBuffer | ResourceUsage::CopyDst,
                MemoryUsage::CpuToGpu,
                ResourceState::ShaderRead});
            device.writeBuffer(*frame->input, input.values.data(), sizeof(input.values))
                .requireSuccess();
            frame->color1 = createTexture({"Conformance.MrtColor1",
                {input.extent.width, input.extent.height, 1},
                TextureFormat::Rgba8Unorm,
                TextureUsage::RenderAttachment | TextureUsage::CopySrc,
                MemoryUsage::GpuOnly,
                ResourceState::Undefined});
            frame->storage = createTexture({"Conformance.StorageOutput",
                {input.extent.width, input.extent.height, 1},
                TextureFormat::Rgba16Float,
                TextureUsage::Storage | TextureUsage::Sampled | TextureUsage::CopySrc,
                MemoryUsage::GpuOnly,
                ResourceState::Undefined});
            TextureViewDesc view;
            view.format = TextureFormat::Rgba16Float;
            view.usage = TextureUsage::Storage;
            view.aspect = TextureAspect::Color;
            auto textureCreation2 = device.createTextureView(*frame->storage, view);
            textureCreation2.status().requireSuccess();
            frame->storageView = std::move(textureCreation2).takeValue();
            view.usage = TextureUsage::Sampled;
            auto textureCreation3 = device.createTextureView(*frame->storage, view);
            textureCreation3.status().requireSuccess();
            frame->sampledView = std::move(textureCreation3).takeValue();
            auto objectCreation0 =
                device.createDescriptorArena({"Conformance.StorageMrtDescriptors", 2, 4});
            objectCreation0.status().requireSuccess();
            frame->arena = std::move(objectCreation0).takeValue();
            DescriptorSetDesc set;
            set.layout = pipeline->layout()->desc().descriptorLayouts[0];
            auto descriptorCreation0 = frame->arena->allocateDescriptorSet(set);
            descriptorCreation0.status().requireSuccess();
            frame->descriptors = std::move(descriptorCreation0).takeValue();
            core::requireSuccessfulResult(frame->descriptors->write({0,
                                              DescriptorType::ReadOnlyStorageBuffer,
                                              frame->input->id(),
                                              DescriptorResourceKind::Buffer}),
                "CONFORMANCE-STORAGE-BINDING");
            core::requireSuccessfulResult(frame->descriptors->write({1,
                                              DescriptorType::SampledTexture,
                                              frame->sampledView->id(),
                                              DescriptorResourceKind::TextureView}),
                "CONFORMANCE-STORAGE-SAMPLED-BINDING");
            set.layout = compute->layout()->desc().descriptorLayouts[0];
            auto descriptorCreation1 = frame->arena->allocateDescriptorSet(set);
            descriptorCreation1.status().requireSuccess();
            frame->computeDescriptors = std::move(descriptorCreation1).takeValue();
            core::requireSuccessfulResult(frame->computeDescriptors->write({0,
                                              DescriptorType::ReadOnlyStorageBuffer,
                                              frame->input->id(),
                                              DescriptorResourceKind::Buffer}),
                "CONFORMANCE-STORAGE-COMPUTE-BUFFER");
            core::requireSuccessfulResult(frame->computeDescriptors->write({1,
                                              DescriptorType::StorageTexture,
                                              frame->storageView->id(),
                                              DescriptorResourceKind::TextureView}),
                "CONFORMANCE-STORAGE-COMPUTE-IMAGE");
            result->frames_.push_back(std::move(frame));
        }
        diagnostic.clear();
        return result;
    } catch (const core::DiagnosticError& error) {
        diagnostic = error.what();
    } catch (const std::bad_alloc&) {
        diagnostic = "RHI-CONFORMANCE-STORAGE-MRT-CPU-ALLOCATION";
    }
    return {};
}

void ConformanceStorageMrtRecorder::record(
    std::size_t index, FrameGraph& graph, TextureHandle target, CommandEncoderDesc recording)
{
    if (index >= frames_.size())
        throw core::DiagnosticError("RHI-CONFORMANCE-STORAGE-MRT-FRAME-INDEX");
    auto frame = frames_[index];
    if (!recording.prototypeBatch && !recording.maxResourceOwners) {
        // Input buffer, three textures, two views, two pipelines and two encodings.
        recording.maxResourceOwners = 1u + 3u + 2u + 2u + 2u;
    }
    graph.setCommandEncoderDesc(std::move(recording));
    if (graph.texture(target).desc().format != pipeline_->validationReport().colorFormats[0])
        throw core::DiagnosticError("RHI-CONFORMANCE-STORAGE-MRT-FRAME-FORMAT");
    const auto extent = graph.texture(target).desc().extent;
    if (extent.width != frame->extent.width || extent.height != frame->extent.height)
        throw core::DiagnosticError("RHI-CONFORMANCE-STORAGE-MRT-FRAME-EXTENT");
    const auto color1 = graph.importTextureRef(frame->color1);
    const auto storage = graph.importTextureRef(frame->storage);
    const auto input = graph.importBufferRef(frame->input);
    graph.addPass("Conformance.StorageFill")
        .kind(PassKind::Compute)
        .access(input,
            {ResourceState::ShaderRead,
                PipelineStage::ComputeShader,
                rhi::ResourceAccess::ShaderRead},
            0,
            sizeof(std::array<float, 12>))
        .access(storage,
            {ResourceState::ShaderWrite,
                PipelineStage::ComputeShader,
                rhi::ResourceAccess::ShaderWrite},
            defaultTextureSubresourceRange(frame->storage->desc()))
        .execute([frame, compute = compute_](RenderContext& context) {
            auto encoder = context.commands().beginComputePass({"Conformance.StorageFill"});
            encoder.status().requireSuccess();
            (encoder.value()->setPipeline(*compute)).status().requireSuccess();
            (encoder.value()->bindDescriptorSet(0, *frame->computeDescriptors))
                .status()
                .requireSuccess();
            (encoder.value()->dispatch(frame->extent.width, frame->extent.height, 1))
                .status()
                .requireSuccess();
            (encoder.value()->end()).status().requireSuccess();
        });
    graph.addPass("Conformance.StorageMrt")
        .access(input,
            {ResourceState::ShaderRead,
                PipelineStage::FragmentShader,
                rhi::ResourceAccess::ShaderRead},
            0,
            sizeof(std::array<float, 12>))
        .access(storage,
            {ResourceState::ShaderRead,
                PipelineStage::FragmentShader,
                rhi::ResourceAccess::ShaderRead},
            defaultTextureSubresourceRange(frame->storage->desc()))
        .writeAttachment(
            target, ResourceState::ColorAttachment, LoadOp::Clear, StoreOp::Store, {}, {0, 0, 0, 1})
        .writeAttachment(
            color1, ResourceState::ColorAttachment, LoadOp::Clear, StoreOp::Store, {}, {0, 0, 0, 1})
        .executeRenderPass([frame, pipeline = pipeline_](RenderPassContext& context) {
            auto& encoder = context.renderPass();
            (encoder.setPipeline(*pipeline)).status().requireSuccess();
            (encoder.setViewport(
                 {0, 0, float(frame->extent.width), float(frame->extent.height), 0, 1}))
                .status()
                .requireSuccess();
            (encoder.setScissor({0, 0, frame->extent.width, frame->extent.height}))
                .status()
                .requireSuccess();
            (encoder.bindDescriptorSet(0, *frame->descriptors)).status().requireSuccess();
            (encoder.draw(3, 1, 0, 0)).status().requireSuccess();
        });
}
} // namespace arp::tests
