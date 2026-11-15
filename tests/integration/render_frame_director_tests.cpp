#include "2d/scene_2d_render_queue.h"
#include "3d/scene_3d_render_queue.h"
#include "core/memory/cpu_allocator.h"
#include "renderer/frame/render_frame_director.h"
#include "renderer/frame/render_frame_payload_adapter.h"
#include "renderer/frame/render_pass_provider.h"
#include "renderer/pipeline/scene_runtime_pipeline_payload.h"
#include "renderer/render_graph/compiled_frame_graph.h"
#include "renderer/render_graph/render_graph.h"
#include "renderer/scene_runtime_frame_rhi_planner.h"
#include "rhi/backends/null/null_backend.h"
#include "scene/presentation/scene_runtime_metadata.h"
#include "scene/scene_traversal_snapshot.h"
#include "tests/fixtures/owned_render_payload.h"
#include "ui/ui.h"

#include <array>
#include <cassert>
#include <stdexcept>
#include <string_view>
#include <type_traits>
#include <utility>

namespace {

// These were independent borrowed transport channels. They must remain absent
// even when owning custody has been supplied for the rest of a custom frame.
template <class T, class = void> struct HasBorrowedRequest : std::false_type {};

template <class T>
struct HasBorrowedRequest<T, std::void_t<decltype(std::declval<T>().pipelinePayload)>>
    : std::true_type {};

template <class T, class = void> struct HasBorrowedRequestName : std::false_type {};

template <class T>
struct HasBorrowedRequestName<T,
    std::void_t<decltype(std::declval<T>().pipelinePayloadContractName)>> : std::true_type {};

template <class T, class = void> struct HasBorrowedRequestVersion : std::false_type {};

template <class T>
struct HasBorrowedRequestVersion<T,
    std::void_t<decltype(std::declval<T>().pipelinePayloadContractVersion)>> : std::true_type {};

static_assert(!HasBorrowedRequest<arp::renderer::RenderFrameRequest>::value);
static_assert(!HasBorrowedRequestName<arp::renderer::RenderFrameRequest>::value);
static_assert(!HasBorrowedRequestVersion<arp::renderer::RenderFrameRequest>::value);

constexpr const char* kSceneContract = "tests/DirectorScenePayload";
constexpr const char* kGuiContract = "tests/DirectorGuiPayload";

struct DirectorSceneTag {
    static constexpr auto name = kSceneContract;
};

struct DirectorGuiTag {
    static constexpr auto name = kGuiContract;
};

struct LegacyOnlyTag {
    static constexpr auto name = "tests/LegacyOnlyPayload";
};

struct LegacySceneTag {
    static constexpr auto name = "tests/LegacySceneFallback";
};

struct UncoveredParticleTag {
    static constexpr auto name = "tests/UncoveredParticlePayload";
};

using DirectorScenePayload =
    arp::test::RenderPayloadToken<arp::renderer::CustomWorkloadPayloadKind::SceneDrawPlan,
        DirectorSceneTag>;
using DirectorGuiPayload =
    arp::test::RenderPayloadToken<arp::renderer::CustomWorkloadPayloadKind::GuiDrawData,
        DirectorGuiTag>;
using LegacyOnlyPayload =
    arp::test::RenderPayloadToken<arp::renderer::CustomWorkloadPayloadKind::SceneDrawPlan,
        LegacyOnlyTag>;
using LegacyScenePayload = arp::test::
    RenderPayloadToken<arp::renderer::CustomWorkloadPayloadKind::SceneDrawPlan, LegacySceneTag, 7>;
using UncoveredParticlePayload =
    arp::test::RenderPayloadToken<arp::renderer::CustomWorkloadPayloadKind::ParticleDrawPlan,
        UncoveredParticleTag>;

arp::renderer::OwnedRenderPayload makePayloadRef(arp::renderer::CustomWorkloadPayloadKind kind,
    const void* object,
    const char* contractName,
    std::uint32_t contractVersion)
{
    if (contractName
        && std::strcmp(contractName, arp::renderer::kSceneRuntimePipelinePayloadContract) == 0
        && contractVersion == arp::renderer::kSceneRuntimePipelinePayloadVersion)
        return arp::test::captureRenderPayload(
            *static_cast<const arp::renderer::SceneRuntimePipelinePayload*>(object));
    if (contractName && std::strcmp(contractName, kSceneContract) == 0)
        return arp::test::captureRenderPayload(
            DirectorScenePayload{*static_cast<const int*>(object)});
    if (contractName && std::strcmp(contractName, kGuiContract) == 0)
        return arp::test::captureRenderPayload(
            DirectorGuiPayload{*static_cast<const int*>(object)});
    if (contractName && std::strcmp(contractName, LegacyOnlyTag::name) == 0)
        return arp::test::captureRenderPayload(LegacyOnlyPayload{*static_cast<const int*>(object)});
    if (contractName && std::strcmp(contractName, LegacySceneTag::name) == 0)
        return arp::test::captureRenderPayload(
            LegacyScenePayload{*static_cast<const int*>(object)});
    if (contractName && std::strcmp(contractName, UncoveredParticleTag::name) == 0)
        return arp::test::captureRenderPayload(
            UncoveredParticlePayload{*static_cast<const int*>(object)});
    return {};
}

arp::renderer::CustomRenderFrameWorkloadDesc makeBaseWorkloadDesc()
{
    arp::renderer::CustomRenderFrameWorkloadDesc desc;
    desc.extent = arp::rhi::Extent2D{320, 180};
    desc.colorFormat = arp::rhi::TextureFormat::Bgra8Unorm;
    desc.frameSerial = 7u;
    desc.backbufferState = arp::rhi::ResourceState::Present;
    return desc;
}

void allowPrototypeLegacyFallback(arp::renderer::CustomRenderFrameWorkloadDesc& desc,
    const char* name = "tests/DirectorPrototypeLegacyFallback")
{
    desc.resourceContracts[0] = {
        name,
        arp::renderer::CustomResourceSemantic::PrototypeLegacyFallback,
        arp::renderer::CustomUploadMetadataSource::None,
        {},
        arp::rhi::TextureFormat::Unknown,
        0u,
        0u,
        0u,
        "test explicitly allows legacy fallback",
    };
    desc.resourceContractCount = 1u;
}

arp::render_graph::TextureHandle createBackbuffer(
    arp::render_graph::FrameGraph& graph, arp::rhi::GpuDevice& device)
{
    return graph.importTexture(device
            .createTexture({
                "DirectorBackbuffer",
                {320u, 180u, 1u},
                arp::rhi::TextureFormat::Bgra8Unorm,
                arp::rhi::TextureUsage::RenderAttachment | arp::rhi::TextureUsage::Sampled,
                arp::rhi::MemoryUsage::GpuOnly,
                arp::rhi::ResourceState::Present,
                1u,
            })
            .takeValue());
}

arp::renderer::RenderPipelineGraphCompositionContext makeCompositionContext(
    const arp::renderer::OwnedRenderPayload& payload, bool sceneEnabled)
{
    arp::renderer::RenderFrameRequest request;
    request.view.extent = {320, 180};
    request.view.colorFormat = arp::rhi::TextureFormat::Bgra8Unorm;
    request.view.frameIndex = 1u;
    request.ownedPayload = payload;

    arp::rhi::AcquiredFrame acquired;
    acquired.success = true;
    acquired.frameSerial = 7u;
    acquired.frameIndex = 1u;

    return {
        acquired,
        request,
        sceneEnabled,
    };
}

arp::renderer::RendererRhiFramePlanDesc makePreparedSceneRuntimeFramePlan(
    const arp::renderer::RendererSceneRuntimeFrame& frame)
{
    arp::renderer::RendererSceneRuntimeFrameRhiPlanner planner({
        1u,
        2u,
        2u,
        8u,
        128u,
        256u,
        16u,
    });
    const std::array<arp::render_graph::RhiDrawIndexedCommand, 3> arguments{
        {{3u, 1u, 0u, 0, 0u}, {6u, 2u, 3u, -1, 2u}, {12u, 1u, 9u, 4, 7u}}};
    arp::renderer::RendererSceneRuntimeFrameRhiPlanRequest request;
    request.frame = &frame;
    const auto planned = planner.plan(request, {1u, arguments});
    assert(planned.ok());
    return planned.framePlan();
}

class CountingAdapter final : public arp::renderer::IRenderFramePayloadAdapter {
public:
    CountingAdapter(arp::renderer::CustomWorkloadPayloadKind kind,
        const char* contractName,
        const char* intentName)
        : intentName_(intentName)
    {
        key_.kind = kind;
        key_.contractName = contractName;
        key_.contractVersion = 1u;
    }

