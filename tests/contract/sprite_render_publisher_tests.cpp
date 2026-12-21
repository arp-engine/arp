#include "2d/sprite_render_publisher.h"
#include "examples/survivors/render_session.h"
#include "renderer/sprites/sprite_scene_packet.h"
#include "renderer/world/proxy_render_runtime.h"
#include "renderer/world/render_world.h"
#include "rhi/backends/null/null_backend.h"
#include "tests/fixtures/null_hidden_frame_fixture.h"
#include "tests/fixtures/scene_2d_fixture.h"

#include <cassert>
#include <cstring>
#include <iostream>

using namespace arp;

namespace {
void survivorsSession()
{
    core::UniquePtr<survivors::SpriteRenderSession> session;
    renderer::SpriteDrawPacket retained(4);
    for (std::uint64_t epoch = 1; epoch <= 3; ++epoch) {
        resource::ResourceManager source;
        assert(tests::loadSpriteFixture(source));
        auto atlas = source.find<scene2d::SpriteAtlasResource>(tests::atlasA).get()->renderImage();
        session = core::makeUnique<survivors::SpriteRenderSession>(epoch, 4, atlas);
        core::pmr::Vector<scene2d::SpriteDrawItem> items;
        items.resize(1);
        items.front().sorting.objectId = 1; // A fresh scene reuses its first ID.
        items.front().sprite = source.find<scene2d::SpriteResource>(tests::spriteA);
        items.front().world.translation.x = float(epoch * 10);
        scene2d::SpriteDrawPlan plan(4);
        assert(plan.build(source, items));
        assert(session->publishState(plan, 0, 0)); // The new scene's clock resets.
        assert(!session->update(0));
        assert(session->committed().epoch == epoch && session->committed().tick == 0);
        if (epoch > 1)
            assert(retained.instances.front().origin.x
                != session->packet().instances.front().origin.x);
        const auto warmed = core::defaultCpuAllocator().stats().allocationCount;
        for (std::uint64_t tick = 1; tick <= 60; ++tick) {
            assert(plan.build(source, items));
            assert(session->publishState(plan, tick, tick / 60.));
            assert(!session->update(1. / 60));
        }
        assert(core::defaultCpuAllocator().stats().allocationCount == warmed);
        assert(session->producerWaitCount() == 0);
        assert(source.unload(tests::atlasA).success);
        retained = session->packet();
    }
    // Neither the source scene nor its ResourceManager survives these displays.
    const auto instance = retained.instances.front();
    for (unsigned i = 0; i < 30; ++i) {
        assert(!session->update(.016));
        assert(std::memcmp(&instance, session->packet().instances.data(), sizeof(instance)) == 0);
    }
    assert(session->producerWaitCount() == 0);
    session.reset();
    assert(retained.batches.front().atlas && !retained.validate());
}
} // namespace

