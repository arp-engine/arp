#include "3d/fog_render_capture.h"
#include "3d/scene_3d.h"
#include "core/math/matrix_validation.h"
#include "reflection/reflection.h"
#include "reflection/serialization.h"
#include "renderer/render_graph/compiled_frame_graph.h"
#include "renderer/scene/render_scene.h"
#include "renderer/temporal/jitter.h"
#include "renderer/volumetric_fog/volumetric_fog_feature.h"
#include "renderer/world/proxy_render_runtime.h"
#include "rhi/backends/null/null_backend.h"
#include "rhi/semantics/render_target_coordinates.h"
#include "script/runtime/module_registration.h"
#include "tests/fixtures/capability_override_device.h"

#include <cassert>
#include <iostream>
#include <limits>
#include <string_view>

namespace arp::reflection::generated {
bool register_fog_contract_reflection(arp::script::ModuleRegistration*);
}

using namespace arp;
using namespace renderer::fog;

core::SharedPtr<const renderer::RenderFogResource> captureFog(
    const scene3d::Scene3DRenderQueue& scene)
{
    constexpr std::size_t bytes = 64u * 1024u;
    renderer::FogResourceCaptureDesc desc{
        1, 64, bytes, core::makeShared<core::CpuMemoryQuota>(bytes)};
    core::SharedPtr<const renderer::RenderFogResource> resource;
    const auto* diagnostic = scene3d::FogRenderCapture::capture(scene, desc, resource);
    if (diagnostic)
        std::cerr << diagnostic << '\n';
    assert(!diagnostic && resource);
    return resource;
}

void components()
{
    scene::Scene scene;
    auto& root = scene.createObject("environment");
    auto& global = root.addComponent<scene3d::VolumetricFogComponent>();
    auto& region = scene.createObject("region");
    auto& local = region.addComponent<scene3d::LocalFogVolumeComponent>();
    scene::Transform transform;
    transform.translation = {4, 2, 10};
    transform.scale = {-2, 3, 4};
    transform.rotation = core::Quat::fromAxisAngle({0, 1, 0}, 0.4f);
    region.set_local_transform(transform);
    const auto extract = [&]() {
        return scene3d::Scene3DRenderExtractor{}.extract(scene, scene.extractTraversalSnapshot({}));
    };
    auto result = extract();
    assert(result.ok() && result.queue().hasFog() && result.queue().fogVolumes().size() == 1);
    core::pmr::Vector<FogGpuVolume> upload;
    auto captured = captureFog(result.queue());
    upload.assign(captured->volumes().begin(), captured->volumes().end());
    assert(upload.size() == 1);
    assert(upload[0].velocity.w == 1);
    auto center = core::transformPoint(upload[0].worldToLocal, transform.translation);
    assert(core::length(center) < 0.0001f);
    auto contrasted = local.fog();
    contrasted.noiseContrast = 3.0f;
    assert(local.set_fog(contrasted));
    captured = captureFog(extract().queue());
    upload.assign(captured->volumes().begin(), captured->volumes().end());
    assert(upload[0].velocity.w == 3.0f);
    auto& duplicate =
        scene.createObject("duplicate").addComponent<scene3d::VolumetricFogComponent>();
    assert(extract().diagnostic().code == scene3d::Scene3DDiagnosticCode::DuplicateGlobalFog);
    duplicate.setEnabled(false);
    assert(extract().ok());
    global.setEnabled(false);
    assert(!extract().queue().hasFog() && extract().queue().fogVolumes().size() == 1);
    transform.scale.y = 0;
    region.set_local_transform(transform);
    assert(extract().diagnostic().code == scene3d::Scene3DDiagnosticCode::InvalidFog);
    local.setEnabled(false);
    assert(extract().ok());
    auto invalid = global.fog();
    invalid.density = -1;
    assert(!global.set_fog(invalid));
    invalid = global.fog();
    invalid.anisotropy = 1;
    assert(!global.set_fog(invalid));
    auto d = local.fog();
    d.noiseScale = 0;
    assert(!local.set_fog(d));
    d = local.fog();
    d.noiseContrast = 0.5f;
    assert(!local.set_fog(d));
    d.noiseContrast = std::numeric_limits<float>::infinity();
    assert(!local.set_fog(d));
    d = local.fog();
    d.noiseStrength = std::numeric_limits<float>::quiet_NaN();
    assert(!local.set_fog(d));
    assert(reflection::generated::register_fog_contract_reflection(nullptr));
    scene3d::LocalFogVolumeDesc authored;
    authored.shape = scene3d::FogVolumeShape::Sphere;
    authored.noiseSeed = std::numeric_limits<std::uint32_t>::max();
    authored.noiseVelocity = {2, 3, 4};
    authored.noiseContrast = 3.0f;
    const auto yaml = reflection::serialize_to_yaml(reflection::object(authored));
    if (!yaml.success)
        std::cerr << yaml.diagnostics << std::endl;
    assert(yaml.success);
    const auto restored = reflection::deserialize_from_yaml(yaml.yaml);
    if (!restored.success)
        std::cerr << restored.diagnostics << '\n';
    assert(restored.success);
    const auto* roundtrip = restored.value.cast<scene3d::LocalFogVolumeDesc*>();
    assert(roundtrip && roundtrip->shape == authored.shape
        && roundtrip->noiseSeed == authored.noiseSeed && roundtrip->noiseVelocity.z == 4
        && roundtrip->noiseContrast == 3.0f);
    auto overflow = yaml.yaml;
    const auto at = overflow.find("4294967295");
    assert(at != overflow.npos);
    overflow.replace(at, 10, "4294967296");
    assert(!reflection::deserialize_from_yaml(overflow).success);
}