    arp::renderer::RenderFramePayloadAdapterKey key() const override { return key_; }

    arp::renderer::RenderFramePayloadAdapterResult adapt(
        const arp::renderer::OwnedRenderPayload&) const override
    {
        ++callCount_;
        arp::renderer::RenderFramePayloadAdapterResult result;
        result.success = true;
        result.intent.contractName = intentName_;
        result.intent.contractVersion = 1u;
        return result;
    }

    int callCount() const { return callCount_; }

private:
    arp::renderer::RenderFramePayloadAdapterKey key_;
    const char* intentName_ = nullptr;
    mutable int callCount_ = 0;
};

class CountingProvider final : public arp::renderer::IRenderPassProvider {
public:
    const char* providerId() const override { return "tests/CountingProvider"; }

    arp::renderer::RenderFrameStage stage() const override
    {
        return arp::renderer::RenderFrameStage::WorldOpaque;
    }

    const char* capabilityLabel() const override { return "tests/director-provider"; }

    bool supports(const arp::renderer::RenderFrameIntent&) const override { return true; }

    arp::renderer::RenderPassProviderResult provide(
        const arp::renderer::RenderFrameIntent& intent) const override
    {
        ++callCount_;
        arp::renderer::RenderPassProviderResult result;
        result.success = true;

        arp::renderer::RenderPassDeclaration pass;
        pass.id = intent.contractName == arp::core::pmr::String("tests/SceneIntent")
            ? "DirectorScenePass"
            : "DirectorGuiPass";
        pass.stage = arp::renderer::RenderFrameStage::WorldOpaque;
        pass.declaredOrder = result.passes.size();
        pass.providerId = providerId();
        pass.capabilityLabel = capabilityLabel();
        arp::renderer::RenderFrameAttachmentUse backbufferWrite;
        backbufferWrite.attachmentId = "Backbuffer";
        backbufferWrite.state = arp::rhi::ResourceState::ColorAttachment;
        backbufferWrite.access = arp::renderer::RenderFrameAttachmentAccess::Write;
        pass.attachmentUses.push_back(backbufferWrite);
        result.passes.push_back(pass);
        return result;
    }

