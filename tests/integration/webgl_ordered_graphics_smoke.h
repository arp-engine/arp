#pragma once

#include "core/diagnostics/diagnostic_error.h"
#include "platform/render_system.h"
#include "platform/render_system_ordered_graphics.h"
#include "renderer/postprocess/display_transfer_renderer.h"
#include "renderer/render_graph/frame_graph_uniform_ring_buffer.h"
#include "rhi/frontend/command/portable_render_pass_commands.h"
#include "rhi/frontend/pipeline/pipeline_state_copy.h"

#if defined(__EMSCRIPTEN_PTHREADS__)
#include <atomic>
#include <thread>
#endif

namespace arp::rhi::webgl::test {
EM_JS(int, orderedGraphicsMode, (), {
    // clang-format off
    return new URLSearchParams(location.search).get('orderedOnly') === '1';
    // clang-format on
});
EM_JS(int, orderedLossMode, (), {
    // clang-format off
    return new URLSearchParams(location.search).get('orderedLoss') === '1';
    // clang-format on
});
EM_JS(int, orderedFaultMode, (), {
    // clang-format off
    return new URLSearchParams(location.search).get('orderedFault') === '1';
    // clang-format on
});

EM_JS(bool, orderedParallelMode, (), {
    // clang-format off
    return new URLSearchParams(location.search).get('render-recording') === 'parallel';
    // clang-format on
});

EM_JS(bool, orderedDisplayTransferMode, (), {
    // clang-format off
    return new URLSearchParams(location.search).get('displayTransfer') === '1';
    // clang-format on
});

EM_JS(void,
    reportOrderedGraphics,
    (int success, const char* diagnostic, int frames, int workerFrames),
    {
        // clang-format off
    fetch('/result',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({
        type:'RenderSystemOrderedGraphicsSmoke',contractVersion:1,success:!!success,
        diagnostic:UTF8ToString(diagnostic),frames,workerFrames,webGpuUnavailable:navigator.gpu===undefined,
        subscriptionsRetired:Module.webGlOwnedSubscriptions.size===0,
        gpuCompletionClaimed:false,productionReady:false})});
    Module.arpWorkloadFinished?.();
        // clang-format on
    });

template <class Owner, class Worker>
void recordOrderedSections(Owner&& ownerRecord, Worker&& workerRecord)
{
#if defined(__EMSCRIPTEN_PTHREADS__)
    std::atomic<bool> done{false};
    std::exception_ptr workerFailure;
    const auto owner = std::this_thread::get_id();
    std::thread worker([&] {
        try {
            if (std::this_thread::get_id() == owner)
                throw core::DiagnosticError("ORDERED-SMOKE-RECORDING-THREAD");
            workerRecord();
        } catch (...) {
            workerFailure = std::current_exception();
        }
        done.store(true, std::memory_order_release);
    });
    std::exception_ptr ownerFailure;
    try {
        ownerRecord();
    } catch (...) {
        ownerFailure = std::current_exception();
    }
    while (!done.load(std::memory_order_acquire))
        emscripten_sleep(0);
    worker.join();
    if (ownerFailure)
        std::rethrow_exception(ownerFailure);
    if (workerFailure)
        std::rethrow_exception(workerFailure);
#else
    (void)ownerRecord;
    (void)workerRecord;
    throw core::DiagnosticError("ORDERED-SMOKE-RECORDING-WORKER-UNAVAILABLE");
#endif
}

class OrderedGraphicsWorkload final : public platform::OrderedGraphicsFrameWorkload {
public:
    OrderedGraphicsWorkload(GpuDevice& device,
        std::shared_ptr<RenderPipeline> pipeline,
        std::shared_ptr<OriginalOrderedGraphicsExecution> execution)
        : device_(device), pipelines_{std::move(pipeline)}, execution_(std::move(execution))
    {
        ring_ = core::makeShared<render_graph::FrameGraphUniformRingBuffer>(
            device, 1, 256, ResourceState::ShaderRead);
        BufferDesc vertex;
        vertex.sizeBytes = 27 * sizeof(float);
        vertex.usage = ResourceUsage::VertexBuffer | ResourceUsage::CopyDst;
        vertex.memory = MemoryUsage::CpuToGpu;
        vertex.initialState = ResourceState::ShaderRead;
        vertex_ = device.createBuffer(vertex).takeValue();
        const std::array<float, 27> vertices{-1,
            -1,
            .25f,
            .5f,
            .5f,
            1,
            1,
            1,
            1,
            -1,
            3,
            .25f,
            .5f,
            .5f,
            1,
            1,
            1,
            1,
            3,
            -1,
            .25f,
            .5f,
            .5f,
            1,
            1,
            1,
            1};
        if (!vertex_)
            throw core::DiagnosticError("ORDERED-SMOKE-VERTEX-CREATION");

        device.writeBuffer(*vertex_, vertices.data(), sizeof(vertices), 0).requireSuccess();
        SamplerDesc sampler;
        sampler.mipFilter = SamplerMipFilter::None;
        sampler_ = device.createSampler(sampler).takeValue();
        arena_ = device.createDescriptorArena({{}, 1, 5}).takeValue();
        DescriptorSetDesc set;
        set.layout = pipelines_[0]->layout()->desc().descriptorLayouts[0];
        descriptors_ = arena_->allocateDescriptorSet(set).takeValue();
        if (!sampler_ || !descriptors_)
            throw core::DiagnosticError("ORDERED-SMOKE-DESCRIPTORS");
    }