void ownedEnvironment()
{
    using namespace renderer;
    using namespace renderer;
    constexpr std::size_t bytes = 64u * 1024u;
    auto quota = core::makeShared<core::CpuMemoryQuota>(bytes);
    FogResourceCaptureDesc desc{1, 4, bytes, quota};
    core::SharedPtr<const RenderFogResource> resource;
    core::Mat4 expected;
    {
        scene3d::VolumetricFogDesc global;
        global.density = .04f;
        RenderFogVolumeInput volume;
        // A nonuniform parent followed by rotation retains affine shear.
        volume.localToWorld = core::multiply(core::Mat4::scale({2, 3, 4}),
            core::multiply(core::Mat4::translation({5, 7, 9}),
                core::Mat4::rotation(core::Quat::fromAxisAngle({0, 0, 1}, .7f))));
        volume.medium.noiseContrast = 3;
        expected = core::inverse(volume.localToWorld);
        assert(!RenderFogResourceCapture::capture(global, {&volume, 1}, desc, resource));
        global.density = -1;
        volume.medium.density = -1;
        volume.localToWorld = core::Mat4::scale({0, 0, 0});
    }
    assert(resource->global()->density == .04f && resource->volumes().size() == 1);
    assert(resource->volumes()[0].worldToLocal.m == expected.m);
    assert(resource->volumes()[0].velocity.w == 3);
    assert(quota->liveBytes() >= resource->ownedBytes());
    const auto accepted = resource;
    const auto rejected = [&](const std::optional<scene3d::VolumetricFogDesc>& global,
                              core::ArrayView<RenderFogVolumeInput> volumes,
                              const FogResourceCaptureDesc& limits,
                              const char* expectedId) {
        const auto* id = RenderFogResourceCapture::capture(global, volumes, limits, resource);
        assert(id && std::string_view(id) == expectedId && resource == accepted);
    };
    scene3d::VolumetricFogDesc invalid;
    invalid.density = -1;
    rejected(invalid, {}, desc, "FOG-INVALID-GLOBAL");
    invalid = {};
    invalid.scatteringColor.x = std::numeric_limits<float>::quiet_NaN();
    rejected(invalid, {}, desc, "FOG-INVALID-GLOBAL");
    RenderFogVolumeInput volume;
    volume.medium.noiseContrast = .5f;
    rejected({}, {&volume, 1}, desc, "FOG-INVALID-VOLUME");
    volume.medium = {};
    volume.localToWorld = core::Mat4::scale({0, 1, 1});
    rejected({}, {&volume, 1}, desc, "FOG-SINGULAR-TRANSFORM");
    volume.localToWorld = core::Mat4::identity();
    volume.localToWorld.m[12] = .5f;
    rejected({}, {&volume, 1}, desc, "FOG-SINGULAR-TRANSFORM");
    auto badDesc = desc;
    badDesc.contractVersion = 2;
    rejected({}, {}, badDesc, "FOG-RESOURCE-CAPTURE-VERSION");
    badDesc = desc;
    badDesc.maxLocalVolumes = 0;
    rejected({}, {}, badDesc, "FOG-RESOURCE-CAPTURE-BUDGET");
    std::array<RenderFogVolumeInput, 5> excess{};
    rejected({}, excess, desc, "FOG-VOLUME-BUDGET");
    badDesc = desc;
    badDesc.quota = core::makeShared<core::CpuMemoryQuota>(1);
    rejected({}, {}, badDesc, "FOG-RESOURCE-CAPTURE-BUDGET");
    badDesc = desc;
    badDesc.maxCpuBytes = sizeof(RenderFogResource);
    badDesc.quota = core::makeShared<core::CpuMemoryQuota>(badDesc.maxCpuBytes);
    rejected({}, {}, badDesc, "FOG-RESOURCE-CAPTURE-CPU-BUDGET");

    RenderResourceRegistry registry({2, 8, bytes * 4u, 0});
    const auto publication = registry.publish({0, 1, 1}, resource);
    assert(publication.status == RenderResourceStatus::Success);
    RenderScene scene(1, &registry);
    RenderSceneUpdateBatch batch(1);
    batch.revision = 1;
    batch.environment = RenderEnvironment{};
    batch.environment->fog = publication.lease;
    RenderProxy proxy;
    proxy.properties.id = {0, 1};
    proxy.payload = LightProxy{};
    batch.upserts.push_back(proxy);
    assert(scene.apply(batch) == RenderSceneStatus::Success);
    RenderDrawPacket packet(1);
    assert(scene.buildDrawPacket({}, packet) == RenderSceneStatus::Success);
    batch.revision = 2;
    batch.upserts[0].properties.worldTransform.m[3] = 99;
    ++batch.environment->fog->id.generation;
    assert(scene.apply(batch) == RenderSceneStatus::InvalidResource);
    *batch.environment->fog = publication.lease;
    ++batch.environment->fog->id.version;
    assert(scene.apply(batch) == RenderSceneStatus::InvalidResource);
    *batch.environment->fog = publication.lease;
    RenderResourceRegistry foreign({1, 2, bytes, 0});
    batch.environment->fog = foreign.publish({0, 1, 1}, resource).lease;
    assert(scene.apply(batch) == RenderSceneStatus::InvalidResource);
    assert(scene.revision() == 1 && scene.find({0, 1})->properties.worldTransform.m[3] == 0);

    invalid = {};
    invalid.density = -1;
    const auto badResource =
        core::makeShared<RenderFogResource>(invalid, core::ArrayView<RenderFogVolumeInput>{});
    const auto badPublication = registry.publish({1, 1, 1}, badResource);
    assert(badPublication.status == RenderResourceStatus::Success);
    batch.environment->fog = badPublication.lease;
    assert(scene.apply(batch) == RenderSceneStatus::InvalidEnvironment);
    assert(scene.revision() == 1 && packet.environment.fog->data == resource);

    // Candidate environment and proxy remain unpublished until both owners commit.
    core::SharedPtr<const RenderFogResource> replacement;
    scene3d::VolumetricFogDesc changed;
    changed.density = .08f;
    assert(!RenderFogResourceCapture::capture(changed, {}, desc, replacement));
    RenderResourcePublication next{{0, 1, 2}, replacement};
    core::pmr::Vector<RenderResourceLease> leases;
    leases.reserve(1);
    assert(registry.prepareBatch({&next, 1}, leases) == RenderResourceStatus::Success);
    batch.environment->fog = leases[0];
    assert(scene.prepare(batch, RenderResourceValidation::PreparedOrPublished)
        == RenderSceneStatus::Success);
    assert(!scene.commitPrepared() && scene.revision() == 1);
    assert(scene.buildPreparedDrawPacket(packet) == RenderSceneStatus::Success);
    assert(packet.environment.fog->data == replacement);
    registry.discardPrepared();
    assert(!scene.commitPrepared() && scene.revision() == 1);
    scene.discardPrepared();
    assert(scene.buildDrawPacket({}, packet) == RenderSceneStatus::Success);
    assert(packet.environment.fog->data == resource
        && scene.find({0, 1})->properties.worldTransform.m[3] == 0);
    assert(registry.prepareBatch({&next, 1}, leases) == RenderResourceStatus::Success);
    batch.environment->fog = leases[0];
    assert(scene.prepare(batch, RenderResourceValidation::PreparedOrPublished)
        == RenderSceneStatus::Success);
    assert(registry.commitPrepared() && scene.commitPrepared());
    assert(scene.buildDrawPacket({}, packet) == RenderSceneStatus::Success);
    assert(packet.environment.fog->data == replacement
        && scene.find({0, 1})->properties.worldTransform.m[3] == 99);
    assert(registry.retire(leases[0].id) == RenderResourceStatus::Success);
    batch.revision = 3;
    batch.environment.reset();
    assert(scene.apply(batch) == RenderSceneStatus::Success);
    assert(scene.buildDrawPacket({}, packet) == RenderSceneStatus::Success);
    assert(packet.environment.fog->data == replacement);

    // Complete snapshots pin state even when their producers immediately disappear.
    ProxyRenderRuntime runtime({1, 2, 2}, &registry);
    RenderState state;
    state.stamp = {7, 1, 1, 1, .05};
    state.environment = packet.environment;
    RenderProxyState object;
    object.id = {0, 1};
    object.payload = LightProxy{};
    object.positionMode = RenderPositionMode::Interpolate;
    state.objects.push_back(object);
    RenderEvents birth;
    birth.epoch = 7;
    birth.tick = 1;
    birth.firstSequence = birth.lastSequence = 1;
    birth.simulationTime = .05;
    birth.records.push_back({RenderLifecycleKind::Created, object});
    assert(runtime.commit(state, {&birth, 1}));
    state.stamp = {7, 2, 2, 1, .10};
    state.objects[0].properties.worldTransform.m[3] = 10;
    assert(runtime.commit(state, {}));
    const auto stamp = state.stamp;
    state.environment = {};
    for (int frame = 0; frame < 30; ++frame) {
        runtime.updateDisplay(.01, stamp);
        assert(runtime.renderScene().buildDrawPacket({}, packet) == RenderSceneStatus::Success);
        assert(packet.environment.fog->data == replacement);
        assert(dynamic_cast<const RenderFogResource*>(packet.environment.fog->data.get())
                   ->global()
                   ->density
            == .08f);
    }
    assert(packet.proxies.front().properties.worldTransform.m[3] == 10);
    assert(runtime.displayFrames() == 30);
    state.stamp = {7, 3, 3, 1, .15};
    assert(runtime.commit(state, {}));
    assert(runtime.renderScene().buildDrawPacket({}, packet) == RenderSceneStatus::Success);
    assert(!packet.environment.fog);
}

