#include "core/io/filesystem_path.h"
#include "renderer/render_graph/compiled_frame_graph.h"
#include "renderer/scene_2d_pipeline.h"
#include "renderer/ui/gui_renderer.h"
#include "renderer/ui/ui_glyph_atlas.h"
#include "rhi/backends/null/null_backend.h"
#include "tests/fixtures/capability_override_device.h"
#include "tests/fixtures/shader_source_files.h"
#include "tests/fixtures/submission_outcome_queue.h"

#if defined(ARP_GUI_VULKAN_SMOKE)
#include "tests/fixtures/renderdoc_capture.h"
#include "tests/fixtures/vulkan_heap_owner_fixture.h"
#endif

#include <algorithm>
#include <array>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <limits>

namespace {
using namespace arp;
constexpr const char* publication = "prepared/gui_overlay.artifact-set.yaml";
constexpr const char* module = "prepared/gui_overlay.slang";

class Source final : public shader::ShaderArtifactSource {
public:
    explicit Source(const shader_source_fixture::Files& files) : files_(files) {}

    shader::ShaderArtifactSourceResult read(
        const std::filesystem::path& path, std::uint64_t) const override
    {
        ++reads;
        const auto name = core::FilePath::utf8(path.lexically_relative("prepared"));
        for (const auto& file : files_.files)
            if (file.path == name)
                return {file.bytes, nullptr};
        return {{}, "PREPARED-TEST-NOT-ACQUIRED"};
    }

    mutable unsigned reads = 0;

private:
    const shader_source_fixture::Files& files_;
};

struct GuiRecording {
    const rhi::GpuBuffer* indices = nullptr;
    std::array<const rhi::DescriptorSet*, 8> sets{};
    unsigned pipelines = 0u, setCount = 0u, pushes = 0u, draws = 0u;