int main(int argc, char**)
{
    survivorsSession();
    renderer::RenderResourceRegistry versions({2, 4, 262144});
    renderer::SceneRenderExchange exchange(4);
    renderer::ProxyRenderRuntime runtime({4, 8, 32}, &versions);
    renderer::
        RenderWorld<renderer::RenderState, renderer::RenderEvents, renderer::ProxyRenderRuntime>
            world({7, 4, 1}, exchange, runtime);
    renderer::RenderView view;
    view.cull = false;
    renderer::RenderDrawPacket proxies(4);
    renderer::SpriteDrawPacket packet(4), expected(4);
    renderer::SpriteScenePacketBuilder packets(4);
    renderer::RenderObjectId originalId;
    {
        resource::ResourceManager source;
        assert(tests::loadSpriteFixture(source));
        std::array<renderer::RenderResourceLease, 2> textures;
        for (std::uint32_t i = 0; i < 2; ++i) {
            const auto atlas =
                source.find<scene2d::SpriteAtlasResource>(i ? tests::atlasB : tests::atlasA);
            const auto result = versions.publish({i, 1, 1}, atlas.get()->renderImage());
            assert(result.status == renderer::RenderResourceStatus::Success);
            textures[i] = result.lease;
        }
        scene2d::SpriteRenderPublisher publisher({7, 4, 2}, exchange);
        scene2d::SpriteDrawPlan plan(4);
        core::pmr::Vector<scene2d::SpriteDrawItem> items{&core::defaultCpuMemoryResource()};
        items.resize(2);
        items[0].sprite = source.find<scene2d::SpriteResource>(tests::spriteA);
        items[0].sorting.objectId = 100;
        items[0].world.translation = {3, -2, 0};
        items[0].world.scale = {-2, 3, 1};
        items[0].flipX = true;
        items[1] = items[0];
        items[1].sprite = source.find<scene2d::SpriteResource>(tests::spriteB);
        items[1].sorting = {-1, 0, false, 0, 200};
        assert(plan.build(source, items) && plan.copyRenderPacket(expected));
        assert(publisher.publishState(plan, {textures.data(), textures.size()}, 1, .05));
        assert(world.update(0) == renderer::RenderWorldUpdateStatus::Committed);
        assert(runtime.renderScene().buildDrawPacket(view, proxies)
            == renderer::RenderSceneStatus::Success);
        assert(!packets.buildDrawPacket(proxies, packet));
        assert(packet.instances.size() == 2 && packet.batches.size() == 2);
        assert(std::memcmp(packet.instances.data(),
                   expected.instances.data(),
                   packet.instances.size() * sizeof(renderer::SpriteInstance))
            == 0);
        for (std::size_t i = 0; i < packet.batches.size(); ++i)
            assert(packet.batches[i].atlas == expected.batches[i].atlas);
        originalId = proxies.proxies[1].properties.id;
        runtime.acknowledgeLifecycleEvents(runtime.lifecycleEvents().size());
        // A different atlas in the second batch must reject the entire
        // transaction, including any new identity from the first batch.
        items[1].sorting.objectId = 300;
        assert(plan.build(source, items));
        bool rejected = false;
        try {
            publisher.publishState(plan, {&textures[1], 1}, 2, .1);
        } catch (const core::DiagnosticError& error) {
            rejected = std::string_view(error.what()) == "ARP-2D-PRESENTATION-TEXTURE-VERSION";
        }
        assert(rejected && world.update(0) == renderer::RenderWorldUpdateStatus::NoNewState);
        assert(world.committed().tick == 1 && runtime.renderScene().find(originalId));
        assert(runtime.lifecycleEvents().empty());
        items[1].sorting.objectId = 200;
        const auto warmed = core::defaultCpuAllocator().stats().allocationCount;
        for (std::uint64_t tick = 2; tick <= 61; ++tick) {
            // Draw order can change without changing the retained identities.
            items[1].sorting.layer = tick % 2 ? -1 : 1;
            assert(plan.build(source, items));
            assert(
                publisher.publishState(plan, {textures.data(), textures.size()}, tick, tick * .05));
            assert(world.update(.016) == renderer::RenderWorldUpdateStatus::Committed);
            assert(runtime.renderScene().buildDrawPacket(view, proxies)
                == renderer::RenderSceneStatus::Success);
            assert(!packets.buildDrawPacket(proxies, packet));
            assert(runtime.lifecycleEvents().empty() && runtime.renderScene().find(originalId));
            assert(packet.batches.size() == 2
                && packet.batches[0].atlas == expected.batches[tick % 2 ? 0 : 1].atlas);
        }
        assert(core::defaultCpuAllocator().stats().allocationCount == warmed);

        // Four queued lifecycle batches, but only the latest complete state.
        // The intermediate incarnation must survive in the reliable inbox.
        items.clear();
        assert(plan.build(source, items));
        assert(publisher.publishState(plan, {textures.data(), textures.size()}, 62, 62 * .05));
        scene2d::SpriteDrawItem transient;
        transient.sprite = source.find<scene2d::SpriteResource>(tests::spriteB);
        transient.sorting.objectId = 100;
        items.push_back(transient);
        assert(plan.build(source, items));
        assert(publisher.publishState(plan, {textures.data(), textures.size()}, 63, 63 * .05));
        items.clear();
        assert(plan.build(source, items));
        assert(publisher.publishState(plan, {textures.data(), textures.size()}, 64, 64 * .05));
        transient.sprite = source.find<scene2d::SpriteResource>(tests::spriteA);
        items.push_back(transient);
        assert(plan.build(source, items));
        assert(publisher.publishState(plan, {textures.data(), textures.size()}, 65, 65 * .05));
        assert(source.unload(tests::atlasA).success && source.unload(tests::atlasB).success);
    }
    // Both the resource manager and producer are gone before acquisition.
    for (int budget = 0; budget < 3; ++budget) {
        assert(world.update(.016) == renderer::RenderWorldUpdateStatus::BudgetExhausted);
        assert(runtime.renderScene().find(originalId));
        assert(exchange.acknowledged() == 2);
    }
    assert(world.update(.016) == renderer::RenderWorldUpdateStatus::Committed);
    assert(world.committed().tick == 65 && exchange.acknowledged() == 7);
    assert(runtime.lifecycleEvents().size() == 5);
    assert(runtime.lifecycleEvents()[1].kind == renderer::RenderLifecycleKind::Removed);
    assert(runtime.lifecycleEvents()[2].kind == renderer::RenderLifecycleKind::Created);
    assert(
        std::get<renderer::SpriteProxy>(runtime.lifecycleEvents()[2].object.payload).texture.id.slot
        == 1);
    assert(!runtime.renderScene().find(originalId));
    assert(runtime.renderScene().size() == 1);
    for (unsigned display = 0; display < 30; ++display) {
        assert(world.update(.016) == renderer::RenderWorldUpdateStatus::NoNewState);
        view.frameIndex = display;
        assert(runtime.renderScene().buildDrawPacket(view, proxies)
            == renderer::RenderSceneStatus::Success);
        assert(!packets.buildDrawPacket(proxies, packet));
        assert(packet.instances.size() == 1 && !packet.validate());
    }
    // Bad transform and packet capacity fail before modifying the last output.
    const auto retained = packet.instances.front();
    auto invalid = proxies;
    invalid.proxies.front().properties.worldTransform.m[12] = 1;
    assert(packets.buildDrawPacket(invalid, packet));
    assert(std::memcmp(&retained, &packet.instances.front(), sizeof(retained)) == 0);
    renderer::RenderSceneUpdateBatch update(4);
    update.revision = runtime.renderScene().revision() + 1;
    update.upserts.assign(invalid.proxies.begin(), invalid.proxies.end());
    assert(runtime.renderScene().apply(update) == renderer::RenderSceneStatus::InvalidTransform);
    update.upserts.assign(proxies.proxies.begin(), proxies.proxies.end());
    std::get<renderer::SpriteProxy>(update.upserts.front().payload).texture.data.reset();
    assert(runtime.renderScene().apply(update) == renderer::RenderSceneStatus::InvalidResource);
    assert(runtime.renderScene().buildDrawPacket(view, proxies)
        == renderer::RenderSceneStatus::Success);
    assert(!packets.buildDrawPacket(proxies, packet));
    auto second = proxies.proxies.front();
    second.properties.id = {3, 1};
    proxies.proxies.push_back(second);
    renderer::SpriteDrawPacket tooSmall(1);
    assert(packets.buildDrawPacket(proxies, tooSmall) && tooSmall.instances.empty());
    const char* wrongThread = nullptr;
    std::thread other([&] {
        wrongThread = packets.buildDrawPacket(proxies, packet);
    });
    other.join();
    assert(wrongThread && std::string_view(wrongThread) == "ARP-2D-PACKET-WRONG-THREAD");
    assert(packet.instances.size() == 1);
    assert(!packets.buildDrawPacket(proxies, packet));
    assert(packet.instances.size() == 2 && packet.batches.size() == 1
        && packet.batches.front().count == 2);
    const auto atlas = packet.batches.front().atlas;
    std::get<renderer::SpriteProxy>(proxies.proxies.back().payload).texture.id.version = 0;
    const auto* stale = packets.buildDrawPacket(proxies, packet);
    assert(stale && std::string_view(stale) == "ARP-2D-PROXY-ATLAS");
    assert(packet.instances.size() == 2 && packet.batches.size() == 1
        && packet.batches.front().atlas == atlas && packet.batches.front().count == 2);
    if (argc > 1) {
        auto device = rhi::createNullDevice();
        assert(device && test::NullHiddenFrameFixture::run(*device).success);
    }
    std::cout
        << "PASS sprite lifecycle, state overwrite, bounded events, immutable versions, transactional packets, 30 retained displays\n";
}