    int callCount() const { return callCount_; }

private:
    mutable int callCount_ = 0;
};

// Exercises the production base composition rather than a second feature registry.
class GraphRecordingPipeline final : public arp::renderer::RenderPipeline {
public:
    explicit GraphRecordingPipeline(
        arp::core::pmr::Vector<arp::core::pmr::String>& trace, bool failScene = false)
        : trace_(trace), failScene_(failScene)
    {
        desc_.name = "GraphComposition";
        desc_.colorFormat = arp::rhi::TextureFormat::Bgra8Unorm;
        desc_.depthFormat = arp::rhi::TextureFormat::D32Float;
        desc_.extent = {320u, 180u};
        desc_.usesDepth = true;
    }

    const arp::renderer::RenderPipelineDesc& desc() const override { return desc_; }

    arp::renderer::RendererResult create(const arp::renderer::RenderPipelineCreateContext&) override
    {
        return {true, {}};
    }

    arp::renderer::RendererResult resize(arp::rhi::Extent2D) override { return {true, {}}; }

    arp::renderer::RendererResult render(arp::renderer::RenderPipelineContext&) override
    {
        assert(false); // Graph composition must not submit a standalone render.
        return {false, "TEST-STANDALONE-RENDER-UNEXPECTED"};
    }

    arp::renderer::RendererResult recordGraph(
        arp::render_graph::RenderContext&, arp::renderer::RenderPipelineContext& context) override
    {
        assert(context.colorTexture && context.colorTarget.target == context.colorTexture->id());
        assert(context.depthTexture && context.depthTarget);
        assert(context.depthTarget->target == context.depthTexture->id());
        assert(context.depthTarget->format == desc_.depthFormat);
        trace_.push_back("Scene");
        return failScene_ ? arp::renderer::RendererResult{false, "TEST-COMPOSE-SCENE-FAILURE"}
                          : arp::renderer::RendererResult{true, {}};
    }

private:
    arp::renderer::RenderPipelineDesc desc_;
    arp::core::pmr::Vector<arp::core::pmr::String>& trace_;
    bool failScene_;
};

void pipeline_composes_real_graph_callbacks_and_stops_on_failure()
{
    for (const bool failScene : {false, true}) {
        auto device = arp::rhi::createNullDevice();
        arp::render_graph::FrameGraph graph(*device);
        graph.setPassCullingEnabled(false);
        const auto backbuffer = createBackbuffer(graph, *device);
        arp::core::pmr::Vector<arp::core::pmr::String> trace;
        GraphRecordingPipeline pipeline(trace, failScene);
        arp::renderer::RenderPipelineFrameFeatures features;
        features.particlesWithColor =
            [&](arp::render_graph::RenderContext&,
                const arp::renderer::RenderGraphColorTargetContext& target) {
                assert(target.valid());
                assert(target.colorTexture == &graph.texture(backbuffer));
                trace.push_back("Particles");
            };
        features.gui = [&](arp::render_graph::RenderContext&) {
            trace.push_back("Gui");
        };
        features.debugOverlay = [&](arp::render_graph::RenderContext&) {
            trace.push_back("DebugOverlay");
        };
        const auto composed = pipeline.composeGraph(
            graph, backbuffer, makeCompositionContext({}, true), std::move(features));
        assert(composed.success);
        assert(trace.empty()); // Composition only declares work; callbacks run on execution.
        const auto compiled = graph.compile();
        assert(compiled.passes().size() == 4u);
        arp::rhi::CommandEncoderDesc recording{"GraphComposition"};
        // Callbacks only observe CPU contexts; the graph owns all recorded barriers.
        recording.maxRecordedCommandCount =
            static_cast<std::uint32_t>(compiled.barrierPlan().size());
        recording.maxVertexBufferSlots = 0u;
        recording.maxResourceOwners = 2u; // Imported color and graph-owned depth.
        recording.maxDescriptorStorageBytes = 0u;
        graph.setCommandEncoderDesc(std::move(recording));
        bool rejected = false;
        try {
            graph.execute();
        } catch (const std::runtime_error& error) {
            rejected = std::string_view(error.what()).find("TEST-COMPOSE-SCENE-FAILURE")
                != std::string_view::npos;
        }
        assert(rejected == failScene);
        assert(graph.lastExecutionSubmitted() == !failScene);
        assert(trace.size() == (failScene ? 1u : 4u));
        assert(trace[0] == "Scene");
        if (!failScene) {
            assert(trace[1] == "Particles");
            assert(trace[2] == "Gui");
            assert(trace[3] == "DebugOverlay");
        }
    }
}

class LegacyPipeline final : public arp::renderer::RenderPipeline {
public:
    const arp::renderer::RenderPipelineDesc& desc() const override { return desc_; }

