#include "renderer/render_graph/render_graph.h"
#include "renderer/ui/ui_render_scene.h"
#include "rhi/backends/null/null_backend.h"
#include "tests/fixtures/null_hidden_frame_fixture.h"

#include <cassert>
#include <cstring>
#include <limits>
#include <thread>

namespace {
using namespace arp;
using namespace arp::renderer;

constexpr std::size_t kBytes = 65536;

renderer::ui::UiDrawResourceCaptureDesc resourceDesc()
{
    return {1, 8, 8, 8, 2048, kBytes, core::makeShared<core::CpuMemoryQuota>(kBytes)};
}

renderer::ui::UiSceneDrawInputDesc inputDesc()
{
    return {1, 4, kBytes, core::makeShared<core::CpuMemoryQuota>(kBytes)};
}

renderer::ui::UiDrawPlanLowerResult sourcePlan(float x = 12)
{
    core::pmr::Vector<renderer::ui::UiDrawCommand> commands;
    renderer::ui::UiDrawCommand command;
    command.kind = renderer::ui::UiDrawCommandKind::Text;
    command.rect = {x, 3, 30, 12};
    command.clipRect = {0, 0, 320, 180};
    command.text = "text with owned allocation beyond the short string capacity";
    command.fontToken = "prepared-font";
    commands.push_back(command);
    return renderer::ui::UiDrawPlanLowerResult::success(std::move(commands));
}

core::SharedPtr<const renderer::ui::UiDrawResource> resource(float x = 12, bool debugOnly = false)
{
    auto plan = sourcePlan(x);
    gui::DebugDrawData debug;
    gui::DebugDrawQuad quad;
    quad.rect = {1, 2, 20, 10};
    quad.textureResourceId = "prepared-texture-with-a-long-identity";
    debug.quads.push_back(quad);
    debug.textQuads.push_back({7, {2, 3, 8, 8}, {}});
    core::SharedPtr<const renderer::ui::UiDrawResource> output;
    assert(!renderer::ui::UiDrawResourceCapture::capture(
        debugOnly ? nullptr : &plan, &debug, resourceDesc(), output));
    return output;
}

RenderProxy proxy(RenderObjectId id, RenderResourceLease lease, std::uint64_t order = 0)
{
    RenderProxy result;
    result.properties.id = id;
    result.properties.sortKey = order;
    result.properties.screenSpace = true;
    result.payload = UiDrawProxy{std::move(lease)};
    return result;
}

void captureSeversSourcesAndPreservesOnFailure()
{
    const auto desc = resourceDesc();
    auto source = sourcePlan();
    gui::DebugDrawData debug;
    debug.quads.push_back({});
    core::SharedPtr<const renderer::ui::UiDrawResource> frozen;
    assert(!renderer::ui::UiDrawResourceCapture::capture(&source, &debug, desc, frozen));
    const auto retained = frozen;
    source = renderer::ui::UiDrawPlanLowerResult::failure("source destroyed");
    debug.quads.clear();
    assert(frozen->commands()->front().rect.x == 12);
    assert(frozen->commands()->front().text.size() > 32);
    assert(frozen->debugDraws()->quads.size() == 1);
    assert(desc.quota->liveBytes() > 0);
    const auto reject =
        [&](const auto* plan, const auto* debugSource, auto config, const char* id) {
            const auto* diagnostic =
                renderer::ui::UiDrawResourceCapture::capture(plan, debugSource, config, frozen);
            assert(diagnostic && !std::strcmp(diagnostic, id));
            assert(frozen == retained);
        };
    auto valid = sourcePlan();
    auto invalid = desc;
    invalid.contractVersion = 2;
    reject(&valid, &debug, invalid, "UI-DRAW-RESOURCE-VERSION");
    reject(&source, &debug, desc, "UI-DRAW-RESOURCE-SOURCE");
    invalid = desc;
    invalid.maxStringBytes = 4;
    reject(&valid, &debug, invalid, "UI-DRAW-RESOURCE-STRINGS");
    invalid = desc;
    invalid.maxCpuBytes = 1;
    invalid.quota = core::makeShared<core::CpuMemoryQuota>(1);
    reject(&valid, &debug, invalid, "UI-DRAW-RESOURCE-CPU-BUDGET");
    debug.quads.resize(9);
    reject(&valid, &debug, desc, "UI-DRAW-RESOURCE-CAPACITY");
    auto nan = sourcePlan(std::numeric_limits<float>::quiet_NaN());
    debug.quads.clear();
    reject(&nan, &debug, desc, "UI-DRAW-RESOURCE-GEOMETRY");
}

void exactVersionsTransactionsAndInputBudgets()
{
    RenderResourceRegistry registry({4, 8, kBytes * 4, 0});
    const auto first = registry.publish({0, 1, 1}, resource(10));
    const auto second = registry.publish({1, 1, 1}, resource(20, true));
    assert(first.status == RenderResourceStatus::Success
        && second.status == RenderResourceStatus::Success);
    RenderScene scene(4, &registry);
    RenderSceneUpdateBatch update(4);
    update.revision = 1;
    update.upserts.push_back(proxy({0, 1}, first.lease, 20));
    update.upserts.push_back(proxy({1, 1}, second.lease, 10));
    assert(scene.apply(update) == RenderSceneStatus::Success);
    RenderDrawPacket packet(4);
    RenderView view;
    view.cull = false;
    assert(scene.buildDrawPacket(view, packet) == RenderSceneStatus::Success);
    auto desc = inputDesc();
    renderer::ui::UiSceneDrawInput input;
    assert(!renderer::ui::UiSceneDrawInput::build(packet, registry, desc, input));
    assert(input.valid() && !input.debugOnly() && input.revision() == 1);
    assert(input.blocks().size() == 2 && input.blocks()[0].id.slot == 1);
    const auto old = input.blocks().data();
    const auto reject = [&](const RenderDrawPacket& source,
                            const RenderResourceRegistry& owner,
                            const auto& config,
                            const char* id) {
        const auto* diagnostic =
            renderer::ui::UiSceneDrawInput::build(source, owner, config, input);
        assert(diagnostic && !std::strcmp(diagnostic, id));
        assert(input.blocks().data() == old && input.revision() == 1);
    };
    auto smaller = desc;
    smaller.maxProxies = 1;
    reject(packet, registry, smaller, "UI-SCENE-DRAW-CAPACITY");
    smaller = desc;
    smaller.maxCpuBytes = 1;
    smaller.quota = core::makeShared<core::CpuMemoryQuota>(1);
    reject(packet, registry, smaller, "UI-SCENE-DRAW-BUDGET");
    RenderResourceRegistry foreign({4, 8, kBytes * 4, 0});
    reject(packet, foreign, desc, "UI-SCENE-DRAW-RESOURCE");
    auto forged = packet;
    ++std::get<UiDrawProxy>(forged.proxies[0].payload).draws.id.version;
    reject(forged, registry, desc, "UI-SCENE-DRAW-RESOURCE");
    forged = packet;
    forged.proxies[1].properties.id = forged.proxies[0].properties.id;
    reject(forged, registry, desc, "UI-SCENE-DRAW-DUPLICATE");
    forged = packet;
    forged.proxies[0].properties.worldTransform.m[3] = 5;
    reject(forged, registry, desc, "UI-SCENE-DRAW-TRANSFORM");
    std::thread wrong([&] {
        RenderDrawPacket empty(1);
        reject(empty, registry, desc, "UI-SCENE-DRAW-WRONG-THREAD");
    });
    wrong.join();

    update.revision = 2;
    auto wrongLease = first.lease;
    ++wrongLease.id.generation;
    update.upserts[0] = proxy({0, 1}, wrongLease);
    assert(scene.apply(update) == RenderSceneStatus::InvalidResource);
    assert(scene.revision() == 1 && scene.size() == 2);

    update.upserts.clear();
    update.removals.push_back({0, 1});
    update.removals.push_back({1, 1});
    assert(scene.apply(update) == RenderSceneStatus::Success);
    assert(registry.retire(first.lease.id) == RenderResourceStatus::Success);
    assert(registry.retire(second.lease.id) == RenderResourceStatus::Success);
    for (unsigned frame = 0; frame < 30; ++frame)
        assert(input.blocks()[1].draws->commands()->front().rect.x == 10);
    assert(scene.buildDrawPacket(view, packet) == RenderSceneStatus::Success);
    assert(!renderer::ui::UiSceneDrawInput::build(packet, registry, desc, input));
    assert(input.valid() && input.blocks().empty() && input.revision() == 2);
}

renderer::ui::UiSceneDrawInput temporaryInput()
{
    RenderResourceRegistry registry({1, 2, kBytes, 0});
    const auto admitted = registry.publish({0, 1, 1}, resource(42));
    RenderScene scene(1, &registry);
    RenderSceneUpdateBatch batch(1);
    batch.revision = 1;
    batch.upserts.push_back(proxy({0, 1}, admitted.lease));
    assert(scene.apply(batch) == RenderSceneStatus::Success);
    RenderView view;
    view.cull = false;
    RenderDrawPacket packet(1);
    assert(scene.buildDrawPacket(view, packet) == RenderSceneStatus::Success);
    renderer::ui::UiSceneDrawInput result;
    assert(!renderer::ui::UiSceneDrawInput::build(packet, registry, inputDesc(), result));
    return result;
}

void callbacksRetainDrawInputAfterEverySourceIsGone()
{
    auto input = temporaryInput();
    auto device = rhi::createNullDevice();
    render_graph::FrameGraph graph(*device);
    unsigned recorded = 0;
    graph.addPass("OwningUiInputRecording")
        .externalSideEffects()
        .execute([input, &recorded](render_graph::RenderContext&) {
            assert(input.blocks().size() == 1);
            const auto& block = input.blocks()[0];
            assert(block.draws->commands()->front().rect.x == 42);
            assert(block.draws->debugDraws()->quads.size() == 1);
            ++recorded;
        });
    input = {};
    for (unsigned frame = 0; frame < 30; ++frame)
        graph.execute();
    assert(recorded == 30);
}

void uiSceneCandidatePublicationAndRetention()
{
    auto desc = renderer::ui::UiRenderSceneDesc{resourceDesc(), inputDesc(), 2, kBytes * 2};
    const auto resourceQuota = desc.capture.quota;
    const auto inputQuota = desc.input.quota;
    {
        renderer::ui::UiRenderScene scene(desc);
        auto source = sourcePlan(15);
        assert(!scene.prepare(source.commands()));
        assert(scene.hasPrepared() && !scene.input().valid());
        const auto firstRevision = scene.preparedInput().revision();
        assert(scene.commitPrepared() && !scene.hasPrepared());
        assert(!scene.commitPrepared());
        auto retained = scene.input();
        source = sourcePlan(30);
        assert(!scene.prepare(source.commands()));
        assert(scene.input().revision() == firstRevision);
        assert(scene.preparedInput().blocks()[0].draws->commands()->front().rect.x == 30);
        source = sourcePlan(45);
        assert(scene.preparedInput().blocks()[0].draws->commands()->front().rect.x == 30);
        // Graph composition/compilation can abort without publishing the layer.
        const auto discarded = scene.preparedInput().revision();
        scene.discardPrepared();
        assert(!scene.hasPrepared() && scene.input().revision() == firstRevision);
        assert(!scene.prepare(source.commands()));
        assert(scene.preparedInput().revision() > discarded);
        assert(scene.commitPrepared());
        const auto secondRevision = scene.input().revision();
        // Both version slots are pinned. Failure keeps the accepted scene/input.
        const auto* diagnostic = scene.prepare(source.commands());
        assert(diagnostic && !std::strcmp(diagnostic, "UI-RENDER-SCENE-RESOURCE-PREPARE"));
        assert(!scene.hasPrepared() && scene.input().revision() == secondRevision);
        assert(retained.blocks()[0].draws->commands()->front().rect.x == 15);
        retained = {};
        assert(!scene.prepare(source.commands()));
        const auto pendingRevision = scene.preparedInput().revision();
        std::thread wrong([&] {
            const auto* failure = scene.prepare(source.commands());
            assert(failure && !std::strcmp(failure, "UI-RENDER-SCENE-WRONG-THREAD"));
            assert(!scene.commitPrepared());
            scene.discardPrepared();
        });
        wrong.join();
        assert(scene.hasPrepared() && scene.preparedInput().revision() == pendingRevision);
        assert(scene.commitPrepared());
        auto invalid = sourcePlan(std::numeric_limits<float>::quiet_NaN());
        assert(scene.prepare(invalid.commands()));
        assert(!scene.hasPrepared() && scene.input().revision() == pendingRevision);
        core::pmr::Vector<renderer::ui::UiDrawCommand> empty;
        assert(!scene.prepare(empty));
        assert(scene.commitPrepared());
        assert(scene.input().blocks().size() == 1);
        assert(scene.input().blocks()[0].draws->commands()->empty());
    }
    assert(resourceQuota->liveBytes() == 0 && inputQuota->liveBytes() == 0);
}

void kindSpoofCannotEnterScene()
{
    class Spoof final : public RenderResourceData {
    public:
        RenderResourceKind kind() const noexcept override { return RenderResourceKind::UiDraws; }

        std::size_t ownedBytes() const noexcept override { return sizeof(*this); }
    };

    RenderResourceRegistry registry({1, 2, kBytes, 0});
    const auto resource = registry.publish({0, 1, 1}, core::makeShared<Spoof>());
    assert(resource.status == RenderResourceStatus::Success);
    RenderScene scene(1, &registry);
    RenderSceneUpdateBatch batch(1);
    batch.revision = 1;
    batch.upserts.push_back(proxy({0, 1}, resource.lease));
    assert(scene.apply(batch) == RenderSceneStatus::InvalidResource);
    assert(scene.revision() == 0 && scene.size() == 0);
}
} // namespace

int main(int argc, char** argv)
{
    captureSeversSourcesAndPreservesOnFailure();
    exactVersionsTransactionsAndInputBudgets();
    callbacksRetainDrawInputAfterEverySourceIsGone();
    uiSceneCandidatePublicationAndRetention();
    kindSpoofCannotEnterScene();
    if (argc == 2 && !std::strcmp(argv[1], "--null-hidden-frame")) {
        auto device = arp::rhi::createNullDevice();
        const auto report = arp::test::NullHiddenFrameFixture::run(*device);
        assert(report.success && report.submittedFrameCount == 2);
    }
}