void contracts()
{
    auto device = rhi::createNullDevice();
    assert(device);
    FogConfig config;
    config.distance = 100;
    FogGrid grid;
    assert(planFog(config, {1920, 1080}, device->capabilities(), grid).success);
    assert(grid.width == 160 && grid.height == 90 && grid.depth == 64);
    assert(grid.budgetBytes
        == (grid.cells * 128u + sizeof(FogConstants)
               + std::uint64_t(config.maxLocalVolumes) * sizeof(FogGpuVolume)
               + 1920ull * 1080u * 8u)
                * config.framesInFlight
            + kFogHistoryStride);
    // History is now the largest binding; admitting only 32 bytes/cell is wrong.
    auto smallBinding = device->capabilities();
    smallBinding.computeResources.maxStorageBufferBindingSizeBytes = grid.cells * 32u;
    FogGrid refused;
    assert(planFog(config, {1920, 1080}, smallBinding, refused).diagnostic == "FOG-STORAGE-LIMIT");
    config.gpuBudgetBytes = 1;
    assert(planFog(config, {1920, 1080}, device->capabilities(), grid).diagnostic
        == "FOG-MEMORY-BUDGET");
    config.gpuBudgetBytes = 512ull * 1024 * 1024;
    config.pixelsPerCell = std::numeric_limits<std::uint32_t>::max();
    assert(planFog(config, {UINT32_MAX, UINT32_MAX}, device->capabilities(), grid).diagnostic
        == "FOG-GRID-OVERFLOW");
    config.pixelsPerCell = 0;
    auto caps = device->capabilities();
    caps.features.storageBufferBinding = false;
    assert(!planFog(config, {640, 360}, caps, grid).success);
    caps = device->capabilities();
    caps.computeResources.maxStorageBufferBindingSizeBytes = 16;
    assert(planFog(config, {640, 360}, caps, grid).diagnostic == "FOG-STORAGE-LIMIT");
    for (auto backend :
        {rhi::Backend::Null, rhi::Backend::Vulkan, rhi::Backend::Metal, rhi::Backend::WebGPU}) {
        caps = device->capabilities();
        caps.backend = backend;
        caps.computeResources.maxStorageBufferBindingsPerStage = 4;
        assert(planFog(config, {640, 360}, caps, grid).success);
        caps.computeResources.maxStorageBufferBindingsPerStage = 3;
        assert(planFog(config, {640, 360}, caps, grid).diagnostic == "FOG-COMPUTE-LIMIT");
        caps.executionStatuses.clear();
        assert(!planFog(config, {640, 360}, caps, grid).success);
    }
    // A tilted camera and asymmetric world probe expose raster/sampled-Y errors.
    for (auto backend :
        {rhi::Backend::Null, rhi::Backend::Vulkan, rhi::Backend::Metal, rhi::Backend::WebGPU}) {
        auto projection = core::perspective(61, 1.7f, 0.2f, 100);
        const auto view = core::lookAt({1, 5, -8}, {3, 2, 10});
        rhi::semantics::applyProjectionYConvention(projection.m.data(), backend);
        auto rasterVP = core::multiply(projection, view);
        auto sampledVP = rasterVP;
        rhi::semantics::applyRenderTargetSamplingYConvention(sampledVP.m.data(), backend);
        const core::Vec3 point{3, 4, 13};
        const auto clip = core::transformPoint(rasterVP, point);
        const auto sample = core::transformPoint(sampledVP, point);
        const auto sign = rhi::semantics::projectionRequiresYFlip(backend) ? -1.0f : 1.0f;
        assert(std::fabs(sample.y - sign * clip.y) < 0.00001f);
        const auto restored = core::transformPoint(core::inverse(sampledVP), sample);
        assert(core::length(restored - point) < 0.002f);
    }
    assert(integratedLength(0, 4) == 4);
    assert(std::fabs(integratedLength(0.2f, 8) - (1 - std::exp(-1.6f)) / 0.2f) < 0.00001f);
    assert(std::fabs(henyeyGreenstein(0.5f, 0) - 1 / (4 * 3.141592653589793f)) < 0.00001f);
    // Homogeneous integration must be invariant to the number of slices.
    float sum = 0, transmittance = 1;
    for (int i = 0; i < 96; ++i) {
        sum += transmittance * 0.3f * integratedLength(0.2f, 8.0f / 96);
        transmittance *= std::exp(-0.2f * 8 / 96);
    }
    assert(std::fabs(sum - 0.3f * integratedLength(0.2f, 8)) < 0.00001f);

    // Forest streaming left the origin by ~908m and FOG-CAMERA-MATRIX rejected
    // a valid camera. Cover the full 1000m route, all 16 jitter phases and all
    // render-target conventions with the production reconstruction validator.
    for (const auto backend :
        {rhi::Backend::Null, rhi::Backend::Vulkan, rhi::Backend::Metal, rhi::Backend::WebGPU}) {
        for (unsigned step = 0; step <= 1000; ++step) {
            const float distance = float(step);
            const core::Vec3 eye{distance, 8.72790146f + distance * .2f, 3.5f};
            const auto forward =
                core::rotate(core::Quat::fromYawPitchRoll(0, -5.203902f, 0), {0, 0, -1});
            const auto view = core::lookAtRightHanded(eye, eye + forward);
            auto projection =
                core::perspectiveRightHanded(39.7801853952f, 2560.0f / 1440, .1f, 1200);
            rhi::semantics::applyProjectionYConvention(projection.m.data(), backend);
            for (unsigned jitter = 1; jitter <= 16; ++jitter) {
                auto matrix = core::multiply(
                    core::applyProjectionJitter(projection, core::halton23(jitter), 2560, 1440),
                    view);
                rhi::semantics::applyRenderTargetSamplingYConvention(matrix.m.data(), backend);
                assert(core::isApproximateInverse(matrix, core::inverse(matrix), .002f));
            }
        }
    }
}