    arp::renderer::RendererResult create(const arp::renderer::RenderPipelineCreateContext&) override
    {
        return {true, {}};
    }

    arp::renderer::RendererResult resize(arp::rhi::Extent2D) override { return {true, {}}; }

    arp::renderer::RendererResult render(arp::renderer::RenderPipelineContext&) override
    {
        return {false, "LegacyPipeline render is not used by director tests."};
    }

    arp::renderer::RendererResult composeGraph(arp::render_graph::FrameGraph& graph,
        arp::render_graph::TextureHandle backbuffer,
        const arp::renderer::RenderPipelineGraphCompositionContext& context,
        arp::renderer::RenderPipelineFrameFeatures) override
    {
        ++composeCalls_;
        lastPayload_ = context.request.ownedPayload;
        graph.addPass("LegacyFallbackPass")
            .write(backbuffer, arp::rhi::ResourceState::ColorAttachment)
            .execute([owner = lastPayload_, this](arp::render_graph::RenderContext&) {
                if (const auto* payload = owner.as<LegacyScenePayload>())
                    observedValue_ = payload->value;
            });
        return {true, {}};
    }

    int composeCalls() const { return composeCalls_; }

    const arp::renderer::OwnedRenderPayload& lastPayload() const { return lastPayload_; }

    const char* lastPayloadContractName() const { return lastPayload_.contractName(); }

    std::uint32_t lastPayloadContractVersion() const { return lastPayload_.contractVersion(); }

    void releasePayload() { lastPayload_ = {}; }

    int observedValue() const { return observedValue_; }

private:
    arp::renderer::RenderPipelineDesc desc_;
    int composeCalls_ = 0;
    arp::renderer::OwnedRenderPayload lastPayload_;
    int observedValue_ = -1;
};

arp::scene::SceneTraversalSnapshot makeSnapshot()
{
    arp::core::pmr::Vector<arp::scene::SceneTraversalNode> nodes;
    arp::scene::SceneTraversalNode node;
    node.objectId = arp::scene::GameObjectId::fromValue(1);
    node.parentId = arp::scene::GameObjectId::invalid();
    node.active = true;
    node.activeInHierarchy = true;
    nodes.push_back(node);
    return arp::scene::SceneTraversalSnapshot::success(std::move(nodes));
}

arp::core::pmr::Vector<arp::scene::ResolvedCamera> makeCameras()
{
    arp::core::pmr::Vector<arp::scene::ResolvedCamera> cameras;
    arp::scene::ResolvedCamera camera;
    camera.objectId = arp::scene::GameObjectId::fromValue(2);
    camera.componentId = arp::scene::ComponentId::fromValue(3);
    camera.visibleQueues = arp::scene::RenderQueueMask::world2DAnd3D();
    cameras.push_back(camera);
    return cameras;
}

arp::scene3d::Scene3DRenderQueue make3DQueue()
{
    arp::scene3d::Scene3DRenderQueue queue;
    arp::scene3d::Scene3DRenderItem item;
    item.kind = arp::scene3d::Scene3DRenderItemKind::Mesh;
    item.objectId = arp::scene::GameObjectId::fromValue(4);
    item.mesh = arp::renderer::MeshHandle{5};
    item.material = arp::renderer::MaterialHandle{6};
    item.worldBounds =
        arp::scene3d::Bounds3D::explicitBounds({0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f});
    queue.addItem(item);
    return queue;
}

arp::scene2d::Scene2DRenderQueue make2DQueue()
{
    arp::scene2d::Scene2DRenderQueue queue;
    arp::scene2d::Scene2DRenderItem item;
    item.kind = arp::scene2d::Scene2DRenderItemKind::Sprite;
    item.objectId = arp::scene::GameObjectId::fromValue(7);
    item.sprite = arp::scene2d::SpriteHandle{8};
    item.material = arp::renderer::MaterialHandle{9};
    item.texture = arp::renderer::TextureHandle{10};
    item.worldBounds =
        arp::scene2d::Bounds2D::explicitBounds({0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 0.0f});
    queue.addSprite(item);
    return queue;
}

arp::ui::RenderQueue makeUiQueue()
{
    arp::ui::RenderQueue queue;
    arp::ui::UIRenderItem item;
    item.widgetId = arp::ui::WidgetId::fromValue(11);
    item.rect = arp::ui::LayoutRect::fromOriginSize(0.0f, 0.0f, 32.0f, 16.0f);
    item.clipRect = item.rect;
    item.material = arp::renderer::MaterialHandle{12};
    item.texture = arp::renderer::TextureHandle{13};
    queue.addItem(item);
    return queue;
}

struct SceneRuntimeFixture {
    arp::scene::SceneTraversalSnapshot snapshot;
    arp::core::pmr::Vector<arp::scene::ResolvedCamera> cameras;
    arp::scene3d::Scene3DRenderQueue queue3D;
    arp::scene2d::Scene2DRenderQueue queue2D;
    arp::ui::RenderQueue uiQueue;
    arp::renderer::RendererSceneRuntimeFrame frame;
    arp::renderer::SceneRuntimePipelinePayload payload;

    SceneRuntimeFixture()
        : snapshot(makeSnapshot()), cameras(makeCameras()), queue3D(make3DQueue()),
          queue2D(make2DQueue()), uiQueue(makeUiQueue()), frame(makeFrame()), payload({
                                                                                  frame,
                                                                              })
    {}

