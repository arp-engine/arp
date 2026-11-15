#include "2d/scene_2d_render_queue.h"
#include "3d/scene_3d_render_queue.h"
#include "core/memory/cpu_allocator.h"
#include "renderer/frame/render_frame_payload_adapter.h"
#include "renderer/frame/scene_runtime_payload_adapter.h"
#include "renderer/pipeline/scene_runtime_pipeline_payload.h"
#include "scene/presentation/scene_runtime_metadata.h"
#include "scene/scene_traversal_snapshot.h"
#include "tests/fixtures/owned_render_payload.h"
#include "ui/ui.h"

#include <cassert>
#include <utility>

namespace {

struct GuiTag {
    static constexpr auto name = "tests/GuiPayload";
};

struct SceneTag {
    static constexpr auto name = "tests/ScenePayload";
};

struct MissingTag {
    static constexpr auto name = "tests/MissingPayload";
};

struct RuntimeTag {
    static constexpr auto name = arp::renderer::kSceneRuntimePipelinePayloadContract;
};

using GuiToken =
    arp::test::RenderPayloadToken<arp::renderer::CustomWorkloadPayloadKind::GuiDrawData, GuiTag, 3>;
using SceneV2Token = arp::test::
    RenderPayloadToken<arp::renderer::CustomWorkloadPayloadKind::SceneDrawPlan, SceneTag, 2>;
using MissingToken =
    arp::test::RenderPayloadToken<arp::renderer::CustomWorkloadPayloadKind::SceneDrawPlan,
        MissingTag>;
using RuntimeV99Token = arp::test::
    RenderPayloadToken<arp::renderer::CustomWorkloadPayloadKind::SceneDrawPlan, RuntimeTag, 99>;
using RuntimeSpoofToken =
    arp::test::RenderPayloadToken<arp::renderer::CustomWorkloadPayloadKind::SceneDrawPlan,
        RuntimeTag,
        arp::renderer::kSceneRuntimePipelinePayloadVersion>;

void assertContains(const arp::core::pmr::String& haystack, const char* needle)
{
    assert(haystack.find(needle) != arp::core::pmr::String::npos);
}

void assertHasDiagnostic(const arp::renderer::RenderFramePayloadAdapterResult& result,
    arp::renderer::RenderFramePayloadAdapterDiagnosticCode code,
    const char* message)
{
    assert(!result.success);
    for (const auto& diagnostic : result.diagnostics) {
        if (diagnostic.code == code) {
            assertContains(diagnostic.message, message);
            return;
        }
    }
    assert(false && "expected payload adapter diagnostic was not reported");
}

class StaticAdapter final : public arp::renderer::IRenderFramePayloadAdapter {
public:
    StaticAdapter(arp::renderer::CustomWorkloadPayloadKind kind,
        const char* contractName,
        std::uint32_t contractVersion)
    {
        key_.kind = kind;
        key_.contractName = contractName;
        key_.contractVersion = contractVersion;
    }

    arp::renderer::RenderFramePayloadAdapterKey key() const override { return key_; }

    arp::renderer::RenderFramePayloadAdapterResult adapt(
        const arp::renderer::OwnedRenderPayload& owner) const override
    {
        ++calls_;
        if (const auto* token = owner.as<GuiToken>())
            lastValue_ = token->value;
        arp::renderer::RenderFramePayloadAdapterResult result;
        result.success = true;
        result.intent.contractName = key_.contractName;
        result.intent.contractVersion = key_.contractVersion;
        return result;
    }

    int calls() const { return calls_; }

