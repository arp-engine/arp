#pragma once

#include "2d/sprite_render_publisher.h"
#include "renderer/sprites/sprite_scene_packet.h"
#include "renderer/world/proxy_render_runtime.h"
#include "renderer/world/render_world.h"

namespace arp::survivors {

// Example-owned scheduling adapter. Producer projection and display consumption
// run in separate phases on this sample's existing single owner. The GPU sees
// only packet(), never the GameRun, authoring scene or resource manager.
// Recreate the session with a new epoch when GameRun replaces its scene: object
// IDs and simulation ticks may restart in that new logical world.
class SpriteRenderSession final {
public:
    SpriteRenderSession(
        std::uint64_t epoch, std::uint32_t maxSprites, renderer::SpriteAtlasLease atlas)
        : resources_({1, 1, atlas ? atlas->ownedBytes() : 0}), exchange_(1),
          publisher_({epoch, maxSprites, 1}, exchange_),
          runtime_(
              {maxSprites, std::size_t(maxSprites) * 2, std::size_t(maxSprites) * 2}, &resources_),
          world_({epoch, 1, 1}, exchange_, runtime_), proxies_(maxSprites), packet_(maxSprites),
          packets_(maxSprites)
    {
        const auto result = resources_.publish({0, 1, 1}, std::move(atlas));
        if (result.status != renderer::RenderResourceStatus::Success)
            throw core::DiagnosticError("ARP-SURVIVORS-PRESENTATION-ATLAS");
        texture_ = result.lease;
    }

    bool publishState(
        const scene2d::SpriteDrawPlan& plan, std::uint64_t simulationTick, double simulationTime)
    {
        return publisher_.publishState(plan, {&texture_, 1}, simulationTick, simulationTime);
    }

    const char* update(double displayDelta)
    {
        const auto status = world_.update(displayDelta);
        if (status != renderer::RenderWorldUpdateStatus::Committed
            && status != renderer::RenderWorldUpdateStatus::NoNewState)
            return "ARP-SURVIVORS-PRESENTATION-COMMIT";
        // Sprite lifecycle has no extra action player. Reliable creation/removal
        // is fully consumed by the persistent proxy transaction above.
        runtime_.acknowledgeLifecycleEvents(runtime_.lifecycleEvents().size());
        renderer::RenderView view;
        view.cull = false;
        if (runtime_.renderScene().buildDrawPacket(view, proxies_)
            != renderer::RenderSceneStatus::Success)
            return "ARP-SURVIVORS-PRESENTATION-PACKET";
        return packets_.buildDrawPacket(proxies_, packet_);
    }

    const renderer::SpriteDrawPacket& packet() const { return packet_; }

    const renderer::RenderStamp& committed() const { return world_.committed(); }

    std::uint64_t producerWaitCount() const { return exchange_.backpressureWaitCount(); }

private:
    renderer::RenderResourceRegistry resources_;
    renderer::SceneRenderExchange exchange_;
    scene2d::SpriteRenderPublisher publisher_;
    renderer::ProxyRenderRuntime runtime_;
    renderer::
        RenderWorld<renderer::RenderState, renderer::RenderEvents, renderer::ProxyRenderRuntime>
            world_;
    renderer::RenderDrawPacket proxies_;
    renderer::SpriteDrawPacket packet_;
    renderer::SpriteScenePacketBuilder packets_;
    renderer::RenderResourceLease texture_;
};

} // namespace arp::survivors
