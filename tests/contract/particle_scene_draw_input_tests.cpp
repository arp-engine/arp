#include "renderer/particles/particle_renderer.h"
#include "renderer/render_graph/compiled_frame_graph.h"
#include "renderer/scene_2d_pipeline.h"
#include "rhi/backends/null/null_backend.h"
#include "tests/fixtures/capability_override_device.h"
#include "tests/fixtures/prepared_particle_input.h"

#include <cassert>
#include <cstdio>
#include <cstring>
#include <limits>
#include <thread>

namespace {
using namespace arp;
using namespace arp::renderer;
namespace p = arp::renderer::particles;
constexpr std::size_t kBytes = 65536;
static_assert(sizeof(ParticlePushConstants) == 112);
static_assert(sizeof(TrailBeamPushConstants) == 80);
static_assert(sizeof(MeshParticlePushConstants) == 80);

p::ParticleResourceCaptureDesc captureDesc()
{
    return {1, 8, 2048, 2048, kBytes, core::makeShared<core::CpuMemoryQuota>(kBytes)};
}

p::ParticleSceneDrawInputDesc inputDesc()
{
    return {1, 4, 8, kBytes, core::makeShared<core::CpuMemoryQuota>(kBytes)};
}

core::pmr::Vector<ParticleInstance> values(float x = 12)
{
    core::pmr::Vector<ParticleInstance> source(1);
    source[0].position.x = x;
    source[0].textureAssetId = "explicit-authoring-identity-with-an-owned-allocation";
    return source;
}

core::SharedPtr<const p::ParticleDrawResource> frozen(float x = 12)
{
    core::SharedPtr<const p::ParticleDrawResource> result;
    auto source = values(x);
    assert(!p::ParticleResourceCapture::captureParticles(source, captureDesc(), result));
    return result;
}

core::SharedPtr<const p::ParticleMaterialResource> material(
    std::optional<RenderResourceLease> texture = {})
{
    core::SharedPtr<const p::ParticleMaterialResource> result;
    assert(!p::ParticleResourceCapture::captureMaterial(std::move(texture), captureDesc(), result));
    return result;
}

RenderProxy proxy(RenderObjectId id,
    RenderResourceLease values,
    RenderResourceLease material,
    std::uint64_t order = 0)
{
    RenderProxy result;
    result.properties.id = id;
    result.properties.sortKey = order;
    result.payload = ParticleProxy{std::move(values), std::move(material)};
    return result;
}

void captureOwnershipAndRejection()
{
    auto desc = captureDesc();
    auto source = values();
    core::SharedPtr<const p::ParticleDrawResource> output;
    assert(!p::ParticleResourceCapture::captureParticles(source, desc, output));
    const auto accepted = output;
    source[0].position.x = 44;
    source[0].textureAssetId.clear();
    assert(output->values()[0].position.x == 12 && output->values()[0].textureAssetId.size() > 32);
    const auto rejects = [&](auto config, const char* expected) {
        const auto* id = p::ParticleResourceCapture::captureParticles(source, config, output);
        assert(id && !std::strcmp(id, expected) && output == accepted);
    };
    auto invalid = desc;
    invalid.contractVersion = 2;
    rejects(invalid, "PARTICLE-RESOURCE-VERSION");
    invalid = desc;
    invalid.maxStringBytes = 1;
    rejects(invalid, "PARTICLE-RESOURCE-STRINGS");
    invalid = desc;
    invalid.maxCpuBytes = 1;
    invalid.quota = core::makeShared<core::CpuMemoryQuota>(1);
    rejects(invalid, "PARTICLE-RESOURCE-CPU-BUDGET");
    source[0].position.x = std::numeric_limits<float>::quiet_NaN();
    rejects(desc, "PARTICLE-RESOURCE-VALUE");
    source = values();
    source[0].visualFamily = ParticleVisualFamily::Count;
    rejects(desc, "PARTICLE-RESOURCE-ENUM-OR-FLIPBOOK");
    source = values();
    source[0].flipbookTilesX = 0;
    rejects(desc, "PARTICLE-RESOURCE-ENUM-OR-FLIPBOOK");
    source = values();
    source.resize(9);
    rejects(desc, "PARTICLE-RESOURCE-CAPACITY");

    core::pmr::Vector<std::uint8_t> pixels(256, 128);
    core::SharedPtr<const p::ParticleTextureImage> image;
    const p::ParticleTextureImageDesc metadata{1, 1, rhi::TextureFormat::Rgba8Unorm, 256, 1};
    assert(!p::ParticleResourceCapture::captureTexture(pixels, metadata, desc, image));
    pixels[0] = 3;
    assert(image->bytes()[0] == 128);
    const auto oldImage = image;
    auto bad = metadata;
    bad.width = 100;
    assert(p::ParticleResourceCapture::captureTexture(pixels, bad, desc, image));
    bad = metadata;
    bad.format = rhi::TextureFormat::D32Float;
    assert(p::ParticleResourceCapture::captureTexture(pixels, bad, desc, image));
    invalid = desc;
    invalid.maxTextureBytes = 255;
    assert(p::ParticleResourceCapture::captureTexture(pixels, metadata, invalid, image));
    assert(image == oldImage);
}

void exactResourcesAndPreparedCancellation()
{
    RenderResourceRegistry registry({4, 8, kBytes * 4, 0});
    const auto a = registry.publish({0, 1, 1}, frozen(10));
    const auto b = registry.publish({1, 1, 1}, frozen(20));
    const auto m = registry.publish({2, 1, 1}, material());
    assert(a.status == RenderResourceStatus::Success && b.status == RenderResourceStatus::Success
        && m.status == RenderResourceStatus::Success);
    RenderScene scene(4, &registry);
    RenderSceneUpdateBatch update(4);
    update.revision = 1;
    update.upserts.push_back(proxy({0, 1}, a.lease, m.lease, 20));
    update.upserts.push_back(proxy({1, 1}, b.lease, m.lease, 10));
    assert(scene.apply(update) == RenderSceneStatus::Success);
    auto texturedSource = values();
    texturedSource[0].isTextured = true;
    core::SharedPtr<const p::ParticleDrawResource> textured;
    assert(!p::ParticleResourceCapture::captureParticles(texturedSource, captureDesc(), textured));
    const auto t = registry.publish({3, 1, 1}, textured);
    assert(t.status == RenderResourceStatus::Success);
    auto invalidMaterial = update;
    invalidMaterial.revision = 2;
    invalidMaterial.upserts[0] = proxy({0, 1}, t.lease, m.lease);
    assert(scene.apply(invalidMaterial) == RenderSceneStatus::InvalidResource
        && scene.revision() == 1);
    RenderDrawPacket packet(4);
    RenderView view;
    view.cull = false;
    assert(scene.buildDrawPacket(view, packet) == RenderSceneStatus::Success);
    SceneConstants camera;
    camera.cameraPosition[0] = 7;
    p::ParticleSceneDrawInput input;
    const auto desc = inputDesc();
    assert(!p::ParticleSceneDrawInput::build(packet, registry, camera, desc, input));
    assert(input.blocks()[0].id.slot == 1
        && input.blocks()[1].particles->values()[0].position.x == 10);
    camera.cameraPosition[0] = 100;
    assert(input.scene().cameraPosition[0] == 7);
    assert(input.particleCount() == 2 && input.blocks()[0].particles->values()[0].position.x == 20
        && input.blocks()[1].particles->values()[0].position.x == 10);
    const auto* old = input.blocks().data();
    const auto rejects =
        [&](const auto& source, const auto& owner, auto config, const char* expected) {
            const auto* id = p::ParticleSceneDrawInput::build(source, owner, camera, config, input);
            assert(id && !std::strcmp(id, expected) && input.blocks().data() == old);
        };
    RenderResourceRegistry foreign({4, 8, kBytes * 4, 0});
    rejects(packet, foreign, desc, "PARTICLE-SCENE-DRAW-RESOURCE");
    auto smaller = desc;
    smaller.maxParticles = 1;
    rejects(packet, registry, smaller, "PARTICLE-SCENE-DRAW-PARTICLE-CAPACITY");
    auto forged = packet;
    ++std::get<ParticleProxy>(forged.proxies[0].payload).particles.id.version;
    rejects(forged, registry, desc, "PARTICLE-SCENE-DRAW-RESOURCE");
    forged = packet;
    forged.proxies[0].properties.worldTransform.m[3] = 3;
    rejects(forged, registry, desc, "PARTICLE-SCENE-DRAW-TRANSFORM");
    forged = packet;
    forged.proxies[1].properties.id = forged.proxies[0].properties.id;
    rejects(forged, registry, desc, "PARTICLE-SCENE-DRAW-DUPLICATE");
    std::thread wrong([&] {
        RenderDrawPacket empty(1);
        rejects(empty, registry, desc, "PARTICLE-SCENE-DRAW-WRONG-THREAD");
    });
    wrong.join();

    const std::array<RenderResourcePublication, 1> publication{{{{0, 1, 2}, frozen(30)}}};
    core::pmr::Vector<RenderResourceLease> leases;
    leases.reserve(1);
    assert(registry.prepareBatch({publication.data(), publication.size()}, leases)
        == RenderResourceStatus::Success);
    update.revision = 2;
    update.upserts.clear();
    update.upserts.push_back(proxy({0, 1}, leases[0], m.lease));
    assert(scene.prepare(update, RenderResourceValidation::PreparedOrPublished)
        == RenderSceneStatus::Success);
    RenderDrawPacket pending(4);
    assert(scene.buildPreparedDrawPacket(pending) == RenderSceneStatus::Success);
    rejects(pending, registry, desc, "PARTICLE-SCENE-DRAW-RESOURCE");
    auto invalidUpdate = update;
    invalidUpdate.upserts[0].properties.worldTransform.m[3] = 3;
    assert(scene.prepare(invalidUpdate, RenderResourceValidation::PreparedOrPublished)
        == RenderSceneStatus::InvalidTransform);
    assert(scene.revision() == 1);
    assert(scene.prepare(update, RenderResourceValidation::PreparedOrPublished)
        == RenderSceneStatus::Success);
    p::ParticleSceneDrawInput candidate;
    assert(!p::ParticleSceneDrawInput::build(
        pending, registry, camera, desc, candidate, RenderResourceValidation::PreparedOrPublished));
    scene.discardPrepared();
    registry.discardPrepared();
    rejects(pending, registry, desc, "PARTICLE-SCENE-DRAW-RESOURCE");
    assert(input.revision() == 1 && scene.revision() == 1);

    update.upserts.clear();
    update.removals.push_back({0, 1});
    update.removals.push_back({1, 1});
    assert(scene.apply(update) == RenderSceneStatus::Success);
    assert(registry.retire(a.lease.id) == RenderResourceStatus::Success);
    assert(registry.retire(b.lease.id) == RenderResourceStatus::Success);
    assert(input.blocks()[0].particles->values()[0].position.x == 20);
    assert(scene.buildDrawPacket(view, packet) == RenderSceneStatus::Success);
    assert(!p::ParticleSceneDrawInput::build(packet, registry, camera, desc, input));
    assert(input.valid() && input.blocks().empty());
}

p::ParticleSceneDrawInput independentInput(
    bool distinctTextures = false, ParticleVisualFamily family = ParticleVisualFamily::SpriteAlpha)
{
    RenderResourceRegistry registry({5, 8, kBytes, 0});
    auto source = values(0);
    source[0].isTextured = distinctTextures;
    source[0].visualFamily = family;
    core::SharedPtr<const p::ParticleDrawResource> particles;
    assert(!p::ParticleResourceCapture::captureParticles(source, captureDesc(), particles));
    const auto d = registry.publish({0, 1, 1}, particles);
    core::pmr::Vector<RenderResourceLease> bindings;
    for (unsigned i = 0; i < 2; ++i) {
        std::optional<RenderResourceLease> texture;
        if (distinctTextures) {
            core::pmr::Vector<std::uint8_t> bytes(256, std::uint8_t(i));
            core::SharedPtr<const p::ParticleTextureImage> image;
            assert(!p::ParticleResourceCapture::captureTexture(
                bytes, {1, 1, rhi::TextureFormat::Rgba8Unorm, 256, 1}, captureDesc(), image));
            const auto publication = registry.publish({i + 3, 1, 1}, image);
            assert(publication.status == RenderResourceStatus::Success);
            texture = publication.lease;
        }
        const auto m = registry.publish({i + 1, 1, 1}, material(texture));
        assert(m.status == RenderResourceStatus::Success);
        bindings.push_back(m.lease);
    }
    RenderScene scene(2, &registry);
    RenderSceneUpdateBatch batch(2);
    batch.revision = 1;
    batch.upserts.push_back(proxy({0, 1}, d.lease, bindings[0]));
    batch.upserts.push_back(proxy({1, 1}, d.lease, bindings[1]));
    assert(scene.apply(batch) == RenderSceneStatus::Success);
    RenderView view;
    view.cull = false;
    RenderDrawPacket packet(2);
    assert(scene.buildDrawPacket(view, packet) == RenderSceneStatus::Success);
    p::ParticleSceneDrawInput output;
    assert(
        !p::ParticleSceneDrawInput::build(packet, registry, SceneConstants{}, inputDesc(), output));
    return output;
}

template <class Input, class = void> struct ParticleRecordable : std::false_type {};

template <class Input>
struct ParticleRecordable<Input,
    std::void_t<decltype(std::declval<ParticleRenderer&>().recordPass(
        std::declval<render_graph::RenderContext&>(),
        std::declval<const RenderFrameContext&>(),
        std::declval<const Input&>()))>> : std::true_type {};

template <class Renderer, class = void> struct HasLocalParticleDraw : std::false_type {};

template <class Renderer>
struct HasLocalParticleDraw<Renderer, std::void_t<decltype(&Renderer::drawFrame)>>
    : std::true_type {};

template <class Renderer, class = void> struct HasLocalParticleTexture : std::false_type {};

template <class Renderer>
struct HasLocalParticleTexture<Renderer, std::void_t<decltype(&Renderer::prepareTexture)>>
    : std::true_type {};

template <class Input, class = void> struct ParticleSourceRecordable : std::false_type {};

template <class Input>
struct ParticleSourceRecordable<Input,
    std::void_t<decltype(std::declval<ParticleRenderer&>().recordPass(
        std::declval<render_graph::RenderContext&>(),
        std::declval<const RenderFrameContext&>(),
        std::declval<const Input&>(),
        std::declval<const SceneConstants&>()))>> : std::true_type {};

static_assert(!HasLocalParticleDraw<ParticleRenderer>::value);
static_assert(!HasLocalParticleTexture<ParticleRenderer>::value);
static_assert(!ParticleSourceRecordable<core::pmr::Vector<ParticleInstance>>::value);

static_assert(!ParticleRecordable<p::ParticleSceneDrawInput>::value);
static_assert(ParticleRecordable<PreparedParticleFrame>::value);

void rejectedBeforeRecording()
{
    auto device = rhi::createNullDevice();
    ParticleRenderer renderer(*device);
    auto encoder = device->createCommandEncoder({"ParticleInputPreflight"}).takeValue();
    render_graph::RenderContext context(*device, *encoder);
    assert(renderer.recordPass(context, {}, PreparedParticleFrame{}).diagnostics
        == "PARTICLE-PREPARED-GENERATION");
    assert(encoder->recordedCommandCount() == 0);
}

ParticleFramePreparationDesc preparationDesc()
{
    constexpr std::size_t cpuBytes = 4 * 1024 * 1024;
    return {2,
        8,
        32,
        32,
        kBytes,
        kBytes,
        512,
        2,
        cpuBytes,
        core::makeShared<core::CpuMemoryQuota>(cpuBytes),
        true,
        8,
        2048};
}

p::ParticleSceneDrawInput mixedPreparedInput()
{
    RenderResourceRegistry registry({12, 24, kBytes * 8, 0});
    std::array<RenderResourceLease, 3> materials;
    for (unsigned i = 0; i < 2; ++i) {
        core::pmr::Vector<std::uint8_t> pixels(256, static_cast<std::uint8_t>(i ? 255 : 96));
        core::SharedPtr<const p::ParticleTextureImage> image;
        assert(!p::ParticleResourceCapture::captureTexture(
            pixels, {1, 1, rhi::TextureFormat::Rgba8Unorm, 256, 1}, captureDesc(), image));
        auto texture = registry.publish({i, 1, 1}, image);
        assert(texture.status == RenderResourceStatus::Success);
        auto admitted = registry.publish({i + 2, 1, 1}, material(texture.lease));
        assert(admitted.status == RenderResourceStatus::Success);
        materials[i] = admitted.lease;
    }
    materials[2] = registry.publish({4, 1, 1}, material()).lease;
    RenderScene scene(6, &registry);
    RenderSceneUpdateBatch batch(6);
    batch.revision = 73;
    const auto add = [&](std::uint32_t id, const auto& source, unsigned binding) {
        core::SharedPtr<const p::ParticleDrawResource> data;
        assert(!p::ParticleResourceCapture::captureParticles(source, captureDesc(), data));
        const auto admitted = registry.publish({5 + id, 1, 1}, data);
        assert(admitted.status == RenderResourceStatus::Success);
        batch.upserts.push_back(proxy({id, 1}, admitted.lease, materials[binding], id));
    };
    auto source = values(9);
    source[0].isTextured = true;
    source.resize(3, source[0]);
    source[1].position.x = 4;
    source[1].visualFamily = ParticleVisualFamily::SpriteAdditive;
    source[1].billboardMode = 2;
    source[1].flipbookTilesX = 2;
    source[2].position.x = 1;
    add(0, source, 0);
    source = values(-3);
    source[0].isTextured = true;
    add(1, source, 1);
    for (unsigned id : {2u, 3u}) {
        source = values(static_cast<float>(id * 10));
        source[0].visualFamily = ParticleVisualFamily::Trail;
        source.resize(2, source[0]);
        source[1].trailIndex = 1;
        source[1].position.x += 1;
        add(id, source, 2);
    }
    source = values(4);
    source[0].visualFamily = ParticleVisualFamily::Beam;
    source[0].isTextured = true;
    source.resize(4, source[0]);
    for (unsigned i = 0; i < 4; ++i) {
        source[i].emitterIndex = i / 2;
        source[i].position.z = static_cast<float>(i);
    }
    add(4, source, 1);
    source = values();
    source[0].visualFamily = ParticleVisualFamily::MeshParticle;
    source[0].meshAssetId = "debris_rock";
    add(5, source, 2);
    assert(scene.apply(batch) == RenderSceneStatus::Success);
    RenderDrawPacket packet(6);
    RenderView view;
    view.cull = false;
    assert(scene.buildDrawPacket(view, packet) == RenderSceneStatus::Success);
    p::ParticleSceneDrawInput result;
    auto config = inputDesc();
    config.maxProxies = 8;
    config.maxParticles = 32;
    assert(!p::ParticleSceneDrawInput::build(packet, registry, SceneConstants{}, config, result));
    return result;
}

ParticleRendererDesc preparedRendererDesc()
{
    ParticleRendererDesc desc;
    desc.shaderPath = ARP_SHADER_DIR "/particles.slang";
    desc.trailBeamShaderPath = ARP_SHADER_DIR "/trail_beam.slang";
    desc.meshParticleShaderPath = ARP_SHADER_DIR "/mesh_particle.slang";
    desc.colorFormat = rhi::TextureFormat::Bgra8Unorm;
    desc.extent = {320, 180};
    desc.maxParticles = 32;
    return desc;
}

void preparedOwnershipAndAdmission()
{
    auto device = rhi::createNullDevice();
    tests::CapabilityOverrideDevice observed(*device, nullptr);
    observed.observeDescriptorWrites();
    tests::ParticleRecordingTrace trace;
    trace.observeWrites(observed);
    ParticleRenderer renderer(observed);
    assert(renderer.create(preparedRendererDesc()).success);
    const auto config = preparationDesc();
    auto input = mixedPreparedInput();
    PreparedParticleFrame prepared;
    const auto accepted = renderer.prepareFrame(input, config, prepared);
    if (!accepted.success)
        std::fprintf(stderr, "particle preparation: %s\n", accepted.diagnostics.c_str());
    assert(accepted.success && prepared.valid() && prepared.revision() == 73);
    const auto recorded = trace.record(observed, renderer, prepared, preparedRendererDesc(), 9);
    assert(recorded.size() == 9);
    const auto& first = recorded.front();
    for (unsigned i = 0; i < recorded.size(); ++i) {
        const auto& draw = recorded[i];
        for (unsigned j = 0; j < i; ++j)
            assert(!(draw.vertices == recorded[j].vertices));
    }
    const auto position = [&](unsigned draw) {
        static_assert(offsetof(ParticleVertex, worldPosition) == 0);
        static_assert(offsetof(TrailBeamVertex, worldPosition) == 0);
        std::array<float, 3> value;
        const auto& bytes = trace.geometry(recorded[draw].vertices);
        assert(bytes.size() >= sizeof(value));
        std::memcpy(value.data(), bytes.data(), sizeof(value));
        return value;
    };
    // Observe the ordered source geometry, not a copied proxy ID. The three
    // runs from proxy 0 remain around its intervening additive state.
    assert(position(0)[0] == 9 && position(1)[0] == 4 && position(2)[0] == 1);
    assert(position(3)[0] == -3);
    assert(recorded[0].pipeline && recorded[1].pipeline
        && recorded[1].pipeline != recorded[0].pipeline
        && recorded[2].pipeline == recorded[0].pipeline
        && recorded[3].pipeline == recorded[0].pipeline);
    assert(std::get<ParticlePushConstants>(recorded[0].push).visualFamily
        == static_cast<unsigned>(ParticleVisualFamily::SpriteAlpha));
    const auto push = std::get<ParticlePushConstants>(recorded[1].push);
    assert(push.visualFamily == static_cast<unsigned>(ParticleVisualFamily::SpriteAdditive));
    assert(push.billboardMode == 2 && push.flipbookTilesX == 2);
    for (unsigned i : {4u, 5u, 6u, 7u})
        assert(recorded[i].count == 6 && !recorded[i].indexed && !recorded[i].indices.isValid());
    assert(position(4)[0] == 20 && position(5)[0] == 30);
    assert(position(6)[2] == 0 && position(7)[2] == 2);
    assert(std::get<TrailBeamPushConstants>(recorded[7].push).isTextured == 1);
    assert(recorded[8].indexed && recorded[8].indices.isValid());
    assert(recorded[0].texture == recorded[2].texture
        && !(recorded[0].texture == recorded[3].texture)
        && !(recorded[0].texture == recorded[4].texture)
        && !(recorded[3].texture == recorded[4].texture));
    auto coldInput = mixedPreparedInput();
    const auto rejects = [&](auto budget, const char* diagnostic) {
        const auto rejected = renderer.prepareFrame(coldInput, budget, prepared);
        assert(!rejected.success && rejected.diagnostics == diagnostic);
        assert(
            trace.record(observed, renderer, prepared, preparedRendererDesc(), 9).front().vertices
            == first.vertices);
    };
    auto small = config;
    small.contractVersion = 1;
    rejects(small, "PARTICLE-PREPARE-BUDGET");
    small = config;
    small.maxResidentTextureBindings = 0;
    rejects(small, "PARTICLE-PREPARE-BUDGET");
    small = config;
    small.allowPrototypeMesh = false;
    rejects(small, "PARTICLE-PREPARE-MESH-PROTOTYPE-OPT-IN");
    small = config;
    small.maxDraws = 8;
    rejects(small, "PARTICLE-PREPARE-DRAW-CAPACITY");
    small = config;
    small.maxVertexBytes = 1;
    rejects(small, "PARTICLE-PREPARE-GEOMETRY-BUDGET");
    small = config;
    small.maxIndexBytes = 0;
    rejects(small, "PARTICLE-PREPARE-GEOMETRY-BUDGET");
    small = config;
    small.maxTextureUploads = 1;
    rejects(small, "PARTICLE-PREPARE-TEXTURE-BUDGET");
    small = config;
    small.maxTextureBytes = 511;
    rejects(small, "PARTICLE-PREPARE-TEXTURE-BUDGET");
    small = config;
    small.maxCpuBytes = 128;
    small.quota = core::makeShared<core::CpuMemoryQuota>(128);
    rejects(small, "PARTICLE-PREPARE-CPU-BUDGET");
    RendererResult foreignResult;
    std::thread foreign([&] {
        foreignResult = renderer.prepareFrame(coldInput, config, prepared);
    });
    foreign.join();
    assert(!foreignResult.success && foreignResult.diagnostics == "PARTICLE-PREPARE-WRONG-THREAD");
    assert(trace.record(observed, renderer, prepared, preparedRendererDesc(), 9).front().vertices
        == first.vertices);
    observed.failObjectCreation("PreparedParticleImage");
    rejects(config, "TEST-OBJECT-CREATE-FAILED");
    observed.failObjectCreation({});
    observed.failDescriptorSetAllocation(1);
    rejects(config, "TEST-DESCRIPTOR-SET-ALLOCATION-FAILED");
    observed.failDescriptorSetAllocation();
    observed.failDescriptorWrites(0);
    rejects(config, "TEST-DESCRIPTOR-WRITE-FAILED");
    observed.failDescriptorWrites();
    observed.failBufferCreation("PreparedParticleVertices");
    rejects(config, "TEST-BUFFER-CREATE-FAILED");
    observed.failBufferCreation({});
    observed.failBufferWrites("PreparedParticleVertices", true, 2);
    rejects(config, "TEST-BUFFER-UPLOAD-FAILED-AFTER-WRITE");
    observed.failBufferWrites({});
    // A second preparation cannot mutate the accepted candidate's descriptors
    // or buffers; retain both while deleting the input and resource registry.
    PreparedParticleFrame second;
    const auto beforeWarm = device->queue().submitCount();
    assert(renderer.prepareFrame(input, config, second).success);
    const auto secondRecorded = trace.record(observed, renderer, second, preparedRendererDesc(), 9);
    assert(!(secondRecorded.front().vertices == first.vertices));
    assert(device->queue().submitCount() == beforeWarm);
    for (std::size_t i = 0; i < recorded.size(); ++i)
        assert(secondRecorded[i].texture == recorded[i].texture);
    input = {};
    assert(trace.record(observed, renderer, prepared, preparedRendererDesc(), 9).front().vertices
        == first.vertices);
    assert(renderer.create(preparedRendererDesc()).success);
    auto encoder = device->createCommandEncoder({"StalePreparedParticles"}).takeValue();
    render_graph::RenderContext context(*device, *encoder);
    assert(
        renderer.recordPass(context, {}, prepared).diagnostics == "PARTICLE-PREPARED-GENERATION");
    assert(encoder->recordedCommandCount() == 0);
}

void immutableTextureReuseAndPinnedAdmission()
{
    auto device = rhi::createNullDevice();
    tests::CapabilityOverrideDevice observed(*device, nullptr);
    observed.observeDescriptorWrites();
    ParticleRenderer renderer(observed);
    tests::ParticleRecordingTrace trace;
    const auto record = [&](const PreparedParticleFrame& frame) {
        return trace.record(observed, renderer, frame, preparedRendererDesc(), 9);
    };
    assert(renderer.create(preparedRendererDesc()).success);
    auto config = preparationDesc();
    config.allowPrototypeMesh = false;
    config.maxResidentTextureBindings = 4;
    config.maxResidentTextureBytes = 1024;
    auto inputA = independentInput(true);
    auto inputB = independentInput(true);
    auto inputC = independentInput(true);
    PreparedParticleFrame frameA, frameB, current;
    const auto before = device->queue().submitCount();
    assert(renderer.prepareFrame(inputA, config, frameA).success);
    const auto recordedA = record(frameA);
    assert(recordedA.size() == 2);
    assert(device->queue().submitCount() == before + 2);
    // Reuse is based on immutable ownership, not identical registry IDs/bytes.
    assert(renderer.prepareFrame(inputB, config, frameB).success);
    const auto recordedB = record(frameB);
    assert(recordedB.size() == recordedA.size());
    assert(device->queue().submitCount() == before + 4);
    for (std::size_t i = 0; i < recordedA.size(); ++i)
        assert(!(recordedB[i].texture == recordedA[i].texture));
    const auto afterCold = device->queue().submitCount();
    auto warmOnly = config;
    warmOnly.maxTextureUploads = 0;
    warmOnly.maxTextureBytes = 0;
    observed.failObjectCreation("PreparedParticleImage");
    observed.failDescriptorSetAllocation();
    assert(renderer.prepareFrame(inputA, warmOnly, current).success);
    const auto warm = record(current);
    for (std::size_t i = 0; i < recordedA.size(); ++i)
        assert(warm[i].texture == recordedA[i].texture);
    assert(device->queue().submitCount() == afterCold);
    // Only the per-candidate depth set is allocated; texture descriptors are shared.
    assert(observed.descriptorSetAllocationAttempts() == 1);
    observed.failObjectCreation({});
    const auto vertices = warm.front().vertices;
    const auto writes = observed.bufferWriteAttempts();
    {
        const auto rejected = renderer.prepareFrame(inputC, config, current);
        assert(!rejected.success && rejected.diagnostics == "PARTICLE-PREPARE-TEXTURE-RESIDENCY");
        assert(record(current).front().vertices == vertices);
        const auto pinned = record(frameA);
        for (std::size_t i = 0; i < recordedA.size(); ++i)
            assert(pinned[i].texture == recordedA[i].texture);
        assert(
            observed.bufferWriteAttempts() == writes && device->queue().submitCount() == afterCold);
    }
    // Binding bytes are independently bounded, even when the slot count fits.
    auto small = config;
    small.maxResidentTextureBindings = 8;
    small.maxResidentTextureBytes = 256;
    assert(renderer.prepareFrame(inputC, small, current).diagnostics
        == "PARTICLE-PREPARE-TEXTURE-RESIDENCY");
    frameB = {};
    const auto beforeC = device->queue().submitCount();
    assert(renderer.prepareFrame(inputC, config, current).success);
    assert(device->queue().submitCount() == beforeC + 2);
    const auto pinned = record(frameA);
    for (std::size_t i = 0; i < recordedA.size(); ++i)
        assert(pinned[i].texture == recordedA[i].texture);
    // A is still pinned by an older frame; it is never evicted to fit B.
    assert(renderer.prepareFrame(inputB, config, current).diagnostics
        == "PARTICLE-PREPARE-TEXTURE-RESIDENCY");
    frameA = {};
    const auto validC = record(current);
    // Admission can evict unused A, but a late geometry failure publishes no B.
    observed.failBufferWrites("PreparedParticleVertices", true, 0);
    const auto afterC = device->queue().submitCount();
    assert(renderer.prepareFrame(inputB, config, current).diagnostics
        == "TEST-BUFFER-UPLOAD-FAILED-AFTER-WRITE");
    const auto afterRejected = record(current);
    for (std::size_t i = 0; i < validC.size(); ++i)
        assert(afterRejected[i].texture == validC[i].texture
            && afterRejected[i].vertices == validC[i].vertices);
    assert(device->queue().submitCount() == afterC + 2);
    observed.failBufferWrites({});
    const auto afterFailure = device->queue().submitCount();
    assert(renderer.prepareFrame(inputB, config, current).success);
    assert(device->queue().submitCount() == afterFailure + 2);
    // A failed candidate cannot leave a partial cache hit on retry.
    inputA = {};
    inputB = {};
    inputC = {};
    assert(current.valid());
    current = {};
    assert(renderer.create(preparedRendererDesc()).success);
    if (config.quota->liveBytes())
        std::fprintf(stderr,
            "Particle cache remaining CPU bytes: %llu\n",
            static_cast<unsigned long long>(config.quota->liveBytes()));
    assert(config.quota->liveBytes() == 0);
    std::puts(
        "Prepared particle cache: A->B->A reuse, version separation, pinned residency, eviction and failed-candidate retry PASS");
}

void recordThirtySourceIndependentFrames()
{
    auto device = rhi::createNullDevice();
    tests::CapabilityOverrideDevice observed(*device, nullptr);
    observed.observeDescriptorWrites();
    ParticleRenderer renderer(observed);
    const auto desc = preparedRendererDesc();
    const auto created = renderer.create(desc);
    if (!created.success)
        std::fprintf(stderr, "particle creation: %s\n", created.diagnostics.c_str());
    assert(created.success);
    auto input = mixedPreparedInput();
    PreparedParticleFrame prepared;
    const auto built = renderer.prepareFrame(input, preparationDesc(), prepared);
    assert(built.success && prepared.valid());
    tests::ParticleRecordingTrace trace;
    assert(trace.record(observed, renderer, prepared, desc, 9).size() == 9);
    PreparedParticleFrame later;
    const auto beforeWarm = device->queue().submitCount();
    assert(renderer.prepareFrame(input, preparationDesc(), later).success);
    assert(device->queue().submitCount() == beforeWarm);
    {
        render_graph::FrameGraph graph(observed);
        graph.setPassCullingEnabled(false);
        const auto target = graph.importTexture(device
                ->createTexture({"ParticleBackbuffer",
                    {desc.extent.width, desc.extent.height, 1},
                    desc.colorFormat,
                    rhi::TextureUsage::RenderAttachment,
                    rhi::MemoryUsage::GpuOnly,
                    rhi::ResourceState::Present})
                .takeValue());
        Scene2DRenderPipeline pipeline({});
        RenderPipelineFrameFeatures features;
        features.particleInputs = prepared;
        features.particlesWithColor = [](render_graph::RenderContext&,
                                          const RenderGraphColorTargetContext&) {};
        assert(pipeline.composeGraph(graph, target, {}, std::move(features)).success);
        const auto compiled = graph.compile();
        assert(compiled.passes().front().name == "Particles");
        const auto& uses = compiled.passResourceUses().front();
        assert(std::count_if(uses.begin(), uses.end(), [](const auto& use) {
            return use.access == render_graph::ResourceAccess::Read
                && use.state == rhi::ResourceState::ShaderRead;
        }) == 4);
    }
    input = {};
    const auto writesBefore = observed.bufferWriteAttempts();
    observed.failDescriptorWrites();
    const auto before = device->queue().submitCount();
    for (unsigned frame = 0; frame < 30; ++frame) {
        render_graph::FrameGraph graph(observed);
        const auto target = graph.createTransientTexture({"OwnedParticleTarget",
            {320, 180, 1},
            desc.colorFormat,
            rhi::TextureUsage::RenderAttachment,
            rhi::MemoryUsage::Transient,
            rhi::ResourceState::Undefined,
            1});
        rhi::CommandEncoderDesc encoder{"OwnedParticleFrame"};
        encoder.maxVertexBufferSlots = 1;
        encoder.maxIndexContentObservations = 1;
        encoder.maxIndexContentMetadataBytes =
            rhi::CommandEncoderDesc::indexContentMetadataBytesRequired(1);
        graph.setCommandEncoderDesc(std::move(encoder));
        graph.addPass("OwnedParticleClear")
            .write(target, rhi::ResourceState::ColorAttachment)
            .execute([&graph, target, &desc](render_graph::RenderContext& context) {
                rhi::RenderPassDesc clear;
                clear.label = "OwnedParticleClear";
                clear.colorAttachments.push_back({"OwnedParticleTarget",
                    graph.texture(target).id(),
                    desc.colorFormat,
                    rhi::LoadOp::Clear,
                    rhi::StoreOp::Store});
                auto pass = context.commands().beginRenderPass(clear);
                assert(pass && pass.value()->end().ok());
            });
        auto particlePass = graph.addPass("OwnedParticleFrame");
        prepared.declareSampledReads(graph, particlePass);
        particlePass.write(target, rhi::ResourceState::ColorAttachment)
            .execute([prepared, &renderer, &graph, target, frame, &desc](
                         render_graph::RenderContext& context) {
                RenderFrameContext view;
                view.frame.success = true;
                view.frame.frameSerial = frame + 1;
                view.frame.frameIndex = frame % 2;
                view.colorTarget.extent = desc.extent;
                view.colorTarget.format = desc.colorFormat;
                view.colorTarget.finalState = rhi::ResourceState::ColorAttachment;
                view.colorTexture = &graph.texture(target);
                const auto recorded = renderer.recordPass(context, view, prepared);
                if (!recorded.success)
                    std::fprintf(
                        stderr, "prepared particle record: %s\n", recorded.diagnostics.c_str());
                assert(recorded.success);
            });
        const auto compiled = graph.compile();
        assert(compiled.passes().back().name == "OwnedParticleFrame");
        unsigned images = 0, white = 0, depth = 0;
        for (const auto& use : compiled.passResourceUses().back()) {
            if (use.state != rhi::ResourceState::ShaderRead)
                continue;
            assert(use.access == render_graph::ResourceAccess::Read);
            if (use.resourceName == "PreparedParticleImage")
                ++images;
            else if (use.resourceName == "ParticleFallbackWhiteTexture")
                ++white;
            else if (use.resourceName == "ParticleDepthFallbackTexture")
                ++depth;
            else
                assert(false);
        }
        assert(images == 2 && white == 1 && depth == 1);
        graph.execute(compiled);
    }
    assert(device->queue().submitCount() == before + 30);
    assert(observed.bufferWriteAttempts() == writesBefore && observed.descriptorWriteMask() == 0);
    std::puts(
        "Prepared particles: 30 frames / 270 draws; distinct images, ordered sprite states, independent trails/beams and mesh prototype");
}
} // namespace

int main(int argc, char** argv)
{
    captureOwnershipAndRejection();
    exactResourcesAndPreparedCancellation();
    rejectedBeforeRecording();
    preparedOwnershipAndAdmission();
    immutableTextureReuseAndPinnedAdmission();
    const auto texturedLifetime = independentInput(true);
    assert(texturedLifetime.particleCount() == 2);
    const auto* texture = dynamic_cast<const p::ParticleTextureImage*>(
        texturedLifetime.blocks()[1].material->texture()->data.get());
    assert(texture && texture->bytes()[0] == 1);
    auto independent = independentInput();
    assert(independent.blocks()[0].particles->values()[0].textureAssetId.size() > 32);
    if (argc == 2 && !std::strcmp(argv[1], "--null-hidden-frame"))
        recordThirtySourceIndependentFrames();
}