    core::ArrayView<std::shared_ptr<RenderPipeline>> pipelines() const noexcept override
    {
        return pipelines_;
    }

    void prepareRecording(Extent2D extent)
    {
        if (!orderedParallelMode())
            return;
        for (auto& recording : recordings_)
            recording.clear();
        recordOrderedSections(
            [&] {
                recordings_[0].setPipeline(*pipelines_[0]).status().requireSuccess();
            },
            [&] {
                recordDraw(recordings_[1], extent);
            });
        preparedExtent_ = extent;
    }

    void build(render_graph::FrameGraph& graph, render_graph::TextureHandle canvas) override
    {
        ring_->resetOrdered(0, *execution_);
        const auto uniform = ring_->allocate(0, 128);
        std::array<float, 32> constants{};
        for (auto i : {0u, 5u, 10u, 15u, 16u, 17u, 18u, 19u, 20u, 21u, 22u, 23u})
            constants[i] = 1;

        device_
            .writeBuffer(*uniform.buffer, constants.data(), sizeof(constants), uniform.offsetBytes)
            .requireSuccess();
        auto uniformOwner = std::shared_ptr<GpuBuffer>(ring_, uniform.buffer);
        const auto uniformHandle = graph.importBufferRef(uniformOwner);
        TextureDesc desc;
        desc.label = "OrderedOffscreen";
        desc.extent = {64, 64, 1};
        desc.format = TextureFormat::Rgba8Unorm;
        desc.memory = MemoryUsage::GpuOnly;
        desc.usage = TextureUsage::RenderAttachment | TextureUsage::Sampled;
        const auto source = graph.createTexture(desc);
        ids[frames % ids.size()] = graph.texture(source).id();
        TextureViewDesc view;
        view.format = desc.format;
        view.usage = TextureUsage::Sampled;
        view.aspect = TextureAspect::Color;
        view_ = device_.createTextureView(graph.texture(source), view).takeValue();
        if (!view_)
            throw core::DiagnosticError("ORDERED-SMOKE-SOURCE-VIEW");
        DescriptorBindingWrite write;
        write.type = DescriptorType::UniformBuffer;
        write.resourceKind = DescriptorResourceKind::Buffer;
        write.resource = uniform.buffer->id();
        if (uniform.offsetBytes)
            throw core::DiagnosticError("ORDERED-SMOKE-UNIFORM-OFFSET");
        core::requireSuccessfulResult(descriptors_->write(write), "ORDERED-SMOKE-UNIFORM-BINDING");
        for (auto binding : {1u, 3u}) {
            write = {};
            write.binding = binding;
            write.type = DescriptorType::SampledTexture;
            write.resourceKind = DescriptorResourceKind::TextureView;
            write.resource = view_->id();
            core::requireSuccessfulResult(
                descriptors_->write(write), "ORDERED-SMOKE-TEXTURE-BINDING");
            write.binding = binding + 1;
            write.type = DescriptorType::Sampler;
            write.resourceKind = DescriptorResourceKind::Sampler;
            write.resource = sampler_->id();
            core::requireSuccessfulResult(
                descriptors_->write(write), "ORDERED-SMOKE-SAMPLER-BINDING");
        }
        const Color clear = (frames % 2) ? Color{0, 1, 1, 1} : Color{1, 0, 1, 1};
        graph.addPass("OrderedClear")
            .writeAttachment(
                source, ResourceState::ColorAttachment, LoadOp::Clear, StoreOp::Store, {}, clear)
            .executeRenderPass([](render_graph::RenderPassContext&) {});
        const auto extent = graph.texture(canvas).desc().extent;
        graph.addPass("OrderedSample")
            .read(source, ResourceState::ShaderRead)
            .read(uniformHandle, ResourceState::ShaderRead)
            .writeAttachment(canvas, ResourceState::ColorAttachment, LoadOp::Clear, StoreOp::Store)
            .executeRenderPass([this, extent](render_graph::RenderPassContext& context) {
                auto& pass = context.renderPass();
                if (orderedParallelMode()) {
                    if (preparedExtent_.width != extent.width
                        || preparedExtent_.height != extent.height)
                        throw core::DiagnosticError("ORDERED-SMOKE-RECORDING-EXTENT");
                    for (const auto& recording : recordings_)
                        recording.replay(pass).requireSuccess();
                    preparedExtent_ = {};
                    ++workerFrames;
                } else {
                    recordDraw(pass, {extent.width, extent.height});
                }
                bool retainedRejected = false;
                try {
                    ring_->resetOrdered(0, *execution_);
                } catch (const std::exception& error) {
                    retainedRejected =
                        std::string_view(error.what()) == "RHI-ORDERED-GRAPHICS-RESOURCE-RECORDED";
                }
                if (!retainedRejected)
                    throw core::DiagnosticError("ORDERED-SMOKE-RECORDED-STAGING-REUSED");
                if (onRecorded) {
                    onRecorded();
                    onRecorded = nullptr;
                }
            });
        ++frames;
    }