    arp::renderer::RendererSceneRuntimeFrame makeFrame() const
    {
        arp::renderer::RendererSceneRuntimeFrameInput input;
        input.snapshot = &snapshot;
        input.resolvedCameras = &cameras;
        input.scene3DQueue = &queue3D;
        input.scene2DQueue = &queue2D;
        input.uiQueue = &uiQueue;
        input.oneCompatibleWorldUiPassIntent = true;
        arp::renderer::RendererSceneRuntimeFrameBuilder builder({3, 8, 8, 8});
        const auto result = builder.build(input);
        assert(result.ok());
        return result.frame();
    }
};

void director_rejects_declarations_without_executable_submit()
{
    static int scenePayload = 0;
    static int guiPayload = 0;
    auto desc = makeBaseWorkloadDesc();
    desc.scene = arp::renderer::CustomWorkloadSection::enabled(
        makePayloadRef(arp::renderer::CustomWorkloadPayloadKind::SceneDrawPlan,
            &scenePayload,
            kSceneContract,
            1u));
    desc.gui = arp::renderer::CustomWorkloadSection::enabled(makePayloadRef(
        arp::renderer::CustomWorkloadPayloadKind::GuiDrawData, &guiPayload, kGuiContract, 1u));
    const arp::renderer::CustomRenderFrameWorkload workload(desc);

    auto device = arp::rhi::createNullDevice();
    arp::render_graph::FrameGraph graph(*device);
    const auto backbuffer = createBackbuffer(graph, *device);

    CountingAdapter sceneAdapter(arp::renderer::CustomWorkloadPayloadKind::SceneDrawPlan,
        kSceneContract,
        "tests/SceneIntent");
    CountingAdapter guiAdapter(
        arp::renderer::CustomWorkloadPayloadKind::GuiDrawData, kGuiContract, "tests/GuiIntent");
    CountingProvider provider;

    arp::renderer::RenderFrameDirector director({false});
    assert(director.registerPayloadAdapter(sceneAdapter).success);
    assert(director.registerPayloadAdapter(guiAdapter).success);
    assert(director.registerPassProvider(provider).success);

    const auto result = director.compose({
        workload,
        graph,
        backbuffer,
        makeCompositionContext(desc.scene.payload(), true),
        nullptr,
        {},
    });
    assert(!result.success);
    assert(result.decision.mode == arp::renderer::RenderFrameExecutionMode::DiagnosticFailure);
    assert(result.diagnostics.front().code
        == arp::renderer::RenderFrameDirectorDiagnosticCode::MissingExecutableSubmit);
    assert(sceneAdapter.callCount() == 1);
    assert(guiAdapter.callCount() == 1);
    assert(provider.callCount() == 2);

    assert(graph.compile().passes().empty());
}

void director_rejects_legacy_pipeline_without_explicit_fallback_contract()
{
    static int scenePayload = 0;
    auto desc = makeBaseWorkloadDesc();
    desc.scene = arp::renderer::CustomWorkloadSection::enabled(
        makePayloadRef(arp::renderer::CustomWorkloadPayloadKind::SceneDrawPlan,
            &scenePayload,
            "tests/LegacyOnlyPayload",
            1u));
    const arp::renderer::CustomRenderFrameWorkload workload(desc);

    auto device = arp::rhi::createNullDevice();
    arp::render_graph::FrameGraph graph(*device);
    const auto backbuffer = createBackbuffer(graph, *device);
    LegacyPipeline legacy;

    arp::renderer::RenderFrameDirector director({false});
    const auto result = director.compose({
        workload,
        graph,
        backbuffer,
        makeCompositionContext(desc.scene.payload(), true),
        &legacy,
        {},
    });
    assert(!result.success);
    assert(result.decision.mode == arp::renderer::RenderFrameExecutionMode::DiagnosticFailure);
    assert(!result.diagnostics.empty());
    assert(result.diagnostics.front().code
        == arp::renderer::RenderFrameDirectorDiagnosticCode::LegacyPipelineFallbackUsed);
    assert(result.diagnostics.front().message.find(
               "without an explicit Prototype/Legacy fallback resource contract")
        != arp::core::pmr::String::npos);
    assert(legacy.composeCalls() == 0);
}

void director_rejects_missing_custody_before_invocation()
{
    using namespace arp::renderer;
    auto desc = makeBaseWorkloadDesc();
    desc.scene = CustomWorkloadSection::enabled({});
    auto device = arp::rhi::createNullDevice();
    arp::render_graph::FrameGraph graph(*device);
    const auto backbuffer = createBackbuffer(graph, *device);
    graph.addPass("AlreadyValid").externalSideEffects().execute([](auto&) {});
    CountingAdapter adapter(
        CustomWorkloadPayloadKind::SceneDrawPlan, kSceneContract, "tests/SceneIntent");
    RenderFrameDirector director({false});
    assert(director.registerPayloadAdapter(adapter).success);
    LegacyPipeline legacy;
    const auto rejected = director.compose({CustomRenderFrameWorkload(desc),
        graph,
        backbuffer,
        makeCompositionContext(desc.scene.payload(), true),
        &legacy,
        {}});
    assert(!rejected.success && adapter.callCount() == 0 && legacy.composeCalls() == 0);
    assert(rejected.diagnostics.front().code
        == RenderFrameDirectorDiagnosticCode::WorkloadValidationFailed);
    assert(graph.compile().passes().size() == 1);
    allowPrototypeLegacyFallback(desc);
    const auto prototype = director.compose({CustomRenderFrameWorkload(desc),
        graph,
        backbuffer,
        makeCompositionContext(desc.scene.payload(), true),
        &legacy,
        {}});
    assert(!prototype.success && adapter.callCount() == 0 && legacy.composeCalls() == 0);
    assert(prototype.diagnostics.front().code
        == RenderFrameDirectorDiagnosticCode::WorkloadValidationFailed);
    assert(graph.compile().passes().size() == 1);
}

void director_uses_legacy_pipeline_for_explicit_prototype_fallback_contracts()
{
    static int scenePayload = 0;
    auto desc = makeBaseWorkloadDesc();
    desc.scene = arp::renderer::CustomWorkloadSection::enabled(
        makePayloadRef(arp::renderer::CustomWorkloadPayloadKind::SceneDrawPlan,
            &scenePayload,
            "tests/LegacyOnlyPayload",
            1u));
    allowPrototypeLegacyFallback(desc);
    const arp::renderer::CustomRenderFrameWorkload workload(desc);

    auto device = arp::rhi::createNullDevice();
    arp::render_graph::FrameGraph graph(*device);
    const auto backbuffer = createBackbuffer(graph, *device);
    LegacyPipeline legacy;

    arp::renderer::RenderFrameDirector director({false});
    auto context =
        makeCompositionContext(arp::test::captureRenderPayload(LegacyScenePayload{99}), true);
    const auto result = director.compose({
        workload,
        graph,
        backbuffer,
        context,
        &legacy,
        {},
    });
    assert(result.success);
    assert(result.decision.mode == arp::renderer::RenderFrameExecutionMode::LegacyPipelineFallback);
    assert(!result.diagnostics.empty());
    assert(result.diagnostics.front().code
        == arp::renderer::RenderFrameDirectorDiagnosticCode::LegacyPipelineFallbackUsed);
    assert(result.diagnostics.front().message.find("Prototype/Legacy fallback")
        != arp::core::pmr::String::npos);
    assert(legacy.composeCalls() == 1);
    assert(legacy.lastPayload().as<LegacyOnlyPayload>());
    assert(!legacy.lastPayload().as<LegacyScenePayload>());

    graph.execute();
    assert(graph.executionTrace()[0] == arp::core::pmr::String("LegacyFallbackPass"));
}

void director_routes_legacy_scene_fallback_payload_only_for_fallback()
{
    SceneRuntimeFixture fixture;
    static int uncoveredParticlePayload = 0;
    auto desc = makeBaseWorkloadDesc();
    desc.scene = arp::renderer::CustomWorkloadSection::enabled(
        makePayloadRef(arp::renderer::CustomWorkloadPayloadKind::SceneDrawPlan,
            &fixture.payload,
            arp::renderer::kSceneRuntimePipelinePayloadContract,
            arp::renderer::kSceneRuntimePipelinePayloadVersion));
    desc.legacySceneFallback = [] {
        int source = 73;
        auto captured = makePayloadRef(arp::renderer::CustomWorkloadPayloadKind::SceneDrawPlan,
            &source,
            "tests/LegacySceneFallback",
            7u);
        source = -1;
        return arp::renderer::CustomWorkloadSection::enabled(captured);
    }();
    desc.particles = arp::renderer::CustomWorkloadSection::enabled(
        makePayloadRef(arp::renderer::CustomWorkloadPayloadKind::ParticleDrawPlan,
            &uncoveredParticlePayload,
            "tests/UncoveredParticlePayload",
            1u));
    allowPrototypeLegacyFallback(desc, "tests/DirectorExplicitLegacySceneFallback");
    const arp::renderer::CustomRenderFrameWorkload workload(desc);
    const auto workloadValidation = workload.validate();
    assert(workloadValidation.success);
    assert(workload.scenePayloadContractName()
        == arp::core::pmr::String(arp::renderer::kSceneRuntimePipelinePayloadContract));

    auto device = arp::rhi::createNullDevice();
    arp::render_graph::FrameGraph graph(*device);
    const auto backbuffer = createBackbuffer(graph, *device);
    LegacyPipeline legacy;

    auto preparedPlan = makePreparedSceneRuntimeFramePlan(fixture.frame);
    arp::renderer::RenderFramePreparedRendererFrameConfig preparedConfig;
    preparedConfig.preparedFramePlan = &preparedPlan;
    arp::renderer::RenderFrameDirector director;
    const auto result = director.compose({
        workload,
        graph,
        backbuffer,
        makeCompositionContext(desc.scene.payload(), true),
        &legacy,
        {},
        preparedConfig,
    });
    assert(result.success);
    assert(result.decision.mode == arp::renderer::RenderFrameExecutionMode::LegacyPipelineFallback);
    assert(legacy.composeCalls() == 1);
    const auto compiled = graph.compile();
    assert(compiled.passes().size() == 1u);
    assert(compiled.passes().front().name == "LegacyFallbackPass");
    const auto* retained = legacy.lastPayload().as<LegacyScenePayload>();
    assert(retained && retained->value == 73);
    assert(arp::core::pmr::String(legacy.lastPayloadContractName()) == "tests/LegacySceneFallback");
    assert(legacy.lastPayloadContractVersion() == 7u);
    assert(result.diagnostics.front().message.find("Prototype/Legacy fallback")
        != arp::core::pmr::String::npos);
    legacy.releasePayload();
    graph.execute();
    assert(legacy.observedValue() == 73);
}

void director_uses_default_scene_runtime_adapter_and_provider_before_legacy_pipeline()
{
    SceneRuntimeFixture fixture;
    auto desc = makeBaseWorkloadDesc();
    desc.scene = arp::renderer::CustomWorkloadSection::enabled(
        makePayloadRef(arp::renderer::CustomWorkloadPayloadKind::SceneDrawPlan,
            &fixture.payload,
            arp::renderer::kSceneRuntimePipelinePayloadContract,
            arp::renderer::kSceneRuntimePipelinePayloadVersion));
    const arp::renderer::CustomRenderFrameWorkload workload(desc);

    auto device = arp::rhi::createNullDevice();
    arp::render_graph::FrameGraph graph(*device);
    const auto backbuffer = createBackbuffer(graph, *device);
    LegacyPipeline legacy;
    auto preparedPlan = makePreparedSceneRuntimeFramePlan(fixture.frame);
    arp::renderer::RenderFramePreparedRendererFrameConfig preparedConfig;
    preparedConfig.preparedFramePlan = &preparedPlan;
    preparedConfig.framePlanBridge = {2u, 8u, 4u, 2u};
    preparedConfig.maxDrawCommandsPerPass = 16u;
    preparedConfig.shaderArtifactRootPolicy = "tests/explicit-scene-runtime-artifacts";

    arp::renderer::RenderFrameDirector director;
    const auto result = director.compose({
        workload,
        graph,
        backbuffer,
        makeCompositionContext(desc.scene.payload(), true),
        &legacy,
        {},
        preparedConfig,
    });
    assert(result.success);
    assert(result.decision.mode == arp::renderer::RenderFrameExecutionMode::PreparedSubmit);
    assert(legacy.composeCalls() == 0);
    assert(result.decision.preparedSubmitRequirements.size() == 1u);
    const auto& prepared = result.decision.preparedSubmitRequirements.front();
    assert(prepared.required);
    assert(prepared.plannerContractName
        == arp::core::pmr::String("renderer/SceneRuntimeRhiFramePlan"));
    assert(prepared.expectedDrawItemCount == fixture.frame.drawItemCount());
    assert(prepared.framePlan.drawPlans.size() == 1u);
    assert(prepared.framePlan.drawPlans.front().drawCommandCount == fixture.frame.drawItemCount());
    assert(prepared.framePlanBridge.maxPasses == 2u);
    assert(prepared.maxDrawCommandsPerPass == 16u);
    assert(prepared.shaderArtifactRootPolicy
        == arp::core::pmr::String("tests/explicit-scene-runtime-artifacts"));
    assert(!prepared.nativeHandleExposedToUpperLayer);

    assert(result.decision.graphPasses.size() == 1u);
    assert(result.decision.graphPasses.front().requiresPreparedSubmit);
    assert(graph.compile().passes().empty());
    // Submission requirements remain independent of their cold input.
    const auto expectedArguments = prepared.framePlan.drawPlans.front().drawCommands;
    preparedPlan.drawPlans.clear();
    fixture.payload.rendererFrame.reset();
    assert(prepared.framePlan.drawPlans.front().drawCommands.size() == expectedArguments.size());
    assert(prepared.framePlan.drawPlans.front().drawCommands[1].indexCount == 6u);
}

void director_rejects_prepared_submit_when_draw_contract_differs_from_prepared_plan()
{
    SceneRuntimeFixture fixture;
    auto desc = makeBaseWorkloadDesc();
    desc.scene = arp::renderer::CustomWorkloadSection::enabled(
        makePayloadRef(arp::renderer::CustomWorkloadPayloadKind::SceneDrawPlan,
            &fixture.payload,
            arp::renderer::kSceneRuntimePipelinePayloadContract,
            arp::renderer::kSceneRuntimePipelinePayloadVersion));
    const arp::renderer::CustomRenderFrameWorkload workload(desc);

    auto device = arp::rhi::createNullDevice();
    arp::render_graph::FrameGraph graph(*device);
    const auto backbuffer = createBackbuffer(graph, *device);
    auto mismatchedPreparedPlan = makePreparedSceneRuntimeFramePlan(fixture.frame);
    ++mismatchedPreparedPlan.drawPlans.front().drawCommandCount;

    arp::renderer::RenderFramePreparedRendererFrameConfig preparedConfig;
    preparedConfig.preparedFramePlan = &mismatchedPreparedPlan;

    arp::renderer::RenderFrameDirector director;
    const auto result = director.compose({
        workload,
        graph,
        backbuffer,
        makeCompositionContext(desc.scene.payload(), true),
        nullptr,
        {},
        preparedConfig,
    });

    assert(!result.success);
    assert(graph.compile().passes().empty());
    assert(result.decision.mode == arp::renderer::RenderFrameExecutionMode::DiagnosticFailure);
    assert(!result.diagnostics.empty());
    assert(result.diagnostics.front().message.find(
               "draw contract differs from the prepared frame plan")
        != arp::core::pmr::String::npos);
}

void director_requires_explicit_owned_draw_plan_before_touching_graph()
{
    SceneRuntimeFixture fixture;
    auto desc = makeBaseWorkloadDesc();
    desc.scene = arp::renderer::CustomWorkloadSection::enabled(
        makePayloadRef(arp::renderer::CustomWorkloadPayloadKind::SceneDrawPlan,
            &fixture.payload,
            arp::renderer::kSceneRuntimePipelinePayloadContract,
            arp::renderer::kSceneRuntimePipelinePayloadVersion));
    const arp::renderer::CustomRenderFrameWorkload workload(desc);
    auto device = arp::rhi::createNullDevice();
    arp::render_graph::FrameGraph graph(*device);
    const auto backbuffer = createBackbuffer(graph, *device);
    graph.addPass("ExistingExecutablePass")
        .externalSideEffects()
        .execute([](arp::render_graph::RenderContext&) {});
    arp::renderer::RenderFrameDirector director;
    arp::renderer::RenderFramePreparedRendererFrameConfig config;
    const auto reject = [&](const char* diagnostic) {
        const auto result = director.compose({workload,
            graph,
            backbuffer,
            makeCompositionContext(desc.scene.payload(), true),
            nullptr,
            {},
            config});
        assert(!result.success);
        assert(result.diagnostics.front().code
            == arp::renderer::RenderFrameDirectorDiagnosticCode::PreparedSubmitRejected);
        assert(result.diagnostics.front().message.find(diagnostic) != arp::core::pmr::String::npos);
        const auto compiled = graph.compile();
        assert(compiled.passes().size() == 1u);
        assert(compiled.passes().front().name == "ExistingExecutablePass");
    };
    reject("RENDER-FRAME-PREPARED-PLAN-MISSING");
    auto plan = makePreparedSceneRuntimeFramePlan(fixture.frame);
    config.preparedFramePlan = &plan;
    plan.drawPlans.front().drawCommands.clear();
    reject("RENDER-FRAME-DRAW-ARGUMENTS-MISSING");
    plan = makePreparedSceneRuntimeFramePlan(fixture.frame);
    config.framePlanBridge.logicalFrameSlots = 0u;
    reject("RenderFrameDirector prepared submit rejected:");
}

void director_rejects_unexecutable_section_alongside_prepared_scene()
{
    SceneRuntimeFixture fixture;
    static int guiPayload = 0;
    auto desc = makeBaseWorkloadDesc();
    desc.scene = arp::renderer::CustomWorkloadSection::enabled(
        makePayloadRef(arp::renderer::CustomWorkloadPayloadKind::SceneDrawPlan,
            &fixture.payload,
            arp::renderer::kSceneRuntimePipelinePayloadContract,
            arp::renderer::kSceneRuntimePipelinePayloadVersion));
    desc.gui = arp::renderer::CustomWorkloadSection::enabled(makePayloadRef(
        arp::renderer::CustomWorkloadPayloadKind::GuiDrawData, &guiPayload, kGuiContract, 1u));
    const arp::renderer::CustomRenderFrameWorkload workload(desc);
    auto device = arp::rhi::createNullDevice();
    arp::render_graph::FrameGraph graph(*device);
    const auto backbuffer = createBackbuffer(graph, *device);
    auto plan = makePreparedSceneRuntimeFramePlan(fixture.frame);
    arp::renderer::RenderFramePreparedRendererFrameConfig config;
    config.preparedFramePlan = &plan;
    CountingAdapter adapter(
        arp::renderer::CustomWorkloadPayloadKind::GuiDrawData, kGuiContract, "tests/GuiIntent");
    CountingProvider provider;
    arp::renderer::RenderFrameDirector director;
    assert(director.registerPayloadAdapter(adapter).success);
    assert(director.registerPassProvider(provider).success);
    const auto result = director.compose({workload,
        graph,
        backbuffer,
        makeCompositionContext(desc.scene.payload(), true),
        nullptr,
        {},
        config});
    assert(!result.success);
    assert(result.diagnostics.front().code
        == arp::renderer::RenderFrameDirectorDiagnosticCode::MissingExecutableSubmit);
    assert(graph.compile().passes().empty());
}

} // namespace

int main()
{
    pipeline_composes_real_graph_callbacks_and_stops_on_failure();
    director_rejects_declarations_without_executable_submit();
    director_rejects_legacy_pipeline_without_explicit_fallback_contract();
    director_rejects_missing_custody_before_invocation();
    director_uses_legacy_pipeline_for_explicit_prototype_fallback_contracts();
    director_routes_legacy_scene_fallback_payload_only_for_fallback();
    director_uses_default_scene_runtime_adapter_and_provider_before_legacy_pipeline();
    director_rejects_prepared_submit_when_draw_contract_differs_from_prepared_plan();
    director_requires_explicit_owned_draw_plan_before_touching_graph();
    director_rejects_unexecutable_section_alongside_prepared_scene();
    return 0;
}