void factoryAndResizeFailureRecovery()
{
    rhi::Status retained;
    {
        auto device = rhi::createNullDevice();
        tests::CapabilityOverrideDevice proxy(*device, nullptr);
        FogConfig config;
        config.distance = 50;
        config.depthSlices = 8;
        config.pixelsPerCell = 8;
        VolumetricFogFeature feature;
        const FogCreateContext context{proxy, {64, 48}, config, ARP_FOG_SHADER_DIR, 1u, false};

        struct Fault {
            const char* label;
            const char* domain;
        };

        for (const auto& fault : {Fault{"fog_inject", "FOG-COMPUTE-PIPELINE"},
                 Fault{"fog_scatter", "FOG-COMPUTE-PIPELINE"},
                 Fault{"fog_temporal", "FOG-COMPUTE-PIPELINE"},
                 Fault{"fog_integrate", "FOG-COMPUTE-PIPELINE"},
                 Fault{"fog_composite", "FOG-GRAPHICS-PIPELINE"},
                 Fault{"Fog.Descriptors", "FOG-DESCRIPTOR-BUDGET"},
                 Fault{"Fog.EmptyHistory", "FOG-BUFFER-CREATE"},
                 Fault{"Fog.Constants", "FOG-BUFFER-CREATE"},
                 Fault{"Fog.Volumes", "FOG-BUFFER-CREATE"},
                 Fault{"Fog.Medium", "FOG-BUFFER-CREATE"},
                 Fault{"Fog.Scattering", "FOG-BUFFER-CREATE"},
                 Fault{"Fog.History", "FOG-BUFFER-CREATE"},
                 Fault{"Fog.Integrated", "FOG-BUFFER-CREATE"}}) {
            feature.release();
            const auto before = device->memoryStats();
            proxy.failObjectCreation(fault.label);
            const auto refused = feature.create(context);
            assert(!refused.success && refused.diagnostic == fault.domain);
            assert(refused.cause.diagnosticIdView() == "TEST-OBJECT-CREATE-FAILED");
            assert(!feature.created() && !feature.frameReady());
            assert(proxy.objectCreationsAfterFailure() == 0u);
            assert(device->memoryStats().allocatedBytes == before.allocatedBytes
                && device->memoryStats().liveResourceCount == before.liveResourceCount);
            retained = refused.cause;
            proxy.failObjectCreation({});
            assert(feature.create(context).success && feature.frameReady());
        }
        feature.release();
        const auto before = device->memoryStats();
        proxy.failBufferWrites("Fog.EmptyHistory");
        const auto refused = feature.create(context);
        assert(!refused.success && refused.diagnostic == "FOG-HISTORY-INITIALIZE");
        assert(refused.cause.diagnosticIdView() == "TEST-BUFFER-UPLOAD-FAILED");
        assert(!feature.created());
        assert(device->memoryStats().allocatedBytes == before.allocatedBytes
            && device->memoryStats().liveResourceCount == before.liveResourceCount);
        proxy.failBufferWrites({});
        assert(feature.create(context).success);
        const auto originalGrid = feature.grid();
        const auto live = device->memoryStats();
        for (const auto* label :
            {"Fog.Descriptors", "Fog.EmptyHistory", "Fog.History", "Fog.Integrated"}) {
            proxy.failObjectCreation(label);
            const auto resized = feature.resize({32, 32});
            assert(!resized.success
                && resized.cause.diagnosticIdView() == "TEST-OBJECT-CREATE-FAILED");
            assert(proxy.objectCreationsAfterFailure() == 0u);
            assert(feature.created() && feature.frameReady()
                && feature.grid().width == originalGrid.width
                && feature.grid().height == originalGrid.height
                && feature.grid().budgetBytes == originalGrid.budgetBytes);
            assert(device->memoryStats().allocatedBytes == live.allocatedBytes
                && device->memoryStats().liveResourceCount == live.liveResourceCount);
        }
        proxy.failObjectCreation({});
        assert(feature.resize({32, 32}).success && feature.frameReady());
        assert(feature.grid().width == 4u && feature.grid().height == 4u);
    }
    assert(retained.diagnosticIdView() == "TEST-OBJECT-CREATE-FAILED");
}