    std::array<GpuResourceId, 4> ids;
    int frames = 0;
    int workerFrames = 0;
    void (*onRecorded)() = nullptr;

private:
    void recordDraw(RenderPassEncoder& pass, Extent2D extent)
    {
        (pass.setPipeline(*pipelines_[0])).status().requireSuccess();
        (pass.setViewport({0, 0, float(extent.width), float(extent.height), 0, 1}))
            .status()
            .requireSuccess();
        (pass.setScissor({0, 0, extent.width, extent.height})).status().requireSuccess();
        (pass.bindVertexBuffer(3, *vertex_)).status().requireSuccess();
        (pass.bindDescriptorSet(0, *descriptors_)).status().requireSuccess();
        const std::array<float, 8> push{0, 0, 0, 0, 1, 1, 1, 0};
        (pass.pushConstants(
             ShaderStage::Vertex | ShaderStage::Fragment, 0, sizeof(push), push.data()))
            .status()
            .requireSuccess();
        (pass.draw(3, 1, 0, 0)).status().requireSuccess();
    }

    std::array<PortableRenderPassCommands, 2> recordings_{
        PortableRenderPassCommands{1u}, PortableRenderPassCommands{7u}};
    Extent2D preparedExtent_{};
    GpuDevice& device_;
    std::array<std::shared_ptr<RenderPipeline>, 1> pipelines_;
    std::shared_ptr<OriginalOrderedGraphicsExecution> execution_;
    std::shared_ptr<render_graph::FrameGraphUniformRingBuffer> ring_;
    core::UniquePtr<GpuBuffer> vertex_;
    core::UniquePtr<GpuTextureView> view_;
    core::UniquePtr<GpuSampler> sampler_;
    core::UniquePtr<DescriptorArena> arena_;
    core::UniquePtr<DescriptorSet> descriptors_;
};

class OrderedGraphicsSmoke final {
public:
    core::pmr::String diagnostic{&core::defaultCpuMemoryResource()};
    int frames = 0;
    int workerFrames = 0;

