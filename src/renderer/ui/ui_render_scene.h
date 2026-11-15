#pragma once

#include "renderer/ui/ui_scene_draw_input.h"

#include <array>

namespace arp::renderer::ui {

struct UiRenderSceneDesc {
    UiDrawResourceCaptureDesc capture;
    UiSceneDrawInputDesc input;
    std::size_t maxRetainedVersions = 0, maxRetainedBytes = 0;
};

// One final screen-space UI layer. Layout and atlas interpretation stay with
// the caller; this owner stages immutable resource/proxy/input values together.
// Compile a graph retaining preparedInput(), then commit before recording.
class UiRenderScene final {
public:
    explicit UiRenderScene(UiRenderSceneDesc desc)
        : desc_(std::move(desc)),
          resources_({1, desc_.maxRetainedVersions, desc_.maxRetainedBytes, 0}),
          scene_(1, &resources_), batch_(1), packet_(1)
    {
        leases_.reserve(1);
    }

    UiRenderScene(const UiRenderScene&) = delete;
    UiRenderScene& operator=(const UiRenderScene&) = delete;

    const char* prepare(const core::pmr::Vector<UiDrawCommand>& commands)
    try {
        if (!resources_.onOwnerThread())
            return "UI-RENDER-SCENE-WRONG-THREAD";
        discardPrepared();
        if (nextRevision_ == UINT64_MAX)
            return "UI-RENDER-SCENE-REVISION-EXHAUSTED";
        core::SharedPtr<const UiDrawResource> resource;
        if (const auto* diagnostic =
                UiDrawResourceCapture::captureCommands(commands, desc_.capture, resource))
            return diagnostic;
        const auto revision = ++nextRevision_;
        const std::array<RenderResourcePublication, 1> publications{{{{0, 1, revision}, resource}}};
        if (resources_.prepareBatch({publications.data(), publications.size()}, leases_)
            != RenderResourceStatus::Success)
            return fail("UI-RENDER-SCENE-RESOURCE-PREPARE");
        RenderProxy proxy;
        proxy.properties.id = {0, 1};
        proxy.properties.screenSpace = true;
        proxy.payload = UiDrawProxy{leases_.front()};
        batch_.revision = revision;
        batch_.upserts.push_back(std::move(proxy));
        if (scene_.prepare(batch_, RenderResourceValidation::PreparedOrPublished)
            != RenderSceneStatus::Success)
            return fail("UI-RENDER-SCENE-PROXY-PREPARE");
        if (scene_.buildPreparedDrawPacket(packet_) != RenderSceneStatus::Success)
            return fail("UI-RENDER-SCENE-PACKET-PREPARE");
        if (const auto* diagnostic = UiSceneDrawInput::build(packet_,
                resources_,
                desc_.input,
                prepared_,
                RenderResourceValidation::PreparedOrPublished))
            return fail(diagnostic);
        releaseScratch();
        return nullptr;
    } catch (const std::bad_alloc&) {
        return fail("UI-RENDER-SCENE-CPU-BUDGET");
    }

    bool hasPrepared() const noexcept
    {
        return resources_.onOwnerThread() && prepared_.valid() && scene_.hasPrepared()
            && resources_.hasPrepared();
    }

    const UiSceneDrawInput& preparedInput() const noexcept { return prepared_; }

    const UiSceneDrawInput& input() const noexcept { return current_; }

    bool commitPrepared()
    {
        if (!hasPrepared())
            return false;
        // Private registry/scene, same owner: no callbacks or mutations can
        // intervene between these already validated, allocation-free commits.
        if (!resources_.commitPrepared() || !scene_.commitPrepared())
            throw core::DiagnosticError("UI-RENDER-SCENE-COMMIT-INVARIANT");
        current_ = std::move(prepared_);
        return true;
    }

    void discardPrepared() noexcept
    {
        if (!resources_.onOwnerThread())
            return;
        prepared_ = {};
        scene_.discardPrepared();
        resources_.discardPrepared();
        releaseScratch();
    }

private:
    const char* fail(const char* diagnostic) noexcept
    {
        discardPrepared();
        return diagnostic;
    }

    void releaseScratch() noexcept
    {
        leases_.clear();
        batch_.upserts.clear();
        packet_.proxies.clear();
    }

    UiRenderSceneDesc desc_;
    RenderResourceRegistry resources_;
    RenderScene scene_;
    RenderSceneUpdateBatch batch_;
    RenderDrawPacket packet_;
    core::pmr::Vector<RenderResourceLease> leases_{&core::defaultCpuMemoryResource()};
    UiSceneDrawInput current_, prepared_;
    std::uint64_t nextRevision_ = 0;
};

} // namespace arp::renderer::ui