    int lastValue() const { return lastValue_; }

private:
    arp::renderer::RenderFramePayloadAdapterKey key_;
    mutable int calls_ = 0, lastValue_ = 0;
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
    item.clipRect = arp::ui::LayoutRect::fromOriginSize(0.0f, 0.0f, 32.0f, 16.0f);
    item.material = arp::renderer::MaterialHandle{12};
    item.texture = arp::renderer::TextureHandle{13};
    queue.addItem(item);
    return queue;
}

arp::renderer::RendererSceneRuntimeFrame makeRendererFrame(
    const arp::scene::SceneTraversalSnapshot& snapshot,
    const arp::core::pmr::Vector<arp::scene::ResolvedCamera>& cameras,
    const arp::scene3d::Scene3DRenderQueue& queue3D,
    const arp::scene2d::Scene2DRenderQueue& queue2D,
    const arp::ui::RenderQueue& uiQueue)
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

arp::renderer::SceneRuntimePipelinePayload makeSceneRuntimePayload(
    const arp::scene::SceneTraversalSnapshot& snapshot,
    const arp::core::pmr::Vector<arp::scene::ResolvedCamera>& cameras,
    const arp::scene3d::Scene3DRenderQueue& queue3D,
    const arp::scene2d::Scene2DRenderQueue& queue2D,
    const arp::ui::RenderQueue& uiQueue,
    const arp::renderer::RendererSceneRuntimeFrame& frame)
{
    return {
        frame,
    };
}

arp::renderer::OwnedRenderPayload makeSceneRuntimePayloadRef(
    const arp::renderer::SceneRuntimePipelinePayload& payload)
{
    return arp::test::captureRenderPayload(payload);
}

void registry_looks_up_adapter_by_contract_key()
{
    StaticAdapter adapter(
        arp::renderer::CustomWorkloadPayloadKind::GuiDrawData, "tests/GuiPayload", 3u);

    arp::renderer::RenderFramePayloadAdapterRegistry registry;
    const auto registration = registry.registerAdapter(adapter);
    assert(registration.success);

    auto input = [] {
        return arp::test::captureRenderPayload(GuiToken{77});
    }();
    const auto result = registry.adaptPayload(input);
    input = {};
    assert(adapter.calls() == 1 && adapter.lastValue() == 77);
    assert(result.success);
    assert(result.intent.contractName == arp::core::pmr::String("tests/GuiPayload"));
    assert(result.intent.contractVersion == 3u);
}

void registry_reports_deterministic_failures()
{
    StaticAdapter adapter(
        arp::renderer::CustomWorkloadPayloadKind::SceneDrawPlan, "tests/ScenePayload", 1u);

    arp::renderer::RenderFramePayloadAdapterRegistry registry;

    auto result = registry.adaptPayload(arp::test::captureRenderPayload(MissingToken{}));
    assertHasDiagnostic(result,
        arp::renderer::RenderFramePayloadAdapterDiagnosticCode::UnknownAdapter,
        "unknown payload adapter");

    result = registry.adaptPayload({});
    assertHasDiagnostic(result,
        arp::renderer::RenderFramePayloadAdapterDiagnosticCode::PayloadValidationFailed,
        "RENDER-ADAPTER-OWNED-PAYLOAD-REQUIRED");

    auto registration = registry.registerAdapter(adapter);
    assert(registration.success);
    registration = registry.registerAdapter(adapter);
    assert(!registration.success);
    assert(registration.diagnostics[0].code
        == arp::renderer::RenderFramePayloadAdapterDiagnosticCode::DuplicateAdapter);

    result = registry.adaptPayload(arp::test::captureRenderPayload(SceneV2Token{}));
    assertHasDiagnostic(result,
        arp::renderer::RenderFramePayloadAdapterDiagnosticCode::VersionMismatch,
        "version mismatch");
    assert(adapter.calls() == 0);
    StaticAdapter missingName(arp::renderer::CustomWorkloadPayloadKind::SceneDrawPlan, "", 1);
    assert(registry.registerAdapter(missingName).diagnostics[0].code
        == arp::renderer::RenderFramePayloadAdapterDiagnosticCode::InvalidAdapterKey);
    StaticAdapter missingVersion(
        arp::renderer::CustomWorkloadPayloadKind::SceneDrawPlan, "test", 0);
    assert(registry.registerAdapter(missingVersion).diagnostics[0].code
        == arp::renderer::RenderFramePayloadAdapterDiagnosticCode::MissingContractVersion);
}

void scene_runtime_adapter_validates_before_casting_payload_object()
{
    arp::renderer::SceneRuntimePayloadAdapter adapter;
    const auto wrongVersion = arp::test::captureRenderPayload(RuntimeV99Token{});
    auto result = adapter.adapt(wrongVersion);
    assertHasDiagnostic(result,
        arp::renderer::RenderFramePayloadAdapterDiagnosticCode::PayloadValidationFailed,
        "RENDER-ADAPTER-CONTRACT-VERSION-MISMATCH");
    result = adapter.adapt(arp::test::captureRenderPayload(RuntimeSpoofToken{}));
    assertHasDiagnostic(result,
        arp::renderer::RenderFramePayloadAdapterDiagnosticCode::PayloadValidationFailed,
        "RENDER-ADAPTER-STORAGE-TYPE-MISMATCH");
    result = adapter.adapt({});
    assertHasDiagnostic(result,
        arp::renderer::RenderFramePayloadAdapterDiagnosticCode::PayloadValidationFailed,
        "RENDER-ADAPTER-OWNED-PAYLOAD-REQUIRED");
}

void scene_runtime_adapter_emits_intent_from_valid_payload()
{
    // The owned input survives source destruction before planning begins.
    auto ownedPayload = [] {
        auto snapshot = makeSnapshot();
        auto cameras = makeCameras();
        auto queue3D = make3DQueue();
        auto queue2D = make2DQueue();
        auto uiQueue = makeUiQueue();
        const auto frame = makeRendererFrame(snapshot, cameras, queue3D, queue2D, uiQueue);
        auto payload = makeSceneRuntimePayload(snapshot, cameras, queue3D, queue2D, uiQueue, frame);
        payload.requiresMultiplePhysicalPasses = true;
        payload.hasExplicitAttachmentContract = true;
        payload.hasExplicitPostprocessContract = false;
        payload.hasExplicitOffscreenContract = true;

        return payload;
    }();
    const auto result = [&] {
        const arp::renderer::SceneRuntimePayloadAdapter adapter;
        return adapter.adapt(makeSceneRuntimePayloadRef(ownedPayload));
    }();
    // Planning output also survives mutation/destruction of its immediate input.
    ownedPayload = {};
    assert(result.success);
    assert(result.diagnostics.empty());

    const auto& intent = result.intent;
    assert(intent.contractName
        == arp::core::pmr::String(arp::renderer::kSceneRuntimePipelinePayloadContract));
    assert(intent.contractVersion == arp::renderer::kSceneRuntimePipelinePayloadVersion);
    assert(intent.requiresMultiplePhysicalPasses);
    assert(intent.hasExplicitAttachmentContract);
    assert(!intent.hasExplicitPostprocessContract);
    assert(intent.hasExplicitOffscreenContract);

    assert(intent.sceneRequirements.size() == 1u);
    assert(intent.sceneRequirements[0].rendererFrame);
    assert(intent.sceneRequirements[0].rendererFrame->queueRecords().size() == 3u);
    assert(intent.sceneRequirements[0].rendererFrame->drawItemCount() == 3u);
    assert(intent.sceneRequirements[0].resolvedCameraCount == 1u);
    assert(intent.sceneRequirements[0].drawItemCount == 3u);
    assert(intent.sceneRequirements[0].materialResourceCount == 3u);
    assert(intent.sceneRequirements[0].textureResourceCount == 2u);
    assert(intent.sceneRequirements[0].compatibleOnePassIntent);

    assert(intent.queueRequirements.size() == 3u);
    assert(intent.queueRequirements[0].kind == arp::renderer::RenderFrameQueueKind::Scene3D);
    assert(intent.queueRequirements[0].order == 0u);
    assert(intent.queueRequirements[0].drawItemCount == 1u);
    assert(intent.queueRequirements[0].materialResourceCount == 1u);
    assert(intent.queueRequirements[0].textureResourceCount == 0u);
    assert(intent.queueRequirements[1].kind == arp::renderer::RenderFrameQueueKind::Scene2D);
    assert(intent.queueRequirements[1].order == 1u);
    assert(intent.queueRequirements[1].drawItemCount == 1u);
    assert(intent.queueRequirements[1].materialResourceCount == 1u);
    assert(intent.queueRequirements[1].textureResourceCount == 1u);
    assert(intent.queueRequirements[2].kind == arp::renderer::RenderFrameQueueKind::UI);
    assert(intent.queueRequirements[2].order == 2u);
    assert(intent.queueRequirements[2].drawItemCount == 1u);
    assert(intent.queueRequirements[2].materialResourceCount == 1u);
    assert(intent.queueRequirements[2].textureResourceCount == 1u);
}

} // namespace

int main()
{
    registry_looks_up_adapter_by_contract_key();
    registry_reports_deterministic_failures();
    scene_runtime_adapter_validates_before_casting_payload_object();
    scene_runtime_adapter_emits_intent_from_valid_payload();
    return 0;
}