    bool run(core::UniquePtr<WebGlDevice> device,
        std::shared_ptr<RenderPipeline> depthPipeline,
        double (*nextFrame)(),
        int (*loseContext)(),
        void (*faultOnUnbind)())
    {
        try {
            if (orderedDisplayTransferMode())
                return runDisplayTransfer(std::move(device), nextFrame);
            auto state = RenderPipelineStateCopy::copy(
                dynamic_cast<WebGlRenderPipeline*>(depthPipeline.get())->impl->definition);
            state.depthFormat = state.depthStencil.format = TextureFormat::Unknown;
            state.shaderPackage = nullptr;
            auto pipeline = core::shareUnique(device->createRenderPipeline(state).takeValue());
            if (!pipeline)
                throw core::DiagnosticError(device->diagnostic());
            if (const auto* id = device->enableSurfaceLifecycle({1, true, 8}))
                throw core::DiagnosticError(id);
            OrderedGraphicsExecutionRequest request;
            request.contractVersion = 1;
            request.prototypeOptIn = true;
            request.maxSubmissions = 12;
            request.maxCpuMetadataBytes = 256 * 1024;
            request.requirements = {1, 1, 64, 64, 4, 32, 32, 0, 2};
            auto executionQuota =
                core::makeShared<core::CpuMemoryQuota>(request.maxCpuMetadataBytes);
            const auto rejectRequest = [&](OrderedGraphicsExecutionRequest invalid,
                                           const char* expected) {
                const auto rejected =
                    device->createOrderedGraphicsExecution(invalid, executionQuota);
                if (rejected || rejected.status().diagnosticIdView() != expected
                    || executionQuota->liveBytes())
                    throw core::DiagnosticError("ORDERED-SMOKE-INVALID-REQUEST-ADMITTED");
                return rejected.status();
            };
            auto invalid = request;
            invalid.prototypeOptIn = false;
            const auto firstRejection =
                rejectRequest(invalid, "RHI-ORDERED-GRAPHICS-EXECUTION-REQUEST");
            invalid = request;
            invalid.maxSubmissions = UINT32_MAX;
            rejectRequest(invalid, "RHI-ORDERED-GRAPHICS-EXECUTION-REQUEST");
            invalid = request;
            invalid.requirements.compute = true;
            rejectRequest(invalid, "RHI-ORDERED-GRAPHICS-WORKLOAD-UNSUPPORTED");
            invalid = request;
            invalid.requirements.gpuCompletion = true;
            rejectRequest(invalid, "RHI-ORDERED-GRAPHICS-WORKLOAD-UNSUPPORTED");
            invalid = request;
            ++invalid.maxCpuMetadataBytes;
            rejectRequest(invalid, "RHI-ORDERED-GRAPHICS-CPU-QUOTA");
            auto createdExecution = device->createOrderedGraphicsExecution(request, executionQuota);
            createdExecution.status().requireSuccess();
            auto execution = core::shareUnique(std::move(createdExecution).takeValue());
            if (firstRejection.diagnosticIdView() != "RHI-ORDERED-GRAPHICS-EXECUTION-REQUEST")
                throw core::DiagnosticError("ORDERED-SMOKE-CREATION-DIAGNOSTIC-CUSTODY");
            OrderedGraphicsWorkload workload(*device, pipeline, execution);
            platform::RenderSystemOrderedGraphicsDesc desc;
            desc.contractVersion = 1;
            desc.prototypeOptIn = true;
            desc.surface = {"#canvas", {64, 64}, TextureFormat::Rgba8Unorm, 0};
            desc.commands = {3, true, 1, 160, 3, {1, true, 5, 32, 24, 256 * 1024, 32}, 1, 2, 2, 16};
            desc.maxFrameCpuMetadataBytes = 4 * 1024 * 1024;
            desc.frameQuota = core::makeShared<core::CpuMemoryQuota>(desc.maxFrameCpuMetadataBytes);
            desc.commandQuota =
                core::makeShared<core::CpuMemoryQuota>(desc.commands.issue.maxCpuMetadataBytes);
            const auto rejectGraph = [&](int mode, const char* expected) {
                render_graph::FrameGraph graph(*device);
                if (mode) {
                    auto pass = graph.addPass("RejectedOrderedPass");
                    if (mode == 5 || mode == 6) {
                        TextureDesc shape;
                        shape.extent = {8, 8, 1};
                        shape.format = TextureFormat::Rgba8Unorm;
                        shape.usage = TextureUsage::RenderAttachment;
                        const auto target = mode == 5 ? graph.createTransientTexture(shape)
                                                      : graph.createTexture(shape);
                        pass.writeAttachment(
                            target, ResourceState::ColorAttachment, LoadOp::Clear, StoreOp::Store);
                        if (mode == 6) {
                            BufferDesc buffer;
                            buffer.sizeBytes = 128;
                            buffer.usage = ResourceUsage::UniformBuffer | ResourceUsage::CopyDst;
                            graph.createTransientBuffer(buffer);
                        }
                    }
                    if (mode == 1)
                        pass.kind(render_graph::PassKind::Compute);
                    if (mode == 2)
                        pass.queue(render_graph::QueueRole::Compute);
                    if (mode == 3)
                        pass.asyncComputeEligible(true);
                    pass.executeRenderPass([](render_graph::RenderPassContext&) {});
                }
                try {
                    graph.executeOrdered(mode ? execution : nullptr,
                        workload.pipelines(),
                        desc.commands,
                        desc.commandQuota);
                } catch (const std::exception& error) {
                    if (std::string_view(error.what()) == expected)
                        return;
                    throw;
                }
                throw core::DiagnosticError("ORDERED-SMOKE-INVALID-GRAPH-ADMITTED");
            };
            rejectGraph(0, "RG-ORDERED-ISSUER-MISSING");
            for (int mode : {1, 2, 3})
                rejectGraph(mode, "RG-ORDERED-GRAPH-OPERATION-UNSUPPORTED");
            rejectGraph(4, "RG-ORDERED-GRAPH-ATTACHMENT-REQUIREMENTS");
            rejectGraph(5, "RG-ORDERED-GRAPH-RESOURCE-REQUIREMENTS");
            rejectGraph(6, "RG-ORDERED-GRAPH-RESOURCE-REQUIREMENTS");
            auto createdPath = platform::RenderSystem::createOrderedGraphicsPath(
                std::move(device), execution, desc);
            createdPath.status().requireSuccess();
            auto path = std::move(createdPath).takeValue();
            auto render = [&](unsigned width, unsigned height) {
                workload.prepareRecording({width, height});
                if (!nextFrame())
                    throw core::DiagnosticError("ORDERED-SMOKE-RAF");
                const auto result = path->renderFrame(workload);
                if (!result.success)
                    throw core::DiagnosticError(result.diagnostics);
                if (!result.workAccepted || !result.presented || !result.recycled
                    || result.executedPasses != 2)
                    throw core::DiagnosticError("ORDERED-SMOKE-RESULT");
                std::array<std::uint8_t, 64 * 64 * 4> pixels{};
                glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
                if (glGetError() != GL_NO_ERROR)
                    throw core::DiagnosticError("ORDERED-SMOKE-READBACK-ORACLE");
                const bool cyan = frames % 2;
                for (unsigned i = 0; i < width * height; ++i)
                    if (pixels[i * 4] != (cyan ? 0 : 255) || pixels[i * 4 + 1] != (cyan ? 255 : 0)
                        || pixels[i * 4 + 2] != 255 || pixels[i * 4 + 3] != 255)
                        throw core::DiagnosticError("ORDERED-SMOKE-PIXELS");
                ++frames;
                workerFrames = workload.workerFrames;
            };
            for (unsigned i = 0; i < 4; ++i)
                render(64, 64);
            if (workload.ids[0] != workload.ids[1] || workload.ids[1] != workload.ids[2]
                || workload.ids[2] != workload.ids[3] || path->poolReport().hitCount < 3
                || path->poolReport().pendingResourceCount || desc.commandQuota->liveBytes())
                throw core::DiagnosticError("ORDERED-SMOKE-POOL-REUSE");
            core::requireSuccessfulResult(path->resize({48, 32}), "ORDERED-SMOKE-RESIZE");
            render(48, 32);
            render(48, 32);
            core::requireSuccessfulResult(path->setSurfaceAvailable(false), "ORDERED-SMOKE-PAUSE");
            if (path->renderFrame(workload).success)
                throw core::DiagnosticError("ORDERED-SMOKE-PAUSED-EXECUTION");
            core::requireSuccessfulResult(path->setSurfaceAvailable(true), "ORDERED-SMOKE-RESUME");
            render(48, 32);
            render(48, 32);
            core::requireSuccessfulResult(
                path->resize({64, 64}), "ORDERED-SMOKE-RESTORE-ORIGINAL-EXTENT");
            core::requireSuccessfulResult(path->resize({0, 0}), "ORDERED-SMOKE-ZERO-EXTENT");
            const auto zero = path->renderFrame(workload);
            if (zero.success || zero.workAccepted)
                throw core::DiagnosticError("ORDERED-SMOKE-ZERO-EXTENT-ADMITTED");
            core::requireSuccessfulResult(
                path->resize({64, 64}), "ORDERED-SMOKE-ZERO-EXTENT-RESTORE");
            if (orderedLossMode()) {
                if (!loseContext() || !nextFrame())
                    throw core::DiagnosticError("ORDERED-SMOKE-LOSS-INJECTION");
                const auto lost = path->renderFrame(workload);
                if (lost.success || lost.workAccepted || lost.diagnostics.empty()
                    || !execution->diagnostic(path->device()))
                    throw core::DiagnosticError("ORDERED-SMOKE-LOST-OWNER-ADMITTED");
            }
            if (orderedFaultMode()) {
                workload.onRecorded = faultOnUnbind;
                const auto failed = path->renderFrame(workload);
                if (failed.success || !failed.workAccepted || failed.presented
                    || failed.diagnostics.empty())
                    throw core::DiagnosticError("ORDERED-SMOKE-PARTIAL-ISSUE-RESULT");
                const auto retry = path->renderFrame(workload);
                if (retry.success || retry.workAccepted)
                    throw core::DiagnosticError("ORDERED-SMOKE-PARTIAL-ISSUE-RETRIED");
            }
            return true;
        } catch (const std::exception& error) {
            diagnostic = error.what();
            return false;
        }
    }

private:
    bool runDisplayTransfer(core::UniquePtr<WebGlDevice> device, double (*nextFrame)())
    {
        constexpr Extent2D extent{64, 64};
        const shader::WebGlShaderLoadBudget load{
            {4 * 1024 * 1024, 32 * 1024 * 1024, 32 * 1024 * 1024, 32}, 256, 32, 1024};
        auto artifact = shader::WebGlShaderProgramArtifact::load(
            "/artifacts/display_transfer_vertex_stream.webgl-program.yaml",
            load,
            core::makeShared<core::CpuMemoryQuota>(load.original.maxCpuMetadataBytes),
            diagnostic);
        if (!artifact)
            throw core::DiagnosticError(diagnostic);
        ShaderPackageDesc package;
        core::requireSuccessfulResult(
            populateSelectedGraphicsShaderInterface(
                *artifact->vertex().original, artifact->fragment().original.get(), package),
            "ORDERED-DISPLAY-TRANSFER-REFLECTION");
        auto createdLayout = device->createPipelineLayout(
            renderer::DisplayTransferRenderer::vertexStreamPipelineLayoutDescription());
        createdLayout.status().requireSuccess();
        auto layout = core::shareUnique(std::move(createdLayout).takeValue());
        if (const auto* id =
                device->selectPipelineInputs(layout, artifact, {1, {1, 1024, 4096}, {}}))
            throw core::DiagnosticError(id);

        core::UniquePtr<platform::RenderSystemOrderedGraphicsPath> path;

        class Workload final : public platform::OrderedGraphicsFrameWorkload {
        public:
            core::ArrayView<std::shared_ptr<RenderPipeline>> pipelines() const noexcept override
            {
                return catalog;
            }

            void build(render_graph::FrameGraph& graph, render_graph::TextureHandle canvas) override
            {
                const auto source = graph.importTextureRef(transfer.linearTarget(0));
                const auto vertices = graph.importBufferRef(transfer.vertexStream());
                const auto page = graph.importTextureRef(layerPage);
                const auto depth = graph.importTextureRef(sceneDepth);
                graph.addPass("LayerPage")
                    .writeAttachment(page,
                        ResourceState::ColorAttachment,
                        LoadOp::Clear,
                        StoreOp::Store,
                        {},
                        {128.0f / 255, 32.0f / 255, 2.0f / 255, 128.0f / 255})
                    .executeRenderPass([](render_graph::RenderPassContext&) {});
                const auto sceneVertices = graph.importBufferRef(layerVertices);
                const auto sceneCamera = graph.importBufferRef(camera);
                graph.addPass("PretransformedSurface")
                    .read(page, ResourceState::ShaderRead)
                    .access(sceneVertices,
                        {ResourceState::ShaderRead,
                            PipelineStage::VertexInput,
                            ResourceAccess::VertexAttributeRead},
                        0,
                        layerVertices->desc().sizeBytes)
                    .access(sceneCamera,
                        {ResourceState::ShaderRead,
                            PipelineStage::VertexShader,
                            ResourceAccess::ShaderRead},
                        0,
                        camera->desc().sizeBytes)
                    .writeAttachment(source,
                        ResourceState::ColorAttachment,
                        LoadOp::Clear,
                        StoreOp::Store,
                        {},
                        {0, 0, 0, 0})
                    .writeAttachment(
                        depth, ResourceState::DepthAttachment, LoadOp::Clear, StoreOp::Store)
                    .executeRenderPass([this](render_graph::RenderPassContext& context) {
                        auto& pass = context.renderPass();
                        if (prepared)
                            layerRecording.replay(pass).requireSuccess();
                        else
                            recordLayer(pass);
                    });
                graph.addPass("LinearToDisplay")
                    .read(source, ResourceState::ShaderRead)
                    .access(vertices,
                        {ResourceState::ShaderRead,
                            PipelineStage::VertexInput,
                            ResourceAccess::VertexAttributeRead},
                        0,
                        6u * sizeof(float))
                    .writeAttachment(
                        canvas, ResourceState::ColorAttachment, LoadOp::Clear, StoreOp::Store)
                    .executeRenderPass([this](render_graph::RenderPassContext& context) {
                        if (prepared)
                            displayRecording.replay(context.renderPass()).requireSuccess();
                        else
                            transfer.record(context.renderPass(), 0);
                    });
            }

            void recordLayer(RenderPassEncoder& pass)
            {
                renderer::bindRasterPipeline(pass, *catalog[0], {64, 64}).status().requireSuccess();
                pass.bindVertexBuffer(0, *layerVertices).status().requireSuccess();
                pass.bindDescriptorSet(0, *layerSet).status().requireSuccess();
                const std::array<float, 16> material{
                    1, 1, 1, 1, 0.25f, 0.25f, 0.25f, 0.4f, 0, 0, 1, 0, 0.25f, 0.25f, 0.25f, 0};
                pass.pushConstants(ShaderStage::Fragment, 0, sizeof(material), material.data())
                    .status()
                    .requireSuccess();
                pass.draw(3, 1, 0, 0).status().requireSuccess();
                auto occluded = material;
                occluded[0] = 0;
                pass.pushConstants(ShaderStage::Fragment, 0, sizeof(occluded), occluded.data())
                    .status()
                    .requireSuccess();
                pass.draw(3, 1, 3, 0).status().requireSuccess();
            }

            void prepareRecording()
            {
                if (!orderedParallelMode())
                    return;
                recordOrderedSections(
                    [&] {
                        transfer.record(displayRecording, 0);
                    },
                    [&] {
                        recordLayer(layerRecording);
                    });
                prepared = true;
            }

            PortableRenderPassCommands layerRecording{10u}, displayRecording{8u};
            bool prepared = false;
            std::array<std::shared_ptr<RenderPipeline>, 2> catalog;
            std::shared_ptr<GpuTexture> layerPage, sceneDepth;
            core::UniquePtr<GpuTextureView> layerView;
            core::UniquePtr<GpuSampler> sampler;
            std::shared_ptr<GpuBuffer> layerVertices, camera;
            core::UniquePtr<DescriptorArena> arena;
            core::UniquePtr<DescriptorSet> layerSet;
            renderer::DisplayTransferRenderer transfer;
        } workload;

        workload.transfer.createWithVertexStream(*device,
            package,
            std::move(layout),
            TextureFormat::Rgba8Unorm,
            extent,
            1,
            semantics::TextureUvYTransform::Identity);

        workload.catalog[1] = workload.transfer.pipeline();
        auto layerArtifact = shader::WebGlShaderProgramArtifact::load(
            "/artifacts/pretransformed_layer_surface.webgl-program.yaml",
            load,
            core::makeShared<core::CpuMemoryQuota>(load.original.maxCpuMetadataBytes),
            diagnostic);
        if (!layerArtifact)
            throw core::DiagnosticError(diagnostic);
        ShaderPackageDesc layerPackage;
        core::requireSuccessfulResult(
            populateSelectedGraphicsShaderInterface(*layerArtifact->vertex().original,
                layerArtifact->fragment().original.get(),
                layerPackage),
            "ORDERED-LAYER-REFLECTION");
        const auto layerLayoutDesc =
            buildPipelineLayoutDescFromShaderReflection(layerPackage.reflection);
        const auto& bindings = layerLayoutDesc.descriptorLayouts.at(0);
        const auto take = [](auto result) {
            result.status().requireSuccess();
            return std::move(result).takeValue();
        };
        auto layerLayout = core::shareUnique(take(device->createPipelineLayout(layerLayoutDesc)));
        if (const auto* id =
                device->selectPipelineInputs(layerLayout, layerArtifact, {1, {1, 1024, 4096}, {}}))
            throw core::DiagnosticError(id);
        RenderPipelineDesc layerPipeline;
        layerPipeline.layout = layerLayout.get();
        layerPipeline.vertexShader = layerPackage.entrypoints[0];
        layerPipeline.fragmentShader = layerPackage.entrypoints[1];
        layerPipeline.colorFormat = TextureFormat::Rgba8Unorm;
        layerPipeline.colorTargets.push_back({TextureFormat::Rgba8Unorm});
        layerPipeline.depthFormat = TextureFormat::Depth24Stencil8;
        layerPipeline.depthStencil.format = layerPipeline.depthFormat;
        layerPipeline.depthStencil.depthTestEnabled = true;
        layerPipeline.depthStencil.depthWriteEnabled = true;
        layerPipeline.depthStencil.depthCompare = CompareOp::Less;
        layerPipeline.dynamicViewportScissor = true;
        VertexBufferLayoutDesc stream;
        stream.strideBytes = 8 * sizeof(float);
        stream.attributes = {{0, 0, VertexFormat::Float32x3},
            {1, 12, VertexFormat::Float32x3},
            {2, 24, VertexFormat::Float32x2}};
        layerPipeline.vertexBuffers.push_back(std::move(stream));
        workload.catalog[0] = core::shareUnique(take(device->createRenderPipeline(layerPipeline)));
        const std::array<float, 48> worldTriangles{-1.5f,
            -1,
            0.25f,
            0,
            0,
            1,
            0,
            0,
            2.5f,
            -1,
            0.25f,
            0,
            0,
            1,
            2,
            0,
            -1.5f,
            3,
            0.25f,
            0,
            0,
            1,
            0,
            2,
            -1.5f,
            -1,
            0.75f,
            0,
            0,
            1,
            0,
            0,
            2.5f,
            -1,
            0.75f,
            0,
            0,
            1,
            2,
            0,
            -1.5f,
            3,
            0.75f,
            0,
            0,
            1,
            0,
            2};
        // Restore the fullscreen triangle with a non-symmetric row-major transform.
        const std::array<float, 16> camera{1, 0, 0, 0.5f, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
        workload.layerVertices = core::shareUnique(take(device->createBuffer({"LayerVertices",
            sizeof(worldTriangles),
            ResourceUsage::VertexBuffer | ResourceUsage::CopyDst,
            MemoryUsage::CpuToGpu,
            ResourceState::ShaderRead})));
        workload.camera = core::shareUnique(take(device->createBuffer({"LayerCamera",
            sizeof(camera),
            ResourceUsage::UniformBuffer | ResourceUsage::CopyDst,
            MemoryUsage::CpuToGpu,
            ResourceState::ShaderRead})));
        device->writeBuffer(*workload.layerVertices, worldTriangles.data(), sizeof(worldTriangles))
            .requireSuccess();
        device->writeBuffer(*workload.camera, camera.data(), sizeof(camera)).requireSuccess();
        workload.layerPage = core::shareUnique(take(device->createTexture({"LayerPage",
            {1, 1, 1},
            TextureFormat::Rgba8Unorm,
            TextureUsage::Sampled | TextureUsage::RenderAttachment,
            MemoryUsage::GpuOnly})));
        workload.sceneDepth = core::shareUnique(take(device->createTexture({"LayerDepth",
            {extent.width, extent.height, 1},
            TextureFormat::Depth24Stencil8,
            TextureUsage::RenderAttachment,
            MemoryUsage::GpuOnly})));
        workload.layerView = take(device->createTextureView(
            *workload.layerPage, {"LayerPage", TextureFormat::Rgba8Unorm, TextureUsage::Sampled}));
        SamplerDesc nearest;
        nearest.mipFilter = SamplerMipFilter::None;
        nearest.addressU = nearest.addressV = nearest.addressW = SamplerAddressMode::ClampToEdge;
        workload.sampler = take(device->createSampler(nearest));
        workload.arena = take(device->createDescriptorArena({"LayerMaterial", 1, 3}));
        workload.layerSet = take(workload.arena->allocateDescriptorSet({bindings.name, bindings}));
        const auto bind = [&](std::uint32_t index,
                              DescriptorType type,
                              GpuResourceId id,
                              DescriptorResourceKind kind) {
            core::requireSuccessfulResult(
                workload.layerSet->write({index, type, id, kind}), "ORDERED-LAYER-DESCRIPTOR");
        };
        bind(0,
            DescriptorType::UniformBuffer,
            workload.camera->id(),
            DescriptorResourceKind::Buffer);
        bind(1,
            DescriptorType::SampledTexture,
            workload.layerView->id(),
            DescriptorResourceKind::TextureView);
        bind(2, DescriptorType::Sampler, workload.sampler->id(), DescriptorResourceKind::Sampler);

        OrderedGraphicsExecutionRequest request;
        request.contractVersion = 1;
        request.prototypeOptIn = true;
        request.maxSubmissions = 1;
        request.maxCpuMetadataBytes = 256 * 1024;
        request.requirements = {1, 1, 64, 64, 4, 32, 32, 0, 2};
        auto createdExecution = device->createOrderedGraphicsExecution(
            request, core::makeShared<core::CpuMemoryQuota>(request.maxCpuMetadataBytes));
        createdExecution.status().requireSuccess();
        auto execution = core::shareUnique(std::move(createdExecution).takeValue());
        platform::RenderSystemOrderedGraphicsDesc desc;
        desc.contractVersion = 1;
        desc.prototypeOptIn = true;
        desc.surface = {"#canvas", extent, TextureFormat::Rgba8Unorm, 0};
        desc.commands = {5,
            true,
            3,
            3u * (64u + 64u + 16u),
            6,
            {1, true, 10, 24, 48, 256 * 1024, 64},
            2,
            4,
            3,
            12,
            1,
            1,
            1};
        desc.maxFrameCpuMetadataBytes = 4 * 1024 * 1024;
        desc.frameQuota = core::makeShared<core::CpuMemoryQuota>(desc.maxFrameCpuMetadataBytes);
        desc.commandQuota =
            core::makeShared<core::CpuMemoryQuota>(desc.commands.issue.maxCpuMetadataBytes);
        auto createdPath =
            platform::RenderSystem::createOrderedGraphicsPath(std::move(device), execution, desc);
        createdPath.status().requireSuccess();
        path = std::move(createdPath).takeValue();
        workload.prepareRecording();
        if (!nextFrame())
            throw core::DiagnosticError("ORDERED-DISPLAY-TRANSFER-RAF");
        const auto rendered = path->renderFrame(workload);
        if (!rendered.success || !rendered.presented)
            throw core::DiagnosticError(rendered.diagnostics);
        std::array<std::uint8_t, 64 * 64 * 4> pixels{};
        glReadPixels(0, 0, extent.width, extent.height, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
        if (glGetError() != GL_NO_ERROR)
            throw core::DiagnosticError("ORDERED-DISPLAY-TRANSFER-READBACK");
        // The ordered canvas contract presents to an opaque backbuffer.
        constexpr std::array<int, 4> expected{137, 71, 13, 255};
        for (std::size_t i = 0; i < pixels.size(); ++i)
            if (std::abs(static_cast<int>(pixels[i]) - expected[i % 4]) > 1)
                throw core::DiagnosticError("ORDERED-DISPLAY-TRANSFER-PIXELS");
        ++frames;
        workerFrames = workload.prepared ? 1 : 0;
        return true;
    }
};
} // namespace arp::rhi::webgl::test
