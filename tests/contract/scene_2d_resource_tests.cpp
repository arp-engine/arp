#include "2d/bounds.h"
#include "2d/camera_2d.h"
#include "2d/scene_component_factory.h"
#include "2d/scene_sprite_extractor.h"
#include "2d/sprite_vertex_draw_plan.h"
#include "tests/fixtures/scene_2d_fixture.h"

#include <cmath>

namespace {
void spriteOnlyFactory()
{
    using namespace arp;
    resource::ResourceManager resources;
    scene::SceneComponentFactory factory;
    assert(!scene2d::registerSpriteComponents(factory, resources, 0, 16));
    assert(!scene2d::registerSpriteComponents(factory, resources, 4, 0));
    assert(!factory.contains("SpriteRendererComponent"));
    assert(scene2d::registerSpriteComponents(factory, resources, 4, 16));
    assert(!scene2d::registerSpriteComponents(factory, resources, 4, 16));
    assert(!factory.contains("SpriteTextComponent") && !factory.contains("RigidBody2DComponent"));
    auto sprite = factory.create("SpriteRendererComponent");
    auto animation = factory.create("SpriteAnimationComponent");
    auto particles = factory.create("ParticleEmitter2DComponent");
    assert(sprite && animation && particles);
    assert(static_cast<scene2d::SpriteAnimationComponent&>(*animation).eventBudget() == 4);
    assert(!static_cast<scene2d::ParticleEmitter2DComponent&>(*particles)
            .configureEffect("missing", scene2d::ParticleSpace2D::OwnerLocal));
}

void liveExtraction()
{
    using namespace arp;
    resource::ResourceManager resources;
    assert(tests::loadSpriteFixture(resources));
    scene::Scene scene;
    auto& child = scene.createObject("child");
    auto& parent = scene.createObject("parent");
    scene2d::SpriteRendererComponentDesc desc;
    desc.spriteResourceId = tests::spriteA;
    child.addComponent<scene2d::SpriteRendererComponent>(desc);
    parent.addComponent<scene2d::SpriteRendererComponent>(desc);
    child.set_local_xy(3, 0);
    parent.set_local_xy(4, 0);
    scene2d::SceneSpriteExtractor live(resources, 3), frozen(resources, 3);
    assert(scene.update({0, 0, 3, 5}).ok());
    assert(live.extractLive(scene, 3) && live.items().size() == 2);
    const auto before = live.items().front().sorting.objectId;
    const auto first = scene.extractTraversalSnapshot({3, false});
    assert(scene.reparent(child.id(), parent.id()).ok());
    assert(!live.extractLive(scene, 2) && live.items().empty());
    assert(std::string_view(live.diagnostic()) == "ARP-2D-SNAPSHOT-INVALID");
    assert(live.extractLive(scene, 3) && live.items().size() == 2);
    assert(live.items()[1].sorting.objectId == before && live.items()[1].world.translation.x == 7);
    assert(frozen.extract(scene, first) && frozen.items()[0].world.translation.x == 3);
    const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
    for (int i = 1; i <= 100; ++i) {
        parent.set_local_xy(float(i), 0);
        parent.setActive(i % 2 != 0);
        assert(live.extractLive(scene, 3));
        assert(live.items().size() == (i % 2 ? 2u : 0u));
        assert(child.transform().worldTransform().translation.x == i + 3);
        if (i % 2)
            assert(live.items()[1].world.translation.x == i + 3);
    }
    assert(core::defaultCpuAllocator().stats().allocationCount == allocations);
    parent.setActive(true);
    assert(!scene.fixedUpdate({0, 1, 3, 4}).ok());
    assert(scene.fixedUpdate({0, 1, 3, 5}).ok());
    const auto next = scene.extractTraversalSnapshot({3});
    assert(frozen.extract(scene, next) && frozen.items().size() == 2);
    assert(live.extractLive(scene, 3) && live.items().size() == 2);
    for (std::size_t i = 0; i < 2; ++i) {
        assert(live.items()[i].sorting.objectId == frozen.items()[i].sorting.objectId);
        assert(live.items()[i].world.translation.x == frozen.items()[i].world.translation.x);
    }
    assert(!live.extractLive(scene, 3, &frozen.items()) && live.items().empty());
    assert(scene.destroyObject(child.id()).ok());
    assert(live.extractLive(scene, 2, &frozen.items()) && live.items().size() == 3);
    assert(!frozen.extract(scene, next) && frozen.items().empty());
    assert(std::string_view(frozen.diagnostic()) == "ARP-2D-SNAPSHOT-OBJECT-MISSING");
    assert(scene.update({0, 2, 2, 3}).ok());
    assert(!live.extractLive(scene, 1) && live.items().empty());
}

void particleBinding()
{
    using namespace arp;
    using namespace scene2d;
    resource::ResourceManager resources;
    assert(tests::loadSpriteFixture(resources));
    constexpr auto effectId = "00000000-0000-4000-8000-000000000005";
    constexpr auto file = ARP_SOURCE_DIR "/skills/arp-vfx/examples/spark.yaml";
    constexpr auto spriteId = "00000000-0000-4000-8000-000000000003";
    const auto bound = resources.find<SpriteResource>(spriteId);
    assert(bound.ready());
    assert(
        resources.load<SpriteParticleEffectResource>({}, effectId, spriteId, file, 4096u).success);
    const auto effect = resources.find<SpriteParticleEffectResource>(effectId);
    assert(effect.ready() && effect.get()->properties().layer == 1);
    for (const auto space : {ParticleSpace2D::World, ParticleSpace2D::OwnerLocal}) {
        scene::Scene scene;
        auto& owner = scene.createObject("effect");
        auto& emitter = owner.addComponent<ParticleEmitter2DComponent>(resources, 2);
        assert(emitter.configureEffect(effectId, space));
        assert(!emitter.burst({NAN, 0}, 1));
        assert(emitter.burst({.25f, 0}, 3));
        assert(scene.fixedUpdate({.125f, 0}).ok());
        const auto stats = emitter.telemetry();
        assert(
            stats.aliveParticles == 2 && stats.spawnedThisFrame == 2 && stats.droppedSpawns == 1);
        auto transform = owner.local_transform();
        transform.translation = {2, 0, 0};
        transform.scale = {2, 2, 1};
        owner.set_local_transform(transform);
        assert(scene.fixedUpdate({.125f, 1}).ok());
        SceneSpriteExtractor small(resources, 1), extractor(resources, 2);
        const auto snapshot = scene.extractTraversalSnapshot({2});
        assert(snapshot.ok());
        assert(!small.extract(scene, snapshot));
        assert(small.items().empty()
            && std::string_view(small.diagnostic()) == "ARP-2D-PARTICLE-EXTRACT-CAPACITY");
        assert(extractor.extract(scene, snapshot));
        assert(extractor.items().size() == 2);
        const auto& item = extractor.items().front();
        assert(item.world.translation.x == (space == ParticleSpace2D::OwnerLocal ? 2.5f : .25f));
        assert(item.world.scale.x == (space == ParticleSpace2D::OwnerLocal ? 1.f : .5f));
        assert(extractor.extractLive(scene, 2) && extractor.items().size() == 2);
        assert(extractor.items().front().world.translation.x
            == (space == ParticleSpace2D::OwnerLocal ? 2.5f : .25f));
        assert(!small.extractLive(scene, 2) && small.items().empty());
        assert(std::string_view(small.diagnostic()) == "ARP-2D-PARTICLE-EXTRACT-CAPACITY");
        assert(scene.fixedUpdate({.125f, 2}).ok());
        assert(emitter.telemetry().retiredThisFrame == 2 && emitter.particles().empty());
    }
}

void detachedPacketLifetime()
{
    using namespace arp;
    renderer::SpriteDrawPacket packet(2);
    renderer::SpriteAtlasLease firstVersion;
    {
        resource::ResourceManager source;
        assert(tests::loadSpriteFixture(source));
        scene2d::SpriteDrawPlan plan(2);
        core::pmr::Vector<scene2d::SpriteDrawItem> items{&core::defaultCpuMemoryResource()};
        scene2d::SpriteDrawItem item;
        item.sprite = source.find<scene2d::SpriteResource>(tests::spriteA);
        item.sorting.objectId = 1;
        items.push_back(item);
        assert(plan.build(source, items) && plan.copyRenderPacket(packet));
        firstVersion = packet.batches.front().atlas;
        const auto warmed = core::defaultCpuAllocator().stats().allocationCount;
        for (int frame = 0; frame < 60; ++frame)
            assert(plan.build(source, items) && plan.copyRenderPacket(packet));
        assert(core::defaultCpuAllocator().stats().allocationCount == warmed);
        renderer::SpriteDrawPacket insufficient(1);
        items.push_back(item);
        items.back().sorting.objectId = 2;
        assert(plan.build(source, items));
        assert(!plan.copyRenderPacket(insufficient) && insufficient.instances.empty());
        assert(source.unload(tests::atlasA).success);
        assert(!plan.copyRenderPacket(packet));
        assert(packet.batches.front().atlas == firstVersion && !packet.validate());
        assert(source
                .load<scene2d::SpriteAtlasResource>({},
                    core::pmr::String(tests::atlasA),
                    core::pmr::String(ARP_SOURCE_DIR "/tests/fixtures/scene_2d/atlas.yaml"),
                    core::pmr::String(ARP_SOURCE_DIR "/tests/fixtures/scene_2d/atlas.png"),
                    65536u)
                .success);
        const auto reloaded = source.find<scene2d::SpriteAtlasResource>(tests::atlasA);
        assert(reloaded.ready() && reloaded.get()->renderImage() != firstVersion);
    }
    // The manager, all source handles and the original hierarchy are gone.
    renderer::SpriteVertexDrawPlan vertices({1, 2, 12 * sizeof(renderer::SpriteVertex)});
    assert(!packet.validate() && vertices.build(packet) && vertices.vertices().size() == 6);
    const auto pixels = firstVersion->image().rgba8.size();
    assert(pixels && packet.batches.front().atlas->image().rgba8.size() == pixels);
    auto copy = packet;
    packet.instances.clear();
    packet.batches.clear();
    assert(vertices.build(copy) && copy.batches.front().atlas == firstVersion);
    copy.batches.front().first = 1;
    assert(std::string_view(copy.validate()) == "ARP-2D-PACKET-BATCH-COVERAGE");
    assert(!vertices.build(copy));
    copy.batches.front().first = 0;
    copy.instances.front().origin.x = std::numeric_limits<float>::infinity();
    assert(std::string_view(copy.validate()) == "ARP-2D-PACKET-NONFINITE");
    assert(!vertices.build(copy));
}
} // namespace

