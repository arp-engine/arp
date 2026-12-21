#include "3d/camera_parameters.h"
#include "renderer/render_graph/compiled_frame_graph.h"
#include "rhi/backends/null/null_backend.h"
#include "tests/fixtures/capability_override_device.h"
#include "tests/fixtures/prepared_particle_input.h"
#include "tests/fixtures/submission_outcome_queue.h"

#if defined(ARP_PARTICLE_VULKAN_SMOKE)
#include "tests/fixtures/renderdoc_capture.h"
#include "tests/fixtures/vulkan_heap_owner_fixture.h"
#endif

#include <algorithm>
#include <array>
#include <cassert>
#include <cstdio>
#include <cstring>

// Actual Null commands through production preparation and prepared-only recording.
// This is validator evidence, not native output or swapchain certification.
namespace {
using namespace arp;
using namespace arp::renderer;
constexpr std::uint32_t kWidth = 320, kHeight = 180;

ParticleRendererDesc rendererDesc()
{
    ParticleRendererDesc desc;
    desc.shaderPath = ARP_SHADER_DIR "/particles.slang";
    desc.trailBeamShaderPath = ARP_SHADER_DIR "/trail_beam.slang";
    desc.meshParticleShaderPath = ARP_SHADER_DIR "/mesh_particle.slang";
    desc.colorFormat = rhi::TextureFormat::Bgra8Unorm;
    desc.extent = {kWidth, kHeight};
    desc.maxParticles = 64;
    return desc;
}

SceneConstants makeScene()
{
    core::Camera camera;
    camera.setPerspective(60, float(kWidth) / kHeight, 0.1f, 100);
    auto scene =
        SceneConstants::fromCameraValues(camera.position, camera.nearPlane, camera.farPlane);
    // Camera values are copied; projection is an explicit caller contract.
    const auto view = core::lookAt(camera.position, {0, 0, -1});
    const auto projection = core::perspective(
        camera.verticalFovDegrees, camera.aspectRatio, camera.nearPlane, camera.farPlane);
    scene.setViewProjection(core::multiply(projection, view));
    const auto clip = core::transformPoint(core::multiply(projection, view), {0, 0, -4});
    assert(clip.x == 0 && clip.y == 0 && clip.z > 0 && clip.z < 1);
    return scene;
}

core::pmr::Vector<ParticleInstance> instances(ParticleVisualFamily family, bool textured = false)
{
    ParticleInstance value;
    value.position = {0, 0, -4};
    value.color = {1, 0.6f, 0.2f, 0.8f};
    value.size = 0.5f;
    value.lifetimeSeconds = 1;
    value.visualFamily = family;
    value.isTextured = textured;
    if (family == ParticleVisualFamily::MeshParticle)
        value.meshAssetId = "debris_rock";
    core::pmr::Vector<ParticleInstance> result{value};
    if (family == ParticleVisualFamily::Trail || family == ParticleVisualFamily::Beam) {
        value.position.x = 1;
        value.trailIndex = 1;
        result.push_back(value);
    }
    return result;
}

core::UniquePtr<rhi::GpuTexture> colorTarget(rhi::GpuDevice& device)
{
    return device
        .createTexture({"PreparedParticleSmoke.Target",
            {kWidth, kHeight, 1},
            rhi::TextureFormat::Bgra8Unorm,
            rhi::TextureUsage::RenderAttachment,
            rhi::MemoryUsage::GpuOnly,
            rhi::ResourceState::ColorAttachment})
        .takeValue();
}

RenderFrameContext frameContext(rhi::GpuTexture& color)
{
    RenderFrameContext frame;
    frame.frame.success = true;
    frame.colorTexture = &color;
    frame.colorTarget.extent = {kWidth, kHeight};
    frame.colorTarget.format = color.desc().format;
    frame.colorTarget.finalState = rhi::ResourceState::ColorAttachment;
    return frame;
}

core::UniquePtr<rhi::CommandEncoder> encoder(rhi::GpuDevice& device)
{
    rhi::CommandEncoderDesc desc{"PreparedParticleSmoke"};
    desc.maxVertexBufferSlots = 1;
    desc.maxIndexContentObservations = 1;
    desc.maxIndexContentMetadataBytes =
        rhi::CommandEncoderDesc::indexContentMetadataBytesRequired(1);
    return device.createCommandEncoder(desc).takeValue();
}

PreparedParticleFrame prepare(ParticleRenderer& renderer,
    ParticleVisualFamily family,
    bool textured = false,
    const core::SharedPtr<rhi::GpuTexture>& depth = {})
{
    auto values = instances(family, textured);
    if (depth)
        values[0].depthFadeEnabled = true;
    // Owning input survives destruction of this helper's registry and source.
    auto input = tests::particleTestInput(
        values, makeScene(), textured ? tests::particleTestImage() : nullptr);
    PreparedParticleFrame prepared;
    const auto result =
        renderer.prepareFrame(input, tests::particlePreparationBudget(), prepared, depth);
    if (!result.success)
        std::fprintf(stderr, "Particle prepare failed: %s\n", result.diagnostics.c_str());
    assert(result.success && prepared.valid());
    return prepared;
}

void testPreparedFamiliesAndBindings()
{
    auto device = rhi::createNullDevice();
    tests::CapabilityOverrideDevice observed(*device, nullptr);
    observed.observeDescriptorWrites();
    ParticleRenderer renderer(observed);
    assert(renderer.create(rendererDesc()).success);
    auto color = colorTarget(*device);
    auto frame = frameContext(*color);
    auto depth = core::shareUnique(device
            ->createTexture({"PreparedParticleSmoke.Depth",
                {kWidth, kHeight, 1},
                rhi::TextureFormat::D32Float,
                rhi::TextureUsage::Sampled | rhi::TextureUsage::RenderAttachment,
                rhi::MemoryUsage::GpuOnly,
                rhi::ResourceState::Undefined})
            .takeValue());
    assert(detail::initializeParticleDepthFallback(*device, depth).success);
    assert(depth->state() == rhi::ResourceState::ShaderRead);
    tests::ParticleRecordingTrace trace;
    unsigned draws = 0;
    const auto record = [&](const PreparedParticleFrame& prepared,
                            ParticleVisualFamily family,
                            bool textured = false,
                            bool depthFade = false) {
        const auto writes = observed.bufferWriteAttempts();
        observed.failDescriptorWrites();
        const auto submits = device->queue().submitCount();
        auto inner = encoder(observed);
        tests::CommandRecordFailure commands(
            observed, *inner, tests::CommandRecordFailure::Point::None);
        trace.observeCommands(commands, 1);
        rhi::RenderPassDesc clear;
        clear.label = "PreparedParticleSmoke.Clear";
        clear.colorAttachments.push_back({color->desc().label,
            color->id(),
            color->desc().format,
            rhi::LoadOp::Clear,
            rhi::StoreOp::Store});
        auto pass = commands.beginRenderPass(clear);
        assert(pass && pass.value()->end().ok());
        render_graph::RenderContext context(observed, commands);
        assert(renderer.recordPass(context, frame, prepared).success);
        assert(trace.draws().size() == 1);
        const auto& draw = trace.draws().front();
        assert(draw.pipeline && draw.pipeline->validationReport().success);
        const auto& pipelineValidation = draw.pipeline->validationReport();
        assert(pipelineValidation.blendStateValidated && pipelineValidation.rasterStateValidated);
        std::visit(
            [&](const auto& push) {
                assert(pipelineValidation.pushConstantBytes == sizeof(push));
            },
            draw.push);
        assert(std::visit(
            [&](const auto& push) {
                return push.visualFamily == static_cast<std::uint32_t>(family);
            },
            draw.push));
        if (family == ParticleVisualFamily::MeshParticle) {
            assert(draw.indexed && draw.indices.isValid() && !draw.texture.isValid());
        } else {
            assert(!draw.indexed && draw.texture.isValid());
            if (const auto* push = std::get_if<ParticlePushConstants>(&draw.push)) {
                assert(draw.depth.isValid() && push->isTextured == textured
                    && push->depthFadeEnabled == depthFade);
            } else {
                assert(!draw.depth.isValid()
                    && std::get<TrailBeamPushConstants>(draw.push).isTextured == textured);
            }
        }
        assert(observed.bufferWriteAttempts() == writes && observed.descriptorWriteMask() == 0);
        auto recorded = commands.finish();
        assert(recorded);
        const auto submitted = device->queue().submit(*recorded.value());
        assert(submitted.ok() && submitted.accepted() && submitted.completion()->completed());
        assert(device->queue().submitCount() == submits + 1);
        ++draws;
    };
    for (const auto family : {ParticleVisualFamily::SpriteAlpha,
             ParticleVisualFamily::SpriteAdditive,
             ParticleVisualFamily::Trail,
             ParticleVisualFamily::Beam}) {
        record(prepare(renderer, family), family);
        record(prepare(renderer, family, true), family, true);
    }
    record(prepare(renderer, ParticleVisualFamily::SpriteAlpha, false, depth),
        ParticleVisualFamily::SpriteAlpha,
        false,
        true);
    record(
        prepare(renderer, ParticleVisualFamily::MeshParticle), ParticleVisualFamily::MeshParticle);
    assert(draws == 10);
    std::puts(
        "Prepared particle families: 10 actual Null submissions, immutable sampled/depth bindings and indexed mesh prototype");
}

void testPreparationFailureRecovery()
{
    auto device = rhi::createNullDevice();
    tests::CapabilityOverrideDevice observed(*device, nullptr);
    observed.observeDescriptorWrites();
    // Required creation failures release partial pipeline/fallback resources.
    for (const auto* label : {"ParticleRhiPipeline",
             "ParticleLinearClamp",
             "ParticleDepthNearestClamp",
             "ParticleFallbackWhiteTexture",
             "ParticleDepthFallbackTexture",
             "TrailBeamPipeline"}) {
        ParticleRenderer renderer(observed);
        const auto before = device->memoryStats();
        observed.failObjectCreation(label);
        const auto result = renderer.create(rendererDesc());
        assert(!result.success && result.diagnostics == "TEST-OBJECT-CREATE-FAILED");
        assert(observed.objectCreationsAfterFailure() == 0);
        assert(device->memoryStats().allocatedBytes == before.allocatedBytes
            && device->memoryStats().liveResourceCount == before.liveResourceCount);
        observed.failObjectCreation({});
        assert(renderer.create(rendererDesc()).success);
        tests::ParticleRecordingTrace retryTrace;
        const auto retry = prepare(renderer, ParticleVisualFamily::SpriteAlpha);
        const auto draws = retryTrace.record(observed, renderer, retry, rendererDesc(), 1);
        assert(draws.size() == 1 && draws.front().pipeline
            && draws.front().pipeline->validationReport().success);
    }
    ParticleRenderer renderer(observed);
    assert(renderer.create(rendererDesc()).success);
    tests::ParticleRecordingTrace trace;
    const auto recordedVertices = [&](const PreparedParticleFrame& frame) {
        return trace.record(observed, renderer, frame, rendererDesc(), 1).front().vertices;
    };
    auto input =
        tests::particleTestInput(instances(ParticleVisualFamily::SpriteAlpha), makeScene());
    PreparedParticleFrame accepted;
    auto budget = tests::particlePreparationBudget();
    assert(renderer.prepareFrame(input, budget, accepted).success);
    const auto buffer = recordedVertices(accepted);
    auto values = instances(ParticleVisualFamily::SpriteAlpha);
    values[0].depthFadeEnabled = true;
    input = tests::particleTestInput(values, makeScene());
    const auto submits = device->queue().submitCount();
    assert(renderer.prepareFrame(input, budget, accepted).diagnostics
        == "PARTICLE-PREPARE-DEPTH-REQUIRED");
    assert(device->queue().submitCount() == submits);
    auto depth = core::shareUnique(device
            ->createTexture({"PreparedParticleSmoke.FailureDepth",
                {kWidth, kHeight, 1},
                rhi::TextureFormat::D32Float,
                rhi::TextureUsage::Sampled | rhi::TextureUsage::RenderAttachment,
                rhi::MemoryUsage::GpuOnly,
                rhi::ResourceState::Undefined})
            .takeValue());
    assert(detail::initializeParticleDepthFallback(*device, depth).success);
    assert(depth->state() == rhi::ResourceState::ShaderRead);
    const auto before = device->memoryStats();
    observed.failObjectCreation("PreparedParticleDepth");
    assert(renderer.prepareFrame(input, budget, accepted, depth).diagnostics
        == "TEST-OBJECT-CREATE-FAILED");
    observed.failObjectCreation({});
    observed.failDescriptorWrites(0);
    assert(renderer.prepareFrame(input, budget, accepted, depth).diagnostics
        == "TEST-DESCRIPTOR-WRITE-FAILED");
    observed.failDescriptorWrites();
    assert(recordedVertices(accepted) == buffer);
    assert(device->memoryStats().allocatedBytes == before.allocatedBytes
        && device->memoryStats().liveResourceCount == before.liveResourceCount);
    assert(renderer.prepareFrame(input, budget, accepted, depth).success);
    const auto depthId = depth->id();
    depth.reset();
    {
        render_graph::FrameGraph graph(observed);
        auto pass = graph.addPass("PreparedExternalDepth");
        accepted.declareSampledReads(graph, pass);
        pass.externalSideEffects().execute([](render_graph::RenderContext&) {});
        const auto compiled = graph.compile();
        const auto& uses = compiled.passResourceUses().front();
        assert(uses.size() == 2);
        assert(uses.back().resourceName == "PreparedParticleSmoke.FailureDepth");
        assert(graph.texture(render_graph::TextureHandle{uses.back().handleId}).id() == depthId);
    }
    input = tests::particleTestInput(instances(ParticleVisualFamily::MeshParticle), makeScene());
    const auto valid = recordedVertices(accepted);
    observed.failBufferCreation("PreparedParticleIndices");
    assert(!renderer.prepareFrame(input, budget, accepted).success);
    assert(recordedVertices(accepted) == valid);
    observed.failBufferCreation({});
    assert(renderer.prepareFrame(input, budget, accepted).success);
    std::puts(
        "Prepared particle failure recovery: required creation, missing depth, depth view/write and indexed stream retry");
}

void testOptionalMeshFailureRecovery()
{
    auto device = rhi::createNullDevice();
    tests::CapabilityOverrideDevice observed(*device, nullptr);
    ParticleRenderer renderer(observed);
    observed.failObjectCreation("MeshParticlePipeline");
    assert(renderer.create(rendererDesc()).success);
    observed.failObjectCreation({});
    auto sprite = prepare(renderer, ParticleVisualFamily::SpriteAlpha);
    tests::ParticleRecordingTrace trace;
    const auto recordedVertices = [&] {
        return trace.record(observed, renderer, sprite, rendererDesc(), 1).front().vertices;
    };
    auto input =
        tests::particleTestInput(instances(ParticleVisualFamily::MeshParticle), makeScene());
    auto budget = tests::particlePreparationBudget();
    const auto valid = recordedVertices();
    assert(renderer.prepareFrame(input, budget, sprite).diagnostics == "TEST-OBJECT-CREATE-FAILED");
    assert(recordedVertices() == valid);
    assert(renderer.create(rendererDesc()).success);
    assert(renderer.prepareFrame(input, budget, sprite).success);
    auto missing = rendererDesc();
    missing.meshParticleShaderPath.clear();
    assert(renderer.create(missing).success);
    assert(renderer.prepareFrame(input, budget, sprite).diagnostics
        == "PARTICLE-MESH-SHADER-PATH-REQUIRED");
}

void testPreparedRecordingFailureRecovery()
{
    using Fault = tests::CommandRecordFailure;
    auto device = rhi::createNullDevice();
    ParticleRenderer renderer(*device);
    assert(renderer.create(rendererDesc()).success);
    auto color = colorTarget(*device);
    const auto frame = frameContext(*color);
    for (const auto family : {ParticleVisualFamily::SpriteAlpha,
             ParticleVisualFamily::Trail,
             ParticleVisualFamily::MeshParticle}) {
        const auto prepared = prepare(renderer, family);
        const auto verify = [&](Fault::Point point) {
            const auto before = device->memoryStats();
            const auto submits = device->queue().submitCount();
            {
                auto inner = encoder(*device);
                Fault fault(*device, *inner, point, "PreparedParticles");
                render_graph::RenderContext context(*device, fault);
                const auto result = renderer.recordPass(context, frame, prepared);
                assert(
                    !result.success && result.diagnostics == "TEST-GRAPHICS-RECORD-FIRST-FAILURE");
                assert(fault.failed && fault.attempts > 0);
                assert(device->queue().submitCount() == submits);
            }
            assert(device->memoryStats().allocatedBytes == before.allocatedBytes
                && device->memoryStats().liveResourceCount == before.liveResourceCount);
            auto retry = encoder(*device);
            render_graph::RenderContext context(*device, *retry);
            assert(renderer.recordPass(context, frame, prepared).success && retry->finish());
            assert(device->queue().submitCount() == submits);
        };
        for (const auto point : {Fault::Point::RenderBegin,
                 Fault::Point::RenderPipeline,
                 Fault::Point::Viewport,
                 Fault::Point::Scissor,
                 Fault::Point::Vertex,
                 Fault::Point::RenderPushConstants,
                 Fault::Point::Draw,
                 Fault::Point::RenderEnd})
            verify(point);
        if (family == ParticleVisualFamily::MeshParticle)
            verify(Fault::Point::Index);
        else
            verify(Fault::Point::RenderDescriptor);
        // Prepared recording cannot invoke the old transfer/upload path.
        auto inner = encoder(*device);
        Fault transfer(*device, *inner, Fault::Point::TransferBegin, {});
        render_graph::RenderContext context(*device, transfer);
        assert(renderer.recordPass(context, frame, prepared).success && !transfer.failed);
        assert(inner->finish());
    }
    std::puts(
        "Prepared particle recording failure/retry: sprite, trail, indexed mesh and no recording-time transfers");
}

void testSubmissionOutcomes()
{
    auto device = rhi::createNullDevice();
    tests::SubmissionOutcomeQueue queue(device->queue());
    tests::CapabilityOverrideDevice observed(*device, nullptr);
    observed.overrideQueue(&queue);
    observed.observeDescriptorWrites();
    const auto baseline = device->memoryStats();
    for (const bool accepted : {false, true}) {
        {
            auto depth = core::shareUnique(device
                    ->createTexture({"Particle.RejectedDepth",
                        {1, 1, 1},
                        rhi::TextureFormat::D32Float,
                        rhi::TextureUsage::Sampled | rhi::TextureUsage::RenderAttachment,
                        rhi::MemoryUsage::GpuOnly,
                        rhi::ResourceState::Undefined})
                    .takeValue());
            queue.reject = !accepted;
            queue.failAfterAcceptance = accepted;
            const auto failed = detail::initializeParticleDepthFallback(observed, depth);
            assert(!failed.success
                && failed.diagnostics
                    == (accepted ? "test-post-submit-report-failed" : "test-submit-rejected"));
            assert(depth->state()
                == (accepted ? rhi::ResourceState::ShaderRead : rhi::ResourceState::Undefined));
            queue.reject = queue.failAfterAcceptance = false;
            if (!accepted)
                assert(detail::initializeParticleDepthFallback(observed, depth).success);
            const auto attempts = queue.attempts;
            assert(detail::initializeParticleDepthFallback(observed, depth).diagnostics
                == "PARTICLE-DEPTH-INITIAL-STATE");
            assert(queue.attempts == attempts);
        }
        core::SharedPtr<const rhi::GpuCompletion> completion;
        {
            auto renderer = core::makeUnique<ParticleRenderer>(observed);
            assert(renderer->create(rendererDesc()).success);
            auto prepared = prepare(*renderer, ParticleVisualFamily::SpriteAlpha);
            tests::ParticleRecordingTrace trace;
            const auto original = trace.record(observed, *renderer, prepared, rendererDesc(), 1);
            auto input =
                tests::particleTestInput(instances(ParticleVisualFamily::SpriteAlpha, true),
                    makeScene(),
                    tests::particleTestImage());
            const auto budget = tests::particlePreparationBudget();
            const auto before = device->memoryStats();
            const auto uploads = device->queue().submitCount();
            queue.reject = !accepted;
            queue.failAfterAcceptance = accepted;
            {
                const auto failed = renderer->prepareFrame(input, budget, prepared);
                assert(!failed.success
                    && failed.diagnostics
                        == (accepted ? "test-post-submit-report-failed" : "test-submit-rejected"));
            }
            assert(device->queue().submitCount() == uploads + unsigned(accepted));
            assert(device->memoryStats().allocatedBytes == before.allocatedBytes
                && device->memoryStats().liveResourceCount == before.liveResourceCount);
            assert(trace.record(observed, *renderer, prepared, rendererDesc(), 1).front().vertices
                == original.front().vertices);
            queue.reject = queue.failAfterAcceptance = false;
            assert(renderer->prepareFrame(input, budget, prepared).success);
            assert(device->queue().submitCount() == uploads + unsigned(accepted) + 1);
            input = {};

            auto color = colorTarget(observed);
            auto commands = encoder(observed);
            rhi::RenderPassDesc clear;
            clear.colorAttachments.push_back({color->desc().label,
                color->id(),
                color->desc().format,
                rhi::LoadOp::Clear,
                rhi::StoreOp::Store});
            auto pass = commands->beginRenderPass(clear);
            assert(pass && pass.value()->end().ok());
            std::move(pass).takeValue().reset();
            tests::CommandRecordFailure recording(
                observed, *commands, tests::CommandRecordFailure::Point::None);
            trace.observeCommands(recording, 1);
            render_graph::RenderContext context(observed, recording);
            assert(renderer->recordPass(context, frameContext(*color), prepared).success);
            assert(trace.draws().size() == 1 && trace.draws().front().texture.isValid());
            auto finished = recording.finish();
            assert(finished);
            // Release product owners after recording. Native custody belongs
            // to the RHI; this Null scenario checks only the outcome protocol.
            prepared = {};
            renderer.reset();
            const auto submissions = device->queue().submitCount();
            queue.reject = !accepted;
            queue.failAfterAcceptance = accepted;
            const auto submitted = observed.queue().submit(*finished.value());
            assert(!submitted.ok() && submitted.accepted() == accepted);
            assert(submitted.status().diagnosticIdView()
                == (accepted ? "test-post-submit-report-failed" : "test-submit-rejected"));
            assert(device->queue().submitCount() == submissions + unsigned(accepted));
            completion = submitted.completion();
            assert(bool(completion) == accepted);
            queue.reject = queue.failAfterAcceptance = false;
        }
        // Null certifies validator completion only. Pending native retirement
        // remains covered by the actual backend retention/completion fixtures.
        if (completion) {
            assert(completion->kind() == rhi::GpuCompletionKind::Validator);
            assert(completion->completed() && completion->wait().ok());
        }
        assert(device->memoryStats().allocatedBytes == baseline.allocatedBytes
            && device->memoryStats().liveResourceCount == baseline.liveResourceCount);
    }
}

#if defined(ARP_PARTICLE_VULKAN_SMOKE)
int testNativeSubmissionCustody()
{
    using namespace rhi_vulkan;
    tests::VulkanHeadlessRuntime native;
    if (!native.runtime() || !native.runtime()->valid())
        return 77;
    // One white initialization and one textured candidate; each uploads one
    // 256-byte row. Separate pages allow both to remain in flight concurrently.
    constexpr auto row = rhi::kTextureUploadRowPitchAlignment;
    const rhi::semantics::UploadStagingBudgetV1 uploadBudget{1, row, row, 2, 2 * row, row};
    const rhi::semantics::UploadStagingMetadataBudget metadata{1, 64 * 1024};
    auto device = tests::VulkanHeapOwnerFixture::makeDevice(
        native.runtime(), false, 64 * 1024 * 1024, nullptr, &uploadBudget, &metadata);
    tests::SubmissionOutcomeQueue queue(device->queue());
    tests::CapabilityOverrideDevice submissionDomain(*device, nullptr);
    submissionDomain.overrideQueue(&queue);
    tests::RenderDocCaptureScope capture;
    for (const auto& [textured, reportFailure] :
        {std::pair{true, false}, std::pair{true, true}, std::pair{false, false}}) {
        core::SharedPtr<const rhi::GpuCompletion> completion;
        auto timeline = device->createTimelineSemaphore(0).takeValue();
        using Owners = std::array<std::weak_ptr<VulkanRhiNativeResourcePayload>, 4>;
        Owners owners;
        std::weak_ptr<VulkanRhiNativeResourcePayload> target;
        bool pending = false;
        {
            ParticleRenderer renderer(*device);
            auto desc = rendererDesc();
            // This fixture exercises ordinary sprite ownership. Mesh opt-in
            // and indexed streams keep their existing separate smoke coverage.
            desc.meshParticleShaderPath.clear();
            assert(renderer.create(desc).success);
            // Exercise the project texture and the untextured white binding in the same capture.
            auto prepared = prepare(renderer, ParticleVisualFamily::SpriteAlpha, textured);
            auto color = device
                             ->createTexture({"PreparedParticleNative.Target",
                                 {kWidth, kHeight, 1},
                                 desc.colorFormat,
                                 rhi::TextureUsage::RenderAttachment,
                                 rhi::MemoryUsage::GpuOnly,
                                 rhi::ResourceState::Undefined})
                             .takeValue();
            target = vulkanRhiNativePayload(*color);
            rhi::CommandEncoderDesc budget{"PreparedParticleNativeCustody"};
            // Target, pipeline, vertex stream, sampled set and depth set.
            budget.maxResourceOwners = 5;
            budget.maxDescriptorStorageBytes = 0;
            budget.maxVertexBufferSlots = 1;
            // Transition (1), clear pass (2), particle pass (2), pipeline/raster (3), vertex
            // (1), descriptors (2), push (1), draw (1).
            budget.maxRecordedCommandCount = 1 + 2 + 2 + 3 + 1 + 2 + 1 + 1;
            auto inner = device->createCommandEncoder(budget).takeValue();
            tests::CommandRecordFailure recording(
                *device, *inner, tests::CommandRecordFailure::Point::None);
            assert(recording
                    .transition(
                        *color, rhi::ResourceState::Undefined, rhi::ResourceState::ColorAttachment)
                    .ok());
            rhi::RenderPassDesc clear;
            clear.colorAttachments.push_back({color->desc().label,
                color->id(),
                color->desc().format,
                rhi::LoadOp::Clear,
                rhi::StoreOp::Store});
            auto pass = recording.beginRenderPass(clear);
            assert(pass && pass.value()->end().ok());
            std::move(pass).takeValue().reset();
            recording.observeRenderCommands(&owners,
                [](void* context, const tests::CommandRecordFailure::RenderObservation& event) {
                    using Point = tests::CommandRecordFailure::Point;
                    auto& observed = *static_cast<Owners*>(context);
                    if (event.point == Point::RenderPipeline)
                        observed[0] = vulkanRhiNativePayload(*event.pipeline);
                    else if (event.point == Point::Vertex)
                        observed[1] = vulkanRhiNativePayload(*event.buffer);
                    else if (event.point == Point::RenderDescriptor) {
                        assert(event.parameter == kParticleTextureSetIndex
                            || event.parameter == kParticleDepthSetIndex);
                        observed[event.parameter == kParticleTextureSetIndex ? 2 : 3] =
                            vulkanRhiNativePayload(*event.descriptors);
                    }
                });
            render_graph::RenderContext context(*device, recording);
            assert(renderer.recordPass(context, frameContext(*color), prepared).success);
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
        }
        // All product wrappers and caller command owners are gone while the
        // real queue is blocked. Do safe cleanup before asserting the result.
        const auto retained =
            !target.expired() && std::all_of(owners.begin(), owners.end(), [](const auto& owner) {
                return !owner.expired();
            });
        timeline->signal(1).requireSuccess();
        const auto waited = completion->wait();
        assert(waited.ok() && pending && retained && completion->completed());
        assert(target.expired() && std::all_of(owners.begin(), owners.end(), [](const auto& owner) {
            return owner.expired();
        }));
        queue.failAfterAcceptance = false;
    }
    // Use a distinct sampled color for the graph path, separate from the custody probes.
    {
        ParticleRenderer renderer(*device);
        auto desc = rendererDesc();
        desc.meshParticleShaderPath.clear();
        assert(renderer.create(desc).success);
        PreparedParticleFrame prepared;
        auto input = tests::particleTestInput(instances(ParticleVisualFamily::SpriteAlpha, true),
            makeScene(),
            tests::particleTestImage(73));
        assert(renderer.prepareFrame(input, tests::particlePreparationBudget(), prepared).success);
        render_graph::FrameGraph graph(*device);
        const auto target = graph.importTexture(device
                ->createTexture({"ParticleGraph.Target",
                    {kWidth, kHeight, 1},
                    desc.colorFormat,
                    rhi::TextureUsage::RenderAttachment,
                    rhi::MemoryUsage::GpuOnly,
                    rhi::ResourceState::Undefined})
                .takeValue());
        graph.addPass("ParticleGraph.Clear")
            .write(target, rhi::ResourceState::ColorAttachment)
            .execute([&graph, target](render_graph::RenderContext& context) {
                const auto& color = graph.texture(target);
                rhi::RenderPassDesc clear;
                clear.colorAttachments.push_back({color.desc().label,
                    color.id(),
                    color.desc().format,
                    rhi::LoadOp::Clear,
                    rhi::StoreOp::Store});
                auto pass = context.commands().beginRenderPass(clear);
                assert(pass && pass.value()->end().ok());
            });
        auto pass = graph.addPass("Particles");
        prepared.declareSampledReads(graph, pass);
        pass.read(target, rhi::ResourceState::ColorAttachment)
            .write(target, rhi::ResourceState::ColorAttachment)
            .externalSideEffects()
            .execute([&](render_graph::RenderContext& context) {
                const auto recorded =
                    renderer.recordPass(context, frameContext(graph.texture(target)), prepared);
                if (!recorded.success)
                    std::fprintf(
                        stderr, "Particle graph record: %s\n", recorded.diagnostics.c_str());
                assert(recorded.success);
            });
        auto compiled = graph.compile();
        // Clear and draw share the color target. Each graph barrier can retain another owner.
        const auto barriers = static_cast<std::uint32_t>(compiled.barrierPlan().size());
        rhi::CommandEncoderDesc budget{"ParticleGraph"};
        budget.maxResourceOwners = 5 + barriers;
        budget.maxDescriptorStorageBytes = 0;
        budget.maxVertexBufferSlots = 1;
        budget.maxRecordedCommandCount = barriers + 2 + 2 + 3 + 1 + 2 + 1 + 1;
        compiled.setCommandEncoderDesc(std::move(budget));
        graph.execute(compiled);
        const auto& completion = graph.submissionCompletion();
        assert(completion && completion->kind() == rhi::GpuCompletionKind::Native
            && completion->wait().ok());
    }
    std::puts(
        "Particle Vulkan custody: real pending submissions retained product payloads through native completion");
    return 0;
}
#endif
} // namespace

int main(int argc, char** argv)
{
#if defined(ARP_PARTICLE_VULKAN_SMOKE)
    if (argc == 2 && std::strcmp(argv[1], "--vulkan") == 0)
        return testNativeSubmissionCustody();
#endif
    assert(argc == 1);
    testPreparedFamiliesAndBindings();
    testPreparationFailureRecovery();
    testOptionalMeshFailureRecovery();
    testPreparedRecordingFailureRecovery();
    testSubmissionOutcomes();
    std::puts("Prepared-only particle RHI Null smoke complete; native output not certified.");
}