    static void observe(void* context, const tests::CommandRecordFailure::RenderObservation& op)
    {
        auto& self = *static_cast<GuiRecording*>(context);
        using Point = tests::CommandRecordFailure::Point;
        switch (op.point) {
        case Point::RenderBegin:
            break; // Lifecycle observation; no vertex stream is introduced.
        case Point::RenderPipeline:
            assert(op.pipeline);
            ++self.pipelines;
            break;
        case Point::Index:
            assert(op.buffer && op.buffer->desc().sizeBytes == 6u * sizeof(std::uint32_t));
            self.indices = op.buffer;
            break;
        case Point::RenderDescriptor:
            assert(op.parameter == 1u && op.descriptors && self.setCount < self.sets.size());
            self.sets[self.setCount++] = op.descriptors;
            break;
        case Point::RenderPushConstants:
            assert(op.parameter == sizeof(renderer::GuiPushConstants) && op.constants);
            ++self.pushes;
            break;
        case Point::Draw:
            assert(op.indexed && op.parameter == 6u);
            ++self.draws;
            break;
        default:
            // The ordinary overlay has no uploaded/bound vertex stream.
            assert(false);
        }
    }
};

void directGuiRecording(rhi::GpuDevice& device,
    const rhi::RenderPipeline& pipeline,
    rhi::GpuTexture& target,
    const GuiRecording& original)
{
    using namespace renderer;
    using Fault = tests::CommandRecordFailure;
    assert(original.indices && original.setCount == 1u);
    const auto* atlas = original.sets[0];
    GuiDrawPlan plan;
    plan.success = true;
    plan.commands.resize(1u);
    plan.commands[0].textured = true;
    plan.commands[0].pushConstants.screenSize[0] = 320;
    plan.commands[0].pushConstants.screenSize[1] = 180;
    plan.commands[0].pushConstants.flags[0] = 1;
    GuiRhiDrawDesc draw{target, pipeline, plan, original.indices, atlas};
    const auto rejectBeforePass = [&](core::StringView diagnostic) {
        const auto submissions = device.queue().submitCount();
        auto inner = device.createCommandEncoder({"Gui.DirectPreflight"}).takeValue();
        Fault observer(device, *inner, Fault::Point::None);
        const auto result = recordGuiRhiDrawPlan(observer, draw);
        assert(!result.success && core::StringView(result.diagnostics) == diagnostic);
        assert(observer.attempts == 0u && inner->recordedCommandCount() == 0u
            && device.queue().submitCount() == submissions);
    };
    draw.atlasDescriptorSet = nullptr;
    rejectBeforePass("GUI RHI draw path requires a descriptor-backed atlas set");
    draw.atlasDescriptorSet = atlas;
    draw.indexBuffer = nullptr;
    rejectBeforePass("GUI RHI draw path requires an explicit quad index buffer");
    draw.indexBuffer = original.indices;
    plan.commands[0].externalTexture = true;
    plan.commands[0].textureResourceId = "external";
    rejectBeforePass("GUI external texture command has no unique descriptor binding");
    core::pmr::Vector<GuiExternalTextureSetBinding> bindings;
    bindings.push_back({"external", atlas});
    bindings.push_back({"external", atlas});
    draw.externalTextureSets = bindings;
    rejectBeforePass("GUI external texture resource identity is duplicated");
    bindings.pop_back();
    draw.externalTextureSets = bindings;
    bindings[0].descriptorSet = nullptr;
    rejectBeforePass(
        "GUI external texture binding requires an identity and compatible atlas descriptor set");
    bindings[0].descriptorSet = atlas;
    bindings[0].resourceId.clear();
    rejectBeforePass(
        "GUI external texture binding requires an identity and compatible atlas descriptor set");

    auto arena = device.createDescriptorArena({"Gui.ExternalArena", 2u, 4u}).takeValue();
    auto external = arena->allocateDescriptorSet({"Gui.ExternalSet", atlas->layout()}).takeValue();
    auto incompatibleLayout = atlas->layout();
    incompatibleLayout.name = "Gui.IncompatibleLayout";
    auto incompatible =
        arena->allocateDescriptorSet({"Gui.IncompatibleSet", incompatibleLayout}).takeValue();
    for (auto binding : {0u, 1u}) {
        const char* diagnostic = nullptr;
        const auto written = atlas->observeSuccessfulBindingWrite(binding, 0u, diagnostic);
        assert(written && !diagnostic && external->write(written->write()).success);
        assert(incompatible->write(written->write()).success);
    }
    bindings[0] = {"external", incompatible.get()};
    {
        const auto submissions = device.queue().submitCount();
        auto inner = device.createCommandEncoder({"Gui.ActualLayoutRefusal"}).takeValue();
        Fault observer(device, *inner, Fault::Point::None);
        GuiRecording observed;
        observer.observeRenderCommands(&observed, GuiRecording::observe);
        const auto refused = recordGuiRhiDrawPlan(observer, draw);
        assert(!refused.success && !refused.diagnostics.empty());
        assert(observed.pipelines == 1u && observed.setCount == 1u && observed.pushes == 0u
            && observed.draws == 0u);
        assert(device.queue().submitCount() == submissions);
    }
    // The descriptor borrows this list: edits after constructing draw are
    // visible during recording, without copying or extending list ownership.
    bindings[0] = {"external", external.get()};
    assert(draw.externalTextureSets.data() == bindings.data());
    plan.commands.resize(4u, plan.commands[0]);
    plan.commands.front().externalTexture = false;
    plan.commands.back().externalTexture = false;
    rhi::CommandEncoderDesc recording{"Gui.DirectExternal"};
    recording.maxRecordedCommandCount = 5u + 2u * 4u + 2u;
    recording.maxDescriptorStorageBytes = 0u;
    recording.maxIndexContentObservations = 1u;
    recording.maxIndexContentMetadataBytes =
        rhi::CommandEncoderDesc::indexContentMetadataBytesRequired(1u);
    auto encoder = device.createCommandEncoder(recording).takeValue();
    Fault observer(device, *encoder, Fault::Point::None);
    GuiRecording observed;
    observer.observeRenderCommands(&observed, GuiRecording::observe);
    assert(recordGuiRhiDrawPlan(observer, draw).success);
    assert(observed.pipelines == 1u && observed.indices == original.indices && observed.pushes == 4u
        && observed.draws == 4u && observed.setCount == 3u);
    assert(observed.sets[0] == atlas && observed.sets[1] == external.get()
        && observed.sets[2] == atlas);
    assert(encoder->recordedCommandCount() == *recording.maxRecordedCommandCount);
    auto commands = encoder->finish();
    assert(commands);
    const auto submitted = device.queue().submit(*commands.value());
    assert(submitted.success && submitted.accepted() && submitted.completion()
        && submitted.completion()->kind() == rhi::GpuCompletionKind::Validator
        && submitted.completion()->completed());
}

void guiSubmissionFailures(rhi::GpuDevice& device, const renderer::GuiRendererDesc& desc)
{
    tests::SubmissionOutcomeQueue queue(device.queue());
    tests::CapabilityOverrideDevice proxy(device, nullptr);
    proxy.overrideQueue(&queue);
    renderer::GuiRenderer gui(proxy);
    const auto before = device.memoryStats();
    for (auto accepted : {false, true}) {
        queue.reject = !accepted;
        queue.failAfterAcceptance = accepted;
        const auto submissions = device.queue().submitCount();
        const auto failed = gui.create(desc);
        assert(!failed.success && !gui.graphicsPipeline());
        assert(failed.diagnostics
            == (accepted ? "test-post-submit-report-failed" : "test-submit-rejected"));
        assert(device.queue().submitCount() == submissions + unsigned(accepted));
        // Null is a synchronous validator here, not native pending evidence.
        assert(device.memoryStats().liveResourceCount == before.liveResourceCount
            && device.memoryStats().allocatedBytes == before.allocatedBytes);
    }
    queue.reject = queue.failAfterAcceptance = false;
    assert(gui.create(desc).success);
    core::pmr::Vector<renderer::ui::GlyphAtlasUploadSchedule> uploads;
    renderer::ui::GlyphAtlasUploadSchedule upload;
    upload.atlasRect = arp::ui::LayoutRect::fromOriginSize(0, 0, 1, 1);
    uploads.push_back(upload);
    for (auto accepted : {false, true}) {
        queue.reject = !accepted;
        queue.failAfterAcceptance = accepted;
        const auto submissions = device.queue().submitCount();
        const auto failed = gui.updateAtlasTexture(desc.atlasTexture, uploads);
        assert(!failed.success
            && failed.diagnostics
                == (accepted ? "test-post-submit-report-failed" : "test-submit-rejected"));
        assert(device.queue().submitCount() == submissions + unsigned(accepted));
        queue.reject = queue.failAfterAcceptance = false;
        assert(gui.updateAtlasTexture(desc.atlasTexture, uploads).success);
    }
    assert(gui.onResize({640, 360}).success);
    assert(gui.onDeviceLost().success && !gui.graphicsPipeline());
    assert(gui.recoverFromDeviceLost(desc).success && gui.graphicsPipeline());
}

void guiLifecycleContracts(rhi::GpuDevice& device, const renderer::GuiRendererDesc& desc)
{
    renderer::GuiRenderer gui(device);
    assert(gui.create(desc).success && gui.graphicsPipeline());
    gui.beginFrameTelemetry();
    const auto initial = gui.passTelemetry();
    assert(!initial.requested && !initial.recorded && initial.atlasReady
        && initial.commandCount == 0u);
    {
        render_graph::FrameGraph graph(device);
        auto pass = graph.addPass("MissingExternal");
        renderer::GuiExternalTextureSetBinding missing;
        missing.resourceId = "unbound";
        const auto refused = gui.declareGraphInputs(graph, pass, {&missing, 1});
        assert(!refused.success && refused.diagnostics == "GUI-GRAPH-EXTERNAL-BINDING");
    }
    {
        renderer::GuiExternalImage first, second;
        const auto makeImage = [&](renderer::GuiExternalImage& image) {
            auto texture = core::shareUnique(device
                    .createTexture({"Gui.External",
                        {2, 2, 1},
                        rhi::TextureFormat::Rgba8Unorm,
                        rhi::TextureUsage::Sampled,
                        rhi::MemoryUsage::GpuOnly,
                        rhi::ResourceState::ShaderRead})
                    .takeValue());
            assert(image.create(device, texture, rhi::SamplerFilter::Linear).success);
        };
        makeImage(first);
        makeImage(second);
        const auto other = second.binding("other");
        core::pmr::Vector<renderer::GuiExternalTextureSetBinding> images;
        images.push_back(first.binding("icon"));
        render_graph::FrameGraph graph(device);
        auto pass = graph.addPass("ExternalIdentity");
        images[0].sampledTexture = other.sampledTexture;
        assert(
            gui.declareGraphInputs(graph, pass, images).diagnostics == "GUI-GRAPH-EXTERNAL-PARENT");
        images[0] = first.binding("icon");
        images[0].descriptorSet = other.descriptorSet;
        assert(
            gui.declareGraphInputs(graph, pass, images).diagnostics == "GUI-GRAPH-EXTERNAL-VIEW");
        images[0] = first.binding("icon");
        assert(gui.declareGraphInputs(graph, pass, images).success);
        pass.externalSideEffects().execute([&](render_graph::RenderContext& context) {
            assert(context.readsFragmentTexture(*images[0].sampledTexture));
            images[0] = other;
            const auto result = gui.recordPassWithExternalTextures(context, {}, {}, images);
            assert(result.diagnostics == "GUI-GRAPH-EXTERNAL-UNDECLARED");
        });
        graph.execute();
        assert(images[0].resourceId == "other");
    }
    for (bool enabled : {false, true}) {
        render_graph::FrameGraph graph(device);
        graph.setPassCullingEnabled(false);
        const auto target = graph.importTexture(device
                .createTexture({"GuiBackbuffer",
                    {desc.extent.width, desc.extent.height, 1},
                    desc.colorFormat,
                    rhi::TextureUsage::RenderAttachment,
                    rhi::MemoryUsage::GpuOnly,
                    rhi::ResourceState::Present})
                .takeValue());
        renderer::Scene2DRenderPipeline pipeline({});
        renderer::RenderPipelineFrameFeatures features;
        features.guiInputs = &gui;
        if (enabled)
            features.gui = [](render_graph::RenderContext&) {};
        assert(pipeline.composeGraph(graph, target, {}, std::move(features)).success);
        const auto compiled = graph.compile();
        unsigned indexReads = 0, atlasReads = 0;
        for (const auto& use : compiled.passResourceUses().front()) {
            if (use.access != render_graph::ResourceAccess::Read
                || use.state != rhi::ResourceState::ShaderRead)
                continue;
            assert(compiled.passes().front().name == "Gui");
            if (use.kind == render_graph::ResourceKind::Buffer) {
                assert(use.resourceAccess == rhi::ResourceAccess::IndexRead);
                assert(use.stages == rhi::PipelineStage::VertexInput && use.bufferSize);
                ++indexReads;
            } else {
                assert(use.resourceAccess == rhi::ResourceAccess::ShaderRead);
                assert(use.stages == rhi::PipelineStage::FragmentShader);
                ++atlasReads;
            }
        }
        assert(indexReads == unsigned(enabled) && atlasReads == unsigned(enabled));
    }

    core::pmr::Vector<renderer::ui::GlyphAtlasUploadSchedule> uploads;
    uploads.emplace_back();
    uploads[0].atlasRect = ui::LayoutRect::fromOriginSize(0, 0, 2, 1);
    assert(!gui.updateAtlasTexture(desc.atlasTexture, uploads).success);
    auto& rectangle = uploads[0].atlasRect;
    rectangle = ui::LayoutRect::fromOriginSize(0, 0, 1, 1);
    for (auto* field : {&rectangle.x, &rectangle.y, &rectangle.width, &rectangle.height}) {
        const auto original = *field;
        for (auto invalid : {-1.0f,
                 0.5f,
                 std::numeric_limits<float>::quiet_NaN(),
                 std::numeric_limits<float>::infinity(),
                 static_cast<float>(UINT32_MAX)}) {
            *field = invalid;
            const auto rejected = gui.updateAtlasTexture(desc.atlasTexture, uploads);
            assert(!rejected.success && rejected.diagnostics == "RHI-SAMPLED-UPDATE-REGION");
        }
        *field = original;
    }
    assert(gui.updateAtlasTexture(desc.atlasTexture, uploads).success);
    rectangle.width = 0;
    const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
    assert(gui.updateAtlasTexture(desc.atlasTexture, uploads).success);
    assert(core::defaultCpuAllocator().stats().allocationCount == allocations);
    uploads.clear();
    assert(gui.updateAtlasTexture(desc.atlasTexture, uploads).success);
    auto batch = desc;
    batch.atlasTexture.extent = {4, 3};
    batch.atlasTexture.rgba8.assign(48, 255);
    renderer::GuiRenderer regions(device);
    assert(regions.create(batch).success);
    uploads.resize(3);
    uploads[0].atlasRect = ui::LayoutRect::fromOriginSize(1, 1, 2, 2);
    uploads[1].atlasRect = ui::LayoutRect::fromOriginSize(0, 0, 0, 1);
    uploads[2].atlasRect = ui::LayoutRect::fromOriginSize(3, 0, 2, 1);
    const auto beforeBatch = device.queue().submitCount();
    assert(!regions.updateAtlasTexture(batch.atlasTexture, uploads).success);
    assert(device.queue().submitCount() == beforeBatch);
    uploads[2].atlasRect.width = 1;
    assert(regions.updateAtlasTexture(batch.atlasTexture, uploads).success);
    assert(regions.updateAtlasTexture(batch.atlasTexture, uploads).success);
    assert(device.queue().submitCount() == beforeBatch + 2);
    uploads.clear();
    auto atlas = desc.atlasTexture;
    atlas.extent = {2, 2};
    atlas.rgba8.assign(16, 255);
    assert(!gui.updateAtlasTexture(atlas, uploads).success);
    atlas.extent = {0x80000000u, 0x80000000u};
    assert(!atlas.valid());

    const auto submissions = device.queue().submitCount();
    const auto memory = device.memoryStats();
    for (const auto extent : {rhi::Extent2D{640, 360}, {320, 180}, {640, 480}}) {
        assert(gui.onResize(extent).success && gui.graphicsPipeline());
        const auto telemetry = gui.recoveryTelemetry();
        assert(telemetry.reason == "onResize" && telemetry.reconstructedResources == 1u);
        assert(device.queue().submitCount() == submissions);
        assert(device.memoryStats().allocatedBytes == memory.allocatedBytes
            && device.memoryStats().liveResourceCount == memory.liveResourceCount);
    }
    assert(gui.onDeviceLost().success && !gui.graphicsPipeline());
    const auto lost = gui.recoveryTelemetry();
    assert(lost.reason == "onDeviceLost" && lost.droppedWork == 1u
        && lost.reconstructedResources == 0u);
    assert(!gui.onResize({320, 180}).success && !gui.graphicsPipeline());
    assert(device.queue().submitCount() == submissions);
    auto missing = desc;
    missing.atlasTexture.rgba8.clear();
    assert(!gui.recoverFromDeviceLost(missing).success && !gui.graphicsPipeline());
    for (unsigned retry = 0; retry < 2; ++retry) {
        assert(gui.recoverFromDeviceLost(desc).success && gui.graphicsPipeline());
        const auto recovered = gui.recoveryTelemetry();
        assert(recovered.reason == "recoverFromDeviceLost" && recovered.reconstructedResources == 1u
            && recovered.droppedWork == 0u);
        assert(device.memoryStats().allocatedBytes == memory.allocatedBytes
            && device.memoryStats().liveResourceCount == memory.liveResourceCount);
    }
}

void cycle(const shader_source_fixture::Files& files)
{
    Source source(files);
    core::pmr::String diagnostic;
    shader::GeneratedShaderArtifactSetBudget budget{
        4 * 1024 * 1024, 16 * 1024 * 1024, 16 * 1024 * 1024, 32, 8, &source};
    auto owner = shader::GeneratedShaderArtifactSet::load(publication,
        budget,
        core::makeShared<core::CpuMemoryQuota>(budget.maxCpuMetadataBytes),
        diagnostic);
    if (!owner)
        std::fprintf(stderr, "%s\n", diagnostic.c_str());
    assert(owner && source.reads > 1);
    const auto reads = source.reads;
    renderer::ShaderPackagePreparationDesc preparation;
    preparation.publication = publication;
    preparation.prepared = owner;
    rhi::ShaderPackageDesc package;
    assert(renderer::detail::prepareGraphicsShaderPackage(
        package, "PreparedGui", module, sizeof(renderer::GuiPushConstants), preparation)
            .success);
    assert(package.generatedArtifactSet == owner && package.generatedReflectionHydrated);
    const auto hash = rhi::stableShaderPackageHash(package);
    auto invalid = preparation;
    invalid.prepared.reset();
    assert(!renderer::detail::prepareGraphicsShaderPackage(package, "Missing", module, 64, invalid)
            .success);
    assert(rhi::stableShaderPackageHash(package) == hash);
    invalid = preparation;
    invalid.publication.clear();
    assert(!renderer::detail::prepareGraphicsShaderPackage(package, "Missing", module, 64, invalid)
            .success);
    invalid = preparation;
    invalid.budget.source = &source;
    assert(
        !renderer::detail::prepareGraphicsShaderPackage(package, "Ambiguous", module, 64, invalid)
            .success);
    invalid = preparation;
    invalid.publication = "other/gui_overlay.artifact-set.yaml";
    assert(!renderer::detail::prepareGraphicsShaderPackage(package, "Wrong", module, 64, invalid)
            .success);
    assert(!renderer::detail::prepareGraphicsShaderPackage(
        package, "Wrong", "prepared/wrong.slang", 64, preparation)
            .success);
    invalid = preparation;
    invalid.prepared =
        core::SharedPtr<const shader::GeneratedShaderArtifactSet>(owner.get(), [](const auto*) {});
    assert(!renderer::detail::prepareGraphicsShaderPackage(package, "Forged", module, 64, invalid)
            .success);
    assert(rhi::stableShaderPackageHash(package) == hash && source.reads == reads);

    auto device = rhi::createNullDevice();
    renderer::GuiRendererDesc desc;
    desc.shaderPath = module;
    desc.colorFormat = rhi::TextureFormat::Rgba8Unorm;
    desc.extent = {320, 180};
    desc.shaderPublication = publication;
    desc.preparedShaderArtifacts = owner;
    desc.hasAtlasTexture = true;
    desc.atlasTexture.resourceId = "PreparedGui.ExplicitWhite";
    desc.atlasTexture.extent = {1, 1};
    desc.atlasTexture.rgba8 = {255, 255, 255, 255};
    guiLifecycleContracts(*device, desc);
    {
        tests::CapabilityOverrideDevice proxy(*device, nullptr);
        proxy.observeDescriptorWrites();
        for (const auto* label : {"GuiRhiPipeline",
                 "GuiQuadIndices",
                 "GuiDescriptorArena",
                 "PreparedGui.ExplicitWhite",
                 "GuiFallbackAtlasView",
                 "GuiFallbackAtlasSampler"}) {
            const auto before = device->memoryStats();
            renderer::GuiRenderer candidate(proxy);
            proxy.failObjectCreation(label);
            const auto refused = candidate.create(desc);
            assert(!refused.success && refused.diagnostics == "TEST-OBJECT-CREATE-FAILED");
            assert(!candidate.graphicsPipeline() && proxy.objectCreationsAfterFailure() == 0u);
            assert(device->memoryStats().allocatedBytes == before.allocatedBytes
                && device->memoryStats().liveResourceCount == before.liveResourceCount);
            proxy.failObjectCreation({});
            const auto retried = candidate.create(desc);
            if (!retried.success)
                std::fprintf(stderr,
                    "GUI creation retry after %s: %s\n",
                    label,
                    retried.diagnostics.c_str());
            assert(retried.success && candidate.graphicsPipeline());
        }
        for (const auto binding : {0u, 1u}) {
            const auto before = device->memoryStats();
            renderer::GuiRenderer candidate(proxy);
            proxy.failDescriptorWrites(binding);
            const auto refused = candidate.create(desc);
            assert(!refused.success && refused.diagnostics == "TEST-DESCRIPTOR-WRITE-FAILED");
            assert(!candidate.graphicsPipeline());
            assert(device->memoryStats().allocatedBytes == before.allocatedBytes
                && device->memoryStats().liveResourceCount == before.liveResourceCount);
            proxy.failDescriptorWrites();
            assert(candidate.create(desc).success);
        }
        renderer::GuiRenderer candidate(proxy);
        proxy.failCommandEncoderCreation(true);
        const auto refused = candidate.create(desc);
        assert(!refused.success && refused.diagnostics == "TEST-COMMAND-ENCODER-CREATE");
        assert(!candidate.graphicsPipeline());
        proxy.failCommandEncoderCreation(false);
        assert(candidate.create(desc).success);
        const auto* pipeline = candidate.graphicsPipeline();
        const auto submissions = device->queue().submitCount();
        const auto memory = device->memoryStats();
        proxy.failObjectCreation("GuiRhiPipeline");
        const auto resizeFailed = candidate.onResize({640, 360});
        assert(!resizeFailed.success && resizeFailed.diagnostics == "TEST-OBJECT-CREATE-FAILED");
        assert(candidate.graphicsPipeline() == pipeline);
        assert(device->memoryStats().allocatedBytes == memory.allocatedBytes
            && device->memoryStats().liveResourceCount == memory.liveResourceCount);
        proxy.failObjectCreation({});
        assert(!candidate.onResize({0, 360}).success && candidate.graphicsPipeline() == pipeline);
        assert(candidate.onResize({640, 360}).success && candidate.graphicsPipeline() != pipeline);
        assert(device->queue().submitCount() == submissions);
        assert(candidate.onDeviceLost().success);
        assert(!candidate.onResize({320, 180}).success && !candidate.graphicsPipeline());
        assert(device->queue().submitCount() == submissions);
    }
    renderer::GuiRenderer gui(*device);
    auto rejected = desc;
    rejected.preparedShaderArtifacts.reset();
    const auto before = device->memoryStats();
    assert(!gui.create(rejected).success && !gui.graphicsPipeline());
    assert(device->memoryStats().liveResourceCount == before.liveResourceCount
        && device->memoryStats().allocatedBytes == before.allocatedBytes);
    rejected = desc;
    rejected.shaderPublication.clear();
    assert(!gui.create(rejected).success && !gui.graphicsPipeline());
    auto result = gui.create(desc);
    if (!result.success)
        std::fprintf(stderr, "GUI prepared: %s\n", result.diagnostics.c_str());
    assert(result.success && gui.graphicsPipeline());
    assert(gui.graphicsPipeline()->shaderReflection().sourceSha256
        == owner->module().reflection.sourceSha256);
    assert(gui.onResize({640, 360}).success);
    assert(gui.onDeviceLost().success);
    assert(gui.recoverFromDeviceLost(desc).success);
    auto target = device
                      ->createTexture({"PreparedGui.HiddenTarget",
                          {320, 180, 1},
                          rhi::TextureFormat::Rgba8Unorm,
                          rhi::TextureUsage::RenderAttachment,
                          rhi::MemoryUsage::GpuOnly,
                          rhi::ResourceState::ColorAttachment})
                      .takeValue();
    assert(target);
    renderer::RenderFrameContext frame;
    frame.frame.success = true;
    frame.colorTexture = target.get();
    frame.colorTarget.extent = desc.extent;
    frame.colorTarget.format = desc.colorFormat;
    frame.colorTarget.finalState = rhi::ResourceState::ColorAttachment;
    core::pmr::Vector<renderer::ui::UiDrawCommand> commands;
    renderer::ui::UiDrawCommand box;
    box.rect = box.clipRect = {0, 0, 100, 60};
    commands.push_back(std::move(box));
    const auto guiBudget = [&](const char* label) {
        rhi::CommandEncoderDesc budget{label};
        budget.maxVertexBufferSlots = 0u;
        budget.maxResourceOwners = 6u; // Target, pipeline, index, view/parent and sampler.
        budget.maxDescriptorStorageBytes = 0u;
        budget.maxRecordedCommandCount = 5u + 2u * commands.size();
        budget.maxIndexContentObservations = 1u;
        budget.maxIndexContentMetadataBytes =
            rhi::CommandEncoderDesc::indexContentMetadataBytesRequired(1u);
        return budget;
    };
    using Fault = tests::CommandRecordFailure;
    unsigned expectedAttempts = 0u;
    for (auto point : {Fault::Point::RenderBegin,
             Fault::Point::RenderPipeline,
             Fault::Point::RenderDescriptor,
             Fault::Point::Index,
             Fault::Point::RenderPushConstants,
             Fault::Point::Draw,
             Fault::Point::RenderEnd}) {
        ++expectedAttempts;
        const auto submissions = device->queue().submitCount();
        {
            auto inner = device->createCommandEncoder(guiBudget("PreparedGui.Refusal")).takeValue();
            Fault fault(*device, *inner, point);
            const auto refused = gui.recordUiCommands(fault, frame, commands);
            assert(!refused.success && refused.diagnostics == "TEST-GRAPHICS-RECORD-FIRST-FAILURE");
            assert(fault.failed && fault.attempts == expectedAttempts);
            assert(device->queue().submitCount() == submissions);
        }
        auto retry = device->createCommandEncoder(guiBudget("PreparedGui.Retry")).takeValue();
        assert(gui.recordUiCommands(*retry, frame, commands).success && retry->finish());
        assert(device->queue().submitCount() == submissions && source.reads == reads);
    }
    const auto previousCommands = gui.passTelemetry().commandCount;
    auto encoder = device->createCommandEncoder(guiBudget("PreparedGui.HiddenFrame")).takeValue();
    assert(encoder);
    Fault observer(*device, *encoder, Fault::Point::None);
    GuiRecording observed;
    observer.observeRenderCommands(&observed, GuiRecording::observe);
    result = gui.recordUiCommands(observer, frame, commands);
    if (!result.success)
        std::fprintf(stderr, "GUI record: %s\n", result.diagnostics.c_str());
    assert(result.success);
    assert(observed.pipelines == 1u && observed.indices && observed.setCount == 1u
        && observed.pushes == commands.size() && observed.draws == commands.size());
    assert(encoder->recordedCommandCount() == 5u + 2u * commands.size());
    auto buffer = encoder->finish();
    assert(buffer && device->queue().submit(*buffer.value()).success);
    assert(
        gui.passTelemetry().recorded && gui.passTelemetry().commandCount == previousCommands + 1u);
    directGuiRecording(*device, *gui.graphicsPipeline(), *target, observed);
    guiSubmissionFailures(*device, desc);
    assert(source.reads == reads);
}
#if defined(ARP_GUI_VULKAN_SMOKE)
int nativeGuiCustody(const shader_source_fixture::Files& files)
{
    using namespace rhi_vulkan;
    tests::VulkanHeadlessRuntime native;
    if (!native.runtime() || !native.runtime()->valid())
        return 77;
    Source source(files);
    core::pmr::String diagnostic;
    shader::GeneratedShaderArtifactSetBudget artifactBudget{
        4 * 1024 * 1024, 16 * 1024 * 1024, 16 * 1024 * 1024, 32, 8, &source};
    auto artifacts = shader::GeneratedShaderArtifactSet::load(publication,
        artifactBudget,
        core::makeShared<core::CpuMemoryQuota>(artifactBudget.maxCpuMetadataBytes),
        diagnostic);
    assert(artifacts);
    const auto reads = source.reads;
    // Initial atlas, one dynamic update and the resized atlas may coexist.
    // Every request is one aligned RGBA8 row; no frame-number retirement.
    constexpr auto row = rhi::kTextureUploadRowPitchAlignment;
    const rhi::semantics::UploadStagingBudgetV1 uploads{1, row, row, 3, 3 * row, row};
    const rhi::semantics::UploadStagingMetadataBudget metadata{1, 64 * 1024};
    auto device = tests::VulkanHeapOwnerFixture::makeDevice(
        native.runtime(), false, 64 * 1024 * 1024, nullptr, &uploads, &metadata);
    tests::SubmissionOutcomeQueue queue(device->queue());
    tests::CapabilityOverrideDevice observed(*device, nullptr);
    observed.overrideQueue(&queue);
    tests::RenderDocCaptureScope capture;
    for (const bool reportFailure : {false, true}) {
        auto timeline = device->createTimelineSemaphore(0).takeValue();
        core::SharedPtr<const rhi::GpuCompletion> completion;
        using Owners = std::array<std::weak_ptr<VulkanRhiNativeResourcePayload>, 4>;
        Owners owners;
        bool pending = false;
        bool rebuilt = false;
        bool reset = false;
        {
            renderer::GuiRenderer gui(observed);
            renderer::GuiRendererDesc desc;
            desc.shaderPath = module;
            desc.shaderPublication = publication;
            desc.preparedShaderArtifacts = artifacts;
            desc.extent = {320, 180};
            desc.colorFormat = rhi::TextureFormat::Rgba8Unorm;
            desc.hasAtlasTexture = true;
            desc.atlasTexture.resourceId = "PreparedGui.NativeWhite";
            desc.atlasTexture.extent = {2, 1};
            desc.atlasTexture.rgba8 = {255, 255, 255, 255, 0, 0, 0, 0};
            assert(gui.create(desc).success);
            // Only the second texel changes. Replay must retain the white origin.
            desc.atlasTexture.rgba8 = {0, 0, 0, 0, 31, 97, 173, 211};
            core::pmr::Vector<renderer::ui::GlyphAtlasUploadSchedule> updates;
            renderer::ui::GlyphAtlasUploadSchedule update;
            update.atlasRect = arp::ui::LayoutRect::fromOriginSize(1, 0, 1, 1);
            updates.push_back(update);
            assert(gui.updateAtlasTexture(desc.atlasTexture, updates).success);
            auto target = device
                              ->createTexture({"PreparedGui.NativeTarget",
                                  {desc.extent.width, desc.extent.height, 1},
                                  desc.colorFormat,
                                  rhi::TextureUsage::RenderAttachment,
                                  rhi::MemoryUsage::GpuOnly,
                                  rhi::ResourceState::Undefined})
                              .takeValue();
            owners[0] = vulkanRhiNativePayload(*target);
            rhi::CommandEncoderDesc budget{"PreparedGui.NativeCustody"};
            // Target, pipeline, indices, atlas view/parent and sampler.
            budget.maxResourceOwners = 6;
            budget.maxDescriptorStorageBytes = 0;
            budget.maxIndexContentObservations = 1;
            budget.maxIndexContentMetadataBytes =
                rhi::CommandEncoderDesc::indexContentMetadataBytesRequired(1);
            // Transition, clear begin/end, GUI begin/end + pipeline/set/index
            // and one push/draw. The ordinary GUI shader has no vertex stream.
            budget.maxRecordedCommandCount = 1 + 2 + 5 + 2;
            auto inner = device->createCommandEncoder(budget).takeValue();
            tests::CommandRecordFailure recording(
                *device, *inner, tests::CommandRecordFailure::Point::None);
            assert(recording
                    .transition(
                        *target, rhi::ResourceState::Undefined, rhi::ResourceState::ColorAttachment)
                    .ok());
            rhi::RenderPassDesc clear;
            clear.colorAttachments.push_back({target->desc().label,
                target->id(),
                target->desc().format,
                rhi::LoadOp::Clear,
                rhi::StoreOp::Store});
            auto cleared = recording.beginRenderPass(clear);
            assert(cleared && cleared.value()->end().ok());
            std::move(cleared).takeValue().reset();
            recording.observeRenderCommands(&owners,
                [](void* context, const tests::CommandRecordFailure::RenderObservation& event) {
                    using Point = tests::CommandRecordFailure::Point;
                    auto& owners = *static_cast<Owners*>(context);
                    if (event.point == Point::RenderPipeline)
                        owners[1] = vulkanRhiNativePayload(*event.pipeline);
                    else if (event.point == Point::Index)
                        owners[2] = vulkanRhiNativePayload(*event.buffer);
                    else if (event.point == Point::RenderDescriptor)
                        owners[3] = vulkanRhiNativePayload(*event.descriptors);
                });
            renderer::RenderFrameContext frame;
            frame.frame.success = true;
            frame.colorTexture = target.get();
            frame.colorTarget.extent = desc.extent;
            frame.colorTarget.format = desc.colorFormat;
            frame.colorTarget.finalState = rhi::ResourceState::ColorAttachment;
            core::pmr::Vector<renderer::ui::UiDrawCommand> draws;
            renderer::ui::UiDrawCommand box;
            box.rect = box.clipRect = {0, 0, 100, 60};
            draws.push_back(std::move(box));
            const auto guiResult = gui.recordUiCommands(recording, frame, draws);
            if (!guiResult.success)
                std::fprintf(stderr, "GUI native recording: %s\n", guiResult.diagnostics.c_str());
            assert(guiResult.success);
            assert(inner->recordedCommandCount() == *budget.maxRecordedCommandCount);
            auto commands = recording.finish();
            assert(commands);
            queue.failAfterAcceptance = reportFailure;
            const auto submitted =
                queue.submit(*commands.value(), timeline.get(), 1, nullptr, 0, nullptr);
            assert(submitted.accepted() && submitted.ok() == !reportFailure);
            if (reportFailure)
                assert(submitted.status().diagnosticIdView() == "test-post-submit-report-failed");
            completion = submitted.completion();
            assert(completion && completion->kind() == rhi::GpuCompletionKind::Native);
            pending = completion->poll().state == rhi::GpuCompletionState::Pending;
            queue.failAfterAcceptance = false;
            // Rebuild and reset the actual renderer before unblocking old work.
            // Neither event may retire payloads owned by the pending draw.
            const auto submissions = device->queue().submitCount();
            rebuilt = gui.onResize({640, 360}).success;
            assert(device->queue().submitCount() == submissions);
            reset = gui.onDeviceLost().success;
        }
        const auto retained = std::all_of(owners.begin(), owners.end(), [](const auto& owner) {
            return !owner.expired();
        });
        timeline->signal(1).requireSuccess();
        const auto waited = completion->wait();
        assert(waited.ok() && pending && rebuilt && reset && retained && completion->completed());
        assert(std::all_of(owners.begin(), owners.end(), [](const auto& owner) {
            return owner.expired();
        }));
        assert(source.reads == reads);
    }
    std::puts(
        "GUI Vulkan custody: atlas updates and resize/reset preserve pending native draw owners");
    return 0;
}
#endif
} // namespace