int main()
{
    spriteOnlyFactory();
    liveExtraction();
    particleBinding();
    using namespace arp;
    detachedPacketLifetime();
    resource::ResourceManager manager;
    assert(tests::loadSpriteFixture(manager));
    auto a = manager.find<scene2d::SpriteResource>(tests::spriteA);
    auto b = manager.find<scene2d::SpriteResource>(tests::spriteB);
    assert(a.ready() && b.ready());
    scene::Scene scene;
    auto& object = scene.createObject("sprite");
    scene2d::SpriteRendererComponentDesc description;
    description.spriteResourceId = tests::spriteA;
    object.addComponent<scene2d::SpriteRendererComponent>(description);
    scene2d::SceneSpriteExtractor extractor(manager, 4);
    const auto snapshot = scene.extractTraversalSnapshot({4});
    assert(extractor.extract(scene, snapshot) && extractor.items().size() == 1);
    const auto beforeExtract = core::defaultCpuAllocator().stats().allocationCount;
    for (int frame = 0; frame < 100; ++frame) {
        assert(extractor.extract(scene, snapshot) && extractor.items().size() == 1);
        assert(extractor.items().front().sprite.get() == a.get());
    }
    assert(core::defaultCpuAllocator().stats().allocationCount == beforeExtract);
    auto reusable = scene.extractTraversalSnapshot({2, false});
    const auto prefix = extractor.items();
    const auto beforeRefresh = core::defaultCpuAllocator().stats().allocationCount;
    for (int frame = 1; frame <= 100; ++frame) {
        auto pose = object.local_transform();
        pose.translation.x = float(frame);
        object.set_local_transform(pose);
        assert(scene.refreshTraversalSnapshot({2, false}, reusable));
        assert(reusable.nodes().size() == 2 && reusable.nodes()[1].componentIds.empty());
        assert(extractor.extract(scene, reusable, &prefix));
        assert(extractor.items().size() == 2 && extractor.items()[0].world.translation.x == 0
            && extractor.items()[1].world.translation.x == frame);
    }
    assert(core::defaultCpuAllocator().stats().allocationCount == beforeRefresh);
    assert(snapshot.nodes()[1].worldTransform.translation.x == 0);
    assert(!scene.refreshTraversalSnapshot({1, false}, reusable));
    assert(!reusable.ok() && reusable.nodes().empty()
        && reusable.diagnostic().code == scene::SceneDiagnosticCode::TraversalBudgetExceeded);
    assert(!extractor.extract(scene, reusable, &prefix) && extractor.items().empty());
    assert(scene.refreshTraversalSnapshot({2}, reusable) && reusable.ok()
        && !reusable.nodes()[1].componentIds.empty());
    scene2d::SceneSpriteExtractor tight(manager, 1);
    assert(!tight.extract(scene, reusable, &prefix) && tight.items().empty());
    assert(std::string_view(tight.diagnostic()) == "ARP-2D-EXTRACT-CAPACITY");
    assert(tight.extract(scene, reusable));
    assert(!tight.extract(scene, reusable, &tight.items()) && tight.items().empty());
    assert(std::string_view(tight.diagnostic()) == "ARP-2D-EXTRACT-PREFIX-ALIAS");
    object.set_local_transform(snapshot.nodes()[1].localTransform);
    assert(extractor.extract(scene, snapshot));
    scene2d::Camera2D camera;
    core::Vec2 aligned;
    assert(camera.setPosition({.123f, .234f}) && camera.alignedPosition(16, 2, aligned));
    assert(aligned.x == .125f && aligned.y == .21875f);
    assert(camera.follow({10, 20}, 1, 1) && camera.position().x > 6);
    assert(!manager.find<scene2d::SpriteResource>(tests::atlasA).ready());
    assert(!manager.find<scene2d::SpriteResource>("00000000-0000-4000-8000-000000000099").ready());
    core::pmr::Vector<scene2d::SpriteDrawItem> items;
    for (std::uint32_t i = 0; i < 3; ++i) {
        scene2d::SpriteDrawItem item;
        item.sprite = i == 1 ? b : a;
        item.sorting.objectId = i + 1;
        items.push_back(item);
    }
    scene2d::SpriteDrawPlan plan(3);
    renderer::SpriteDrawPacket packet(3);
    assert(plan.build(manager, items));
    const auto warmed = core::defaultCpuAllocator().stats().allocationCount;
    for (int frame = 0; frame < 100; ++frame)
        assert(plan.build(manager, items));
    assert(core::defaultCpuAllocator().stats().allocationCount == warmed);
    assert(plan.batches().size() == 3); // A B A cannot be merged across transparency order.
    assert(plan.instances()[0].origin.x == -.5f && plan.instances()[0].uv.z == .5f);
    scene2d::SpriteVertexDrawPlan vertices({1, 3, 3 * 6 * sizeof(scene2d::SpriteVertex)});
    assert((plan.copyRenderPacket(packet) && vertices.build(packet))
        && vertices.vertices().size() == 18 && vertices.batches().size() == 3);
    assert(vertices.batches()[0].atlas.get() == a.get()->atlas().get()->renderImage().get()
        && vertices.batches()[1].atlas.get() == b.get()->atlas().get()->renderImage().get()
        && vertices.batches()[2].atlas.get() == a.get()->atlas().get()->renderImage().get());
    for (std::uint32_t i = 0; i < 3; ++i)
        assert(
            vertices.batches()[i].firstVertex == i * 6 && vertices.batches()[i].vertexCount == 6);
    const std::array<core::Vec2, 6> expectedPositions{core::Vec2{-.5f, -.5f},
        core::Vec2{.5f, -.5f},
        core::Vec2{.5f, .5f},
        core::Vec2{-.5f, -.5f},
        core::Vec2{.5f, .5f},
        core::Vec2{-.5f, .5f}};
    const std::array<core::Vec2, 6> expectedUvs{core::Vec2{0, 1},
        core::Vec2{.5f, 1},
        core::Vec2{.5f, 0},
        core::Vec2{0, 1},
        core::Vec2{.5f, 0},
        core::Vec2{0, 0}};
    for (std::size_t i = 0; i < expectedPositions.size(); ++i) {
        assert(vertices.vertices()[i].position.x == expectedPositions[i].x
            && vertices.vertices()[i].position.y == expectedPositions[i].y);
        assert(vertices.vertices()[i].uv.x == expectedUvs[i].x
            && vertices.vertices()[i].uv.y == expectedUvs[i].y);
    }
    const auto vertexWarm = core::defaultCpuAllocator().stats().allocationCount;
    for (int frame = 0; frame < 100; ++frame)
        assert((plan.copyRenderPacket(packet) && vertices.build(packet)));
    assert(core::defaultCpuAllocator().stats().allocationCount == vertexWarm);
    scene2d::SpriteVertexDrawPlan tooSmall({1, 2, 2 * 6 * sizeof(scene2d::SpriteVertex)});
    assert(!(plan.copyRenderPacket(packet) && tooSmall.build(packet)) && tooSmall.vertices().empty()
        && tooSmall.batches().empty());
    for (const auto bad : {scene2d::SpriteVertexDrawPlanDesc{0, 3, 576},
             scene2d::SpriteVertexDrawPlanDesc{1, 3, 575},
             scene2d::SpriteVertexDrawPlanDesc{1, UINT32_MAX, UINT64_MAX}}) {
        bool rejected = false;
        try {
            scene2d::SpriteVertexDrawPlan invalid(bad);
        } catch (const core::DiagnosticError&) {
            rejected = true;
        }
        assert(rejected);
    }
    auto exactQuota = core::makeShared<core::CpuMemoryQuota>(
        18 * sizeof(scene2d::SpriteVertex) + 3 * sizeof(scene2d::SpriteVertexBatch));
    {
        core::CpuMemoryQuotaScope scope(exactQuota);
        scene2d::SpriteVertexDrawPlan charged({1, 3, 18 * sizeof(scene2d::SpriteVertex)});
        assert(exactQuota->liveBytes() == exactQuota->limitBytes()
            && (plan.copyRenderPacket(packet) && charged.build(packet)));
        const auto charge = core::inspectCpuAllocationCharge(charged.vertices().data());
        assert(charge.found && charge.quota == exactQuota.get()
            && charge.sizeBytes == 18 * sizeof(scene2d::SpriteVertex));
    }
    assert(exactQuota->liveBytes() == 0);
    auto shortQuota = core::makeShared<core::CpuMemoryQuota>(exactQuota->limitBytes() - 1);
    bool allocationRejected = false;
    try {
        core::CpuMemoryQuotaScope scope(shortQuota);
        scene2d::SpriteVertexDrawPlan charged({1, 3, 18 * sizeof(scene2d::SpriteVertex)});
    } catch (const std::bad_alloc&) {
        allocationRejected = true;
    }
    assert(allocationRejected && shortQuota->liveBytes() == 0);
    core::Rect2<float> farViewport{20, 20, 1, 1};
    assert(plan.build(manager, items, &farViewport) && plan.instances().empty()
        && plan.culledCount() == 3);
    assert((plan.copyRenderPacket(packet) && vertices.build(packet)) && vertices.vertices().empty()
        && vertices.batches().empty());
    items[1].sprite = a;
    assert(
        plan.build(manager, items) && plan.batches().size() == 1 && plan.batches()[0].count == 3);
    for (auto& item : items) {
        item.sorting.ySort = true;
        item.sorting.worldY = float(item.sorting.objectId);
    }
    items[2].flipX = true;
    assert(plan.build(manager, items) && plan.instances()[0].parameters.x == 1);
    items[2].world.rotation = {0, 0, std::sqrt(.5f), std::sqrt(.5f)};
    assert(plan.build(manager, items));
    assert(std::abs(plan.instances()[0].axisX.y - 1) < 1e-5f);
    items[2].color = {.25f, .5f, .75f, .5f};
    items[2].flipY = true;
    assert(plan.build(manager, items) && (plan.copyRenderPacket(packet) && vertices.build(packet)));
    // Rotated + both flipped: compare explicit corners, not a copy of the
    // lowering formula. Straight alpha remains for the fragment stage.
    const auto& rotated = vertices.vertices();
    assert(std::abs(rotated[0].position.x - .5f) < 1e-5f
        && std::abs(rotated[0].position.y + .5f) < 1e-5f);
    assert(std::abs(rotated[2].position.x + .5f) < 1e-5f
        && std::abs(rotated[2].position.y - .5f) < 1e-5f);
    assert(rotated[0].uv.x == .5f && rotated[0].uv.y == 0 && rotated[2].uv.x == 0
        && rotated[2].uv.y == 1);
    assert(rotated[0].color.x == .25f && rotated[0].color.w == .5f);
    const auto bounds = scene2d::transformBounds(
        scene2d::Bounds2D::explicitBounds({1, 0, 0}, {2, 1, 0}), items[2].world);
    assert(std::abs(bounds.center.y - 1) < 1e-5f && std::abs(bounds.extents.x - 1) < 1e-5f
        && std::abs(bounds.extents.y - 2) < 1e-5f);
    items.push_back(items.back());
    assert(!plan.build(manager, items));
    items.pop_back();
    items[0].world.rotation.x = .5f;
    assert(!plan.build(manager, items));
    items[0].world.rotation = {};
    auto bad = manager.load<scene2d::SpriteAtlasResource>({},
        core::pmr::String("00000000-0000-4000-8000-000000000005"),
        core::pmr::String(ARP_SOURCE_DIR "/tests/fixtures/scene_2d/invalid.yaml"),
        core::pmr::String(ARP_SOURCE_DIR "/tests/fixtures/scene_2d/atlas.png"),
        65536u);
    assert(!bad.success && bad.diagnostics == "ARP-2D-ATLAS-SLICE-INVALID");
    assert(manager.unload(tests::spriteA).success);
    assert(!a.ready() && !plan.build(manager, items));
    assert(!plan.copyRenderPacket(packet));
    // Rejected producer input keeps the previous owning packet renderable.
    assert(vertices.build(packet) && vertices.vertices().size() == 18);
    assert(manager
            .load<scene2d::SpriteResource>({},
                core::pmr::String(tests::spriteA),
                core::pmr::String(tests::atlasA),
                core::pmr::String("left"))
            .success);
    assert(a.stale() && !a.ready());
    for (auto& item : items)
        item.sprite = manager.find<scene2d::SpriteResource>(tests::spriteA);
    assert(plan.build(manager, items) && (plan.copyRenderPacket(packet) && vertices.build(packet)));
    assert(manager.unload(tests::atlasA).success);
    assert(!plan.copyRenderPacket(packet));
    assert(vertices.build(packet) && vertices.vertices().size() == 18);
    std::puts("PASS: sprite resources, ordered batching, transforms and stale generation");
}
