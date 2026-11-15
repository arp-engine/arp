#include "../fixtures/null_hidden_frame_fixture.h"
#include "renderer/volumetric_cloud/cloud_prepared_feature.h"
#include "renderer/volumetric_cloud/volumetric_cloud_feature.h"
#include "renderer/world/proxy_render_runtime.h"
#include "renderer/world/render_world.h"
#include "rhi/backends/null/null_backend.h"
#include "scene/scene_render_publisher.h"
#include "tests/fixtures/cloud/cloud_scene_fixture.h"

#include <cstring>
#include <iostream>
#include <thread>

using namespace arp;
using namespace renderer::cloud;

namespace {
void rejected(CloudResult result, const char* id)
{
    if (result.success || std::strcmp(result.diagnostic, id))
        std::cerr << "expected " << id << " actual " << result.diagnostic << '\n';
    assert(!result.success && !std::strcmp(result.diagnostic, id));
}

class WrongResource final : public resource::ResourceBase {
public:
    using ResourceBase::ResourceBase;

    resource::ResourceLoadResult load(
        resource::ResourceManager& manager, const resource::ResourceLoadContext&) override
    {
        return manager.admitResourceMetadata(*this);
    }
};

void contract(CloudSceneReferenceMode mode)
{
    tests::cloud::SceneResourceFixture f(mode);
    assert(f.binding->validateCurrent(f.request(), f.resources).success);
    assert(f.binding->asset()
        == f.resources.find<resource::CloudAssetResource>(f.desc.reference.id).get()->asset());
    assert(f.binding->asset()->source.algorithmVersion == 3u);
    assets::cloud::CloudCookDesc parsed;
    assert(assets::cloud::CloudAssetCooker::parse(f.recipe, 8192u, parsed).success);
    assets::cloud::CloudAsset recooked;
    assert(assets::cloud::CloudAssetCooker::cook(parsed, recooked).success);
    assert(recooked.cells.size() == f.binding->asset()->cells.size());
    assert(!std::memcmp(recooked.cells.data(),
        f.binding->asset()->cells.data(),
        recooked.cells.size() * sizeof(core::Vec4)));
    auto output = f.binding;
    const auto failCreate = [&](const auto& queue, const auto& desc, const char* id) {
        const auto charge = f.bindingDesc.quota->liveBytes();
        rejected(CloudSceneBinding::create(queue, f.resources, desc, output), id);
        assert(output == f.binding && f.bindingDesc.quota->liveBytes() == charge);
        assert(f.resources.stateOf(f.desc.reference.id) == resource::ResourceState::Ready);
    };
    auto d = f.bindingDesc;
    d.contractVersion = 0u;
    failCreate(f.request(), d, "CLOUD-SCENE-BINDING-OPT-IN");
    d = f.bindingDesc;
    d.prototypeOptIn = false;
    failCreate(f.request(), d, "CLOUD-SCENE-BINDING-OPT-IN");
    d = f.bindingDesc;
    d.referenceMode = CloudSceneReferenceMode::Unspecified;
    failCreate(f.request(), d, "CLOUD-SCENE-REFERENCE-MODE");
    d = f.bindingDesc;
    d.maxReferenceBytes = 1u;
    failCreate(f.request(), d, "CLOUD-SCENE-REFERENCE-BUDGET");
    d = f.bindingDesc;
    d.maxCpuBytes = 1u;
    d.quota = core::makeShared<core::CpuMemoryQuota>(1u);
    failCreate(f.request(), d, "CLOUD-SCENE-BINDING-BUDGET");
    assert(!d.quota->liveBytes());
    d = f.bindingDesc;
    d.maxCpuBytes++;
    failCreate(f.request(), d, "CLOUD-SCENE-BINDING-QUOTA");
    failCreate(CloudResourceRequest{}, f.bindingDesc, "CLOUD-SCENE-CLOUD-ABSENT");
    auto q = f.request();
    q.densityResource = "not-a-resource-id-or-file-path";
    rejected(f.binding->validateCurrent(q, f.resources), "CLOUD-SCENE-REFERENCE-CHANGED");
    failCreate(q,
        f.bindingDesc,
        mode == CloudSceneReferenceMode::ResourceId ? "CLOUD-SCENE-RESOURCE-ID"
                                                    : "CLOUD-SCENE-REFERENCE-UNRESOLVED");
    auto layer = f.queue.cloud().layer;
    layer.coverage = .25f;
    f.setLayer(layer);
    assert(f.binding->validateCurrent(f.request(), f.resources).success);
    layer.extinction = -1.f;
    auto invalidLayer = f.request();
    invalidLayer.layer = layer;
    assert(!f.binding->validateCurrent(invalidLayer, f.resources).success);
    f.setLayer(tests::cloud::layer());
    std::thread thread([&] {
        rejected(f.binding->validateCurrent(f.request(), f.resources),
            "CLOUD-SCENE-BINDING-OWNER-THREAD");
    });
    thread.join();
    if (mode == CloudSceneReferenceMode::Alias) {
        tests::cloud::SceneResourceFixture retarget(mode, "other-resource");
        rejected(f.binding->validateCurrent(f.request(), retarget.resources),
            "CLOUD-SCENE-ALIAS-CHANGED");
    }
    auto changed = tests::cloud::asset();
    auto recipe = changed.source;
    ++recipe.seed;
    assert(assets::cloud::CloudAssetCooker::cook(recipe, changed).success);
    f.setSource(changed);
    const auto oldAsset = f.binding->asset();
    auto reload = f.resources.reloadResource(
        core::makeUnique<resource::CloudAssetResource>(f.desc), f.context());
    assert(reload.success && reload.telemetry.committed);
    rejected(
        f.binding->validateCurrent(f.request(), f.resources), "CLOUD-SCENE-RESOURCE-GENERATION");
    f.resources.releaseRetiredResources();
    assert(assets::cloud::CloudAssetCooker::validate(*oldAsset).success);
    assert(CloudSceneBinding::create(f.request(), f.resources, f.bindingDesc, output).success);
    assert(output->generation() != f.binding->generation());
    assert(f.resources.unload(f.desc.reference.id).success);
    rejected(output->validateCurrent(f.request(), f.resources), "CLOUD-SCENE-RESOURCE-NOT-READY");
    assert(f.resources.load<resource::CloudAssetResource>(f.context(), f.desc).success);
    rejected(output->validateCurrent(f.request(), f.resources), "CLOUD-SCENE-RESOURCE-GENERATION");
}

void missingAndType()
{
    tests::cloud::SceneResourceFixture f(CloudSceneReferenceMode::ResourceId);
    const auto id = resource::deriveResourceUuid("cloud-scene", "missing");
    auto cloud = f.queue.cloud();
    cloud.densityResource = id;
    f.queue.setCloud(cloud);
    auto output = f.binding;
    const auto notReady = [&] {
        rejected(CloudSceneBinding::create(f.request(), f.resources, f.bindingDesc, output),
            "CLOUD-SCENE-RESOURCE-NOT-READY");
        assert(output == f.binding);
    };
    notReady();
    assert(f.resources.declareResource(id, "CloudAssetResource").success);
    notReady();
    resource::ResourceReference fake{
        id, "CloudAssetResource", "", "Prototype Complete", "Wrong type"};
    assert(f.resources.load<WrongResource>({}, fake).success);
    rejected(CloudSceneBinding::create(f.request(), f.resources, f.bindingDesc, output),
        "CLOUD-SCENE-RESOURCE-TYPE");
    assert(f.resources.unload(id).success);
    auto bad = f.desc;
    bad.reference = fake;
    bad.reference.type = "InvalidCloudResourceType";
    assert(!f.resources.load<resource::CloudAssetResource>(f.context(), bad).success);
    notReady();

    const auto failedId = resource::deriveResourceUuid("cloud-scene", "failed");
    assert(f.resources.declareResource(failedId, "DeclaredWrongType").success);
    bad = f.desc;
    bad.reference.id = failedId;
    bad.reference.alias.clear();
    assert(!f.resources.load<resource::CloudAssetResource>(f.context(), bad).success);
    assert(f.resources.stateOf(failedId) == resource::ResourceState::Failed);
    cloud.densityResource = failedId;
    f.queue.setCloud(cloud);
    notReady();

    // Equal UUID/generation/content in another live registry is insufficient:
    // the accepted snapshot must retain the exact loaded asset owner.
    tests::cloud::SceneResourceFixture a(CloudSceneReferenceMode::ResourceId);
    tests::cloud::SceneResourceFixture b(CloudSceneReferenceMode::ResourceId);
    rejected(a.binding->validateCurrent(a.request(), b.resources), "CLOUD-SCENE-RESOURCE-OWNER");
}

void snapshotLifetime()
{
    std::shared_ptr<const CloudSceneBinding> snapshot;
    std::shared_ptr<core::CpuMemoryQuota> quota;
    {
        tests::cloud::SceneResourceFixture f(CloudSceneReferenceMode::Alias);
        snapshot = f.binding;
        quota = f.bindingDesc.quota;
    }
    assert(quota->liveBytes()
        && assets::cloud::CloudAssetCooker::validate(*snapshot->asset()).success);
    snapshot.reset();
    assert(!quota->liveBytes());
}

void renderEnvironmentTransactions()
{
    using namespace renderer;
    tests::cloud::SceneResourceFixture source(CloudSceneReferenceMode::Alias);
    RenderScene scene(2, &source.renderResources);
    RenderSceneUpdateBatch batch(2);
    RenderDrawPacket packet(2);
    RenderProxy proxy;
    proxy.properties.id = {0, 1};
    proxy.payload = LightProxy{};
    batch.upserts.push_back(proxy);
    batch.revision = 1;
    batch.environment = RenderEnvironment{source.cloudState()};
    assert(scene.apply(batch) == RenderSceneStatus::Success);
    assert(scene.buildDrawPacket({}, packet) == RenderSceneStatus::Success);
    const auto accepted = packet.environment.cloud->density;
    const auto acceptedLayer = packet.environment.cloud->layer;
    batch.revision = 2;
    batch.upserts[0].properties.worldTransform.m[3] = 99;
    batch.environment->cloud->layer.extinction = -1;
    assert(scene.apply(batch) == RenderSceneStatus::InvalidEnvironment);
    assert(scene.revision() == 1 && scene.find({0, 1})->properties.worldTransform.m[3] == 0);
    batch.environment = RenderEnvironment{source.cloudState()};
    ++batch.environment->cloud->density.id.generation;
    assert(scene.apply(batch) == RenderSceneStatus::InvalidResource);
    batch.environment = RenderEnvironment{source.cloudState()};
    ++batch.environment->cloud->density.id.version;
    assert(scene.apply(batch) == RenderSceneStatus::InvalidResource);
    tests::cloud::SceneResourceFixture foreign(CloudSceneReferenceMode::Alias);
    batch.environment = RenderEnvironment{foreign.cloudState()};
    assert(scene.apply(batch) == RenderSceneStatus::InvalidResource);
    batch.environment = RenderEnvironment{source.cloudState()};
    batch.environment->cloud->layer.coverage = .25f;
    batch.upserts[0].properties.worldTransform.m[3] = 5;
    assert(scene.prepare(batch) == RenderSceneStatus::Success);
    assert(scene.buildPreparedDrawPacket(packet) == RenderSceneStatus::Success);
    assert(packet.environment.cloud->layer.coverage == .25f);
    scene.discardPrepared();
    RenderProxy invalidProxy;
    invalidProxy.properties.id = {1, 1};
    batch.upserts.push_back(invalidProxy);
    assert(scene.apply(batch) == RenderSceneStatus::InvalidResource);
    batch.upserts.pop_back();
    assert(scene.buildDrawPacket({}, packet) == RenderSceneStatus::Success);
    assert(packet.environment.cloud->layer.coverage == acceptedLayer.coverage);
    assert(scene.find({0, 1})->properties.worldTransform.m[3] == 0);

    // Source metadata retirement never revokes a retained immutable version.
    assert(source.resources.unload(source.desc.reference.id).success);
    assert(source.renderResources.retire(accepted.id) == RenderResourceStatus::Success);
    batch.environment.reset();
    assert(scene.apply(batch) == RenderSceneStatus::Success);
    assert(scene.buildDrawPacket({}, packet) == RenderSceneStatus::Success);
    assert(packet.environment.cloud->density.data == accepted.data);
    assert(CloudSceneBinding::from(*packet.environment.cloud)->asset());

    // Candidate environment may use a reserved version, but becomes visible
    // only after that same registry transaction is published.
    RenderResourcePublication publication{{0, 1, 2}, source.binding};
    core::pmr::Vector<RenderResourceLease> leases;
    leases.reserve(1);
    assert(source.renderResources.prepareBatch({&publication, 1}, leases)
        == RenderResourceStatus::Success);
    batch.revision = 3;
    batch.environment = RenderEnvironment{RenderCloudState{acceptedLayer, leases[0]}};
    assert(scene.prepare(batch, RenderResourceValidation::PreparedOrPublished)
        == RenderSceneStatus::Success);
    assert(!scene.commitPrepared() && scene.revision() == 2);
    source.renderResources.commitPrepared();
    assert(scene.commitPrepared());
    assert(scene.buildDrawPacket({}, packet) == RenderSceneStatus::Success);
    assert(packet.environment.cloud->density.id.version == 2);
    publication.id.version = 3;
    assert(source.renderResources.prepareBatch({&publication, 1}, leases)
        == RenderResourceStatus::Success);
    batch.revision = 4;
    batch.environment->cloud->density = leases[0];
    assert(scene.prepare(batch, RenderResourceValidation::PreparedOrPublished)
        == RenderSceneStatus::Success);
    source.renderResources.discardPrepared();
    assert(!scene.commitPrepared() && scene.revision() == 3);
    scene.discardPrepared();
    auto emptyDensity = core::makeShared<CloudSceneBinding>();
    const auto invalidDensity = source.renderResources.publish({0, 1, 4}, emptyDensity);
    assert(invalidDensity.status == RenderResourceStatus::Success);
    batch.environment->cloud->density = invalidDensity.lease;
    assert(scene.apply(batch) == RenderSceneStatus::InvalidResource);
    assert(scene.buildDrawPacket({}, packet) == RenderSceneStatus::Success);
    assert(packet.environment.cloud->density.id.version == 2);
    batch.revision = 4;
    batch.environment = RenderEnvironment{};
    assert(scene.apply(batch) == RenderSceneStatus::Success);
    assert(scene.buildDrawPacket({}, packet) == RenderSceneStatus::Success
        && !packet.environment.cloud);
    assert(packet.proxies.size() == 1);
}

void publishedEnvironmentLifetime()
{
    using namespace renderer;
    using namespace renderer;
    RenderResourceRegistry resources({1, 2, 1024 * 1024, 0});
    SceneRenderExchange exchange(4);
    RenderResourceLease lease;
    ProxyRenderRuntime runtime({1, 2, 4}, &resources);
    RenderWorld<RenderState, RenderEvents, ProxyRenderRuntime> world({17, 4, 4}, exchange, runtime);
    {
        tests::cloud::SceneResourceFixture source(CloudSceneReferenceMode::ResourceId);
        const auto published = resources.publish({0, 1, 1}, source.binding);
        assert(published.status == RenderResourceStatus::Success);
        lease = published.lease;
        RenderEnvironment environment{RenderCloudState{source.cloudState().layer, lease}};
        scene::Scene logical;
        auto& object = logical.createObject("interpolated");
        scene::SceneRenderPublisher publisher({17, 1, 2, 2}, exchange);
        scene::SceneRenderBinding binding;
        binding.object = object.id();
        binding.payload = LightProxy{};
        binding.positionMode = RenderPositionMode::Interpolate;
        assert(publisher.publishState(logical, {&binding, 1}, 1, .05, environment));
        assert(world.update(.001) == RenderWorldUpdateStatus::Committed);
        object.transform().setLocalTranslation({10, 0, 0});
        assert(publisher.publishState(logical, {&binding, 1}, 2, .10, environment));
        // Source mutation and destruction occur before the display consumes it.
        environment.cloud->layer.extinction = -1;
    }
    assert(world.update(.001) == RenderWorldUpdateStatus::Committed);
    RenderDrawPacket packet(1);
    for (unsigned display = 0; display < 30; ++display) {
        world.update(.01);
        assert(runtime.renderScene().buildDrawPacket({}, packet) == RenderSceneStatus::Success);
        assert(packet.environment.cloud && packet.environment.cloud->density.data == lease.data);
        assert(!scene3d::CloudLayerValidator::diagnostic(packet.environment.cloud->layer));
        assert(assets::cloud::CloudAssetCooker::validate(
            *CloudSceneBinding::from(*packet.environment.cloud)->asset())
                .success);
    }
    assert(world.committed().tick == 2 && runtime.displayFrames() == 32);
    // A later complete state explicitly clears an absent environment.
    RenderState empty;
    empty.stamp = {17, 3, 3, 2, .15};
    RenderEvents removed;
    removed.epoch = 17;
    removed.tick = 3;
    removed.firstSequence = removed.lastSequence = 2;
    removed.simulationTime = .15;
    removed.records.push_back({RenderLifecycleKind::Removed, {}});
    removed.records[0].object = runtime.lifecycleEvents()[0].object;
    assert(runtime.commit(empty, {&removed, 1}));
    assert(runtime.renderScene().buildDrawPacket({}, packet) == RenderSceneStatus::Success);
    assert(!packet.environment.cloud && packet.proxies.empty());
}

void nullHiddenFrame()
{
    tests::cloud::SceneResourceFixture f(CloudSceneReferenceMode::Alias);
    auto device = rhi::createNullDevice();
    assert(device && f.binding->validateCurrent(f.request(), f.resources).success);
    renderer::cloud::CloudPreparedPipelineCreateContext p{*device};
    auto foreignAsset = tests::cloud::asset();
    CloudPreparedResourceCreateContext r{*device, foreignAsset};
    CloudPreparedFeatureCreateContext c{p, r};
    VolumetricCloudFeature feature;
    core::pmr::String diagnostic;
    rejected(feature.createScene(f.cloudState(), c, diagnostic), "CLOUD-SCENE-FEATURE-ASSET");
    assert(!feature.created());
    rejected(feature.createScene({}, c, diagnostic), "CLOUD-SCENE-BINDING-EMPTY");
    const auto report = arp::test::NullHiddenFrameFixture::run(*device);
    assert(report.success && report.submittedFrameCount == 2u);
}
} // namespace

int main(int argc, char** argv)
{
    if (argc == 2 && !std::strcmp(argv[1], "--null-hidden-frame"))
        nullHiddenFrame();
    else {
        contract(CloudSceneReferenceMode::ResourceId);
        contract(CloudSceneReferenceMode::Alias);
        missingAndType();
        snapshotLifetime();
        renderEnvironmentTransactions();
        publishedEnvironmentLifetime();
    }
    std::cout << "CloudSceneBinding/1 finite contract passed\n";
}