int main(int argc, char** argv)
{
    const auto layout = renderer::detail::guiPipelineLayoutDesc();
    assert(layout.pushConstantRanges.size() == 1u);
    assert(layout.pushConstantRanges[0].stages
        == (rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment));
    assert(layout.pushConstantRanges[0].offsetBytes == 0u);
    assert(layout.pushConstantRanges[0].sizeBytes == sizeof(renderer::GuiPushConstants));
    assert(argc >= 2);
    shader_source_fixture::Files files(argv[1], 4 * 1024 * 1024, 32);
    // The fixture's source callback is the only reader of this deliberately
    // absent logical directory. GUI and resize cannot resolve a local file.
    assert(!std::filesystem::exists(module));
#if defined(ARP_GUI_VULKAN_SMOKE)
    if (argc == 3 && std::strcmp(argv[2], "--vulkan") == 0)
        return nativeGuiCustody(files);
#endif
    cycle(files);
    const auto before = core::defaultCpuAllocator().stats();
    for (unsigned i = 0; i < (argc > 2 ? 20u : 1u); ++i)
        cycle(files);
    const auto after = core::defaultCpuAllocator().stats();
    assert(before.liveBytes == after.liveBytes
        && before.allocationCount - before.deallocationCount
            == after.allocationCount - after.deallocationCount);
    std::puts(
        "Prepared renderer/GUI source-only, atomic failure, Null pipeline, resize/recovery: PASS");
}