void smoke(bool spatialAmbient = false, bool translatedCamera = false)
{
    auto device = rhi::createNullDevice();
    FogConfig config;
    config.distance = 50;
    config.depthSlices = 8;
    config.pixelsPerCell = 8;
    VolumetricFogFeature feature;
    assert(!feature.frameReady());
    auto created =
        feature.create({*device, {64, 48}, config, ARP_FOG_SHADER_DIR, 1u, spatialAmbient});
    if (!created.success)
        std::cerr << created.diagnostic << '\n';
    assert(created.success);
    assert(feature.frameReady());
    scene3d::Scene3DRenderQueue scene;
    scene.setFog({});
    renderer::RenderResourceRegistry registry({1, 4, 128u * 1024u, 0});
    renderer::RenderScene renderScene(1, &registry);
    renderer::RenderSceneUpdateBatch batch(1);
    auto published = registry.publish({0, 1, 1}, captureFog(scene));
    assert(published.status == renderer::RenderResourceStatus::Success);
    batch.environment = renderer::RenderEnvironment{};
    batch.environment->fog = published.lease;
    batch.revision = 1;
    assert(renderScene.apply(batch) == renderer::RenderSceneStatus::Success);
    renderer::RenderDrawPacket packet(1);
    assert(renderScene.buildDrawPacket({}, packet) == renderer::RenderSceneStatus::Success);
    scene = scene3d::
        Scene3DRenderQueue{}; // The display consumes the accepted packet after source removal.
    auto probeSampler = device->createSampler({}).takeValue();
    auto probeStates = core::shareUnique(device
            ->createBuffer({"Test.ProbeStates",
                64u,
                rhi::ResourceUsage::StorageBuffer,
                rhi::MemoryUsage::CpuToGpu,
                rhi::ResourceState::ShaderRead})
            .takeValue());
    auto probeConstants = core::shareUnique(device
            ->createBuffer({"Test.ProbeConstants",
                64u,
                rhi::ResourceUsage::UniformBuffer,
                rhi::MemoryUsage::CpuToGpu,
                rhi::ResourceState::ShaderRead})
            .takeValue());
    const std::array<std::uint32_t, 16> zero{};
    assert(device->writeBuffer(*probeStates, zero.data(), sizeof(zero)).ok());
    assert(device->writeBuffer(*probeConstants, zero.data(), sizeof(zero)).ok());
    for (int frame = 0; frame < 20; ++frame) {
        render_graph::FrameGraph graph(*device);
        // Exercise the same public timing requests as the application, both
        // with and without instrumentation. Null remains a validator, not
        // native timing evidence; the Vulkan smoke verifies actual samples.
        if (frame % 2 == 0) {
            graph.setGpuTimingPassScopes({{"Fog.Inject", 1u, true},
                {"Fog.Scatter", 2u, true},
                {"Fog.Temporal", 3u, true},
                {"Fog.Integrate", 4u, true},
                {"Fog.Composite", 5u, false}});
        }
        auto color = graph.createTransientTexture({"SceneColor",
            {64, 48, 1},
            rhi::TextureFormat::Rgba16Float,
            rhi::TextureUsage::RenderAttachment | rhi::TextureUsage::Sampled,
            rhi::MemoryUsage::GpuOnly});
        auto depth = graph.createTransientTexture({"SceneDepth",
            {64, 48, 1},
            rhi::TextureFormat::D32Float,
            rhi::TextureUsage::RenderAttachment | rhi::TextureUsage::Sampled,
            rhi::MemoryUsage::GpuOnly});
        graph.addPass("Scene.Clear")
            .writeAttachment(
                color, rhi::ResourceState::ColorAttachment, rhi::LoadOp::Clear, rhi::StoreOp::Store)
            .writeAttachment(
                depth, rhi::ResourceState::DepthAttachment, rhi::LoadOp::Clear, rhi::StoreOp::Store)
            .executeRenderPass([](render_graph::RenderPassContext&) {});
        FogGraphContext context{graph, packet.environment, color, depth};
        if (spatialAmbient) {
            FogOutputs rejected;
            assert(feature.contributeGraph(context, rejected).diagnostic
                == "FOG-SPATIAL-AMBIENT-INPUT");
            // Null validates complete resource/graph binding without executing shader math.
            context.spatialAmbient.irradiance = color;
            context.spatialAmbient.moments = color;
            context.spatialAmbient.states = graph.importBufferRef(probeStates);
            context.spatialAmbient.constants = graph.importBufferRef(probeConstants);
            context.spatialAmbient.sampler = probeSampler->id();
        }
        if (translatedCamera) {
            context.cameraPosition = {1000, 208.72790146f, 3.5f};
            const auto forward =
                core::rotate(core::Quat::fromYawPitchRoll(0, -5.203902f, 0), {0, 0, -1});
            context.view =
                core::lookAtRightHanded(context.cameraPosition, context.cameraPosition + forward);
            context.projection =
                core::perspectiveRightHanded(39.7801853952f, 2560.0f / 1440, 0.1f, 1200);
        } else {
            context.view = core::lookAt({0, 2, -8}, {0, 2, 0});
            context.projection = core::perspective(60, 64.0f / 48, 0.1f, 100);
            context.cameraPosition = {0, 2, -8};
        }
        context.time = float(frame) / 60;
        if (frame >= 9)
            context.ambientRadiance = {0.15f, 0.2f, 0.3f};
        if (frame == 9) {
            context.projectionJitter = {0.001f, -0.002f};
            context.projection.m[2] += context.projectionJitter.x;
            context.projection.m[6] += context.projectionJitter.y;
        }
        if (frame == 2)
            context.cameraCut = true;
        if (frame == 3) {
            auto desc = *dynamic_cast<const renderer::RenderFogResource*>(
                packet.environment.fog->data.get())
                             ->global();
            desc.density *= 2;
            scene.setFog(desc);
            published = registry.publish({0, 1, 2}, captureFog(scene));
            assert(published.status == renderer::RenderResourceStatus::Success);
            batch.environment->fog = published.lease;
            batch.revision = 2;
            assert(renderScene.apply(batch) == renderer::RenderSceneStatus::Success);
            assert(renderScene.buildDrawPacket({}, packet) == renderer::RenderSceneStatus::Success);
            context.environment = packet.environment;
            scene = scene3d::Scene3DRenderQueue{};
        }
        if (frame >= 5)
            context.sceneRevision = 1;
        FogOutputs outputs;
        auto bad = context;
        bad.cameraId = 2;
        assert(feature.contributeGraph(bad, outputs).diagnostic == "FOG-CAMERA-IDENTITY");
        auto badAmbient = context;
        badAmbient.ambientRadiance.x = -0.01f;
        assert(feature.contributeGraph(badAmbient, outputs).diagnostic == "FOG-AMBIENT-RADIANCE");
        badAmbient.ambientRadiance.x = std::numeric_limits<float>::quiet_NaN();
        assert(feature.contributeGraph(badAmbient, outputs).diagnostic == "FOG-AMBIENT-RADIANCE");
        badAmbient.ambientRadiance = context.ambientRadiance;
        badAmbient.ambientIntensity = -1;
        assert(feature.contributeGraph(badAmbient, outputs).diagnostic == "FOG-AMBIENT-RADIANCE");
        auto badShadow = context;
        badShadow.primaryLight.castShadow = true;
        assert(feature.contributeGraph(badShadow, outputs).diagnostic == "FOG-SHADOW-INPUT");
        auto badCamera = context;
        badCamera.view = core::Mat4::scale({0, 1, 1});
        assert(feature.contributeGraph(badCamera, outputs).diagnostic == "FOG-CAMERA-MATRIX");
        badCamera.view = context.view;
        badCamera.projection.m[0] = std::numeric_limits<float>::infinity();
        assert(feature.contributeGraph(badCamera, outputs).diagnostic == "FOG-CAMERA-MATRIX");
        if (frame >= 10) {
            context.primaryLight.castShadow = true;
            context.shadow.depth = depth;
            context.shadow.cascadeCount = 1;
            context.shadow.matrices[0] = core::Mat4::identity();
            context.shadow.uvRects[0] = {0, 0, 1, 1};
            context.shadow.cascadeEnds[0] = 50;
            if (frame >= 12)
                context.nearPlane = 0.2f;
            if (frame >= 14)
                context.shadow.matrices[0] = core::Mat4::translation({0.1f, 0, 0});
            if (frame >= 16)
                context.shadow.uvRects[0] = {0, 0, 0.5f, 1};
            if (frame >= 16) {
                context.shadow.selection = FogShadowCascadeSelection::DistanceFromOrigin;
                context.shadow.selectionOrigin = {3, 4, 5};
            }
            if (frame >= 18) {
                context.shadow.cascadeEnds[0] = 70;
                context.shadow.selectionOrigin.x = 4;
            }
            auto badSelection = context;
            badSelection.shadow.selection = static_cast<FogShadowCascadeSelection>(2);
            assert(feature.contributeGraph(badSelection, outputs).diagnostic
                == "FOG-SHADOW-SELECTION");
            badSelection.shadow = context.shadow;
            badSelection.shadow.selectionOrigin.x = std::numeric_limits<float>::quiet_NaN();
            assert(feature.contributeGraph(badSelection, outputs).diagnostic
                == "FOG-SHADOW-SELECTION");
            auto singular = context;
            singular.shadow.matrices[0] = core::Mat4::scale({0, 0, 0});
            assert(feature.contributeGraph(singular, outputs).diagnostic == "FOG-SHADOW-METADATA");
        }
        auto added = feature.contributeGraph(context, outputs);
        if (!added.success)
            std::cerr << added.diagnostic << '\n';
        assert(added.success
            && outputs.historyUsed
                == (frame == 1 || frame == 4 || frame == 6 || (frame >= 10 && frame % 2 == 1)));
        assert(!feature.frameReady());
        if (frame == 7) {
            feature.cancelPendingFrame();
            assert(feature.frameReady());
            continue;
        }
        FogOutputs rejected;
        assert(feature.contributeGraph(context, rejected).diagnostic == "FOG-GRAPH-PENDING");
        graph.addPass("Test.Consume")
            .read(outputs.color, rhi::ResourceState::ShaderRead)
            .externalSideEffects()
            .execute([](render_graph::RenderContext&) {});
        auto compiled = graph.compile();
        assert(compiled.passes().size() >= 6);
        graph.execute(compiled);
        if (frame == 6)
            feature.resetHistory();
    }
    assert(feature.resize({32, 32}).success);
}

int main(int argc, char**)
{
    try {
        if (argc > 1) {
            factoryAndResizeFailureRecovery();
            smoke();
            smoke(true);
            smoke(false, true);
            smoke(true, true);
        } else {
            components();
            ownedEnvironment();
            contracts();
        }
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    std::cout << "VolumetricFog/1 passed\n";
}
