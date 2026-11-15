#pragma once

#include "renderer/scene/render_scene.h"
#include "renderer/world/render_exchange.h"
#include "renderer/world/render_world_object_id.h"

namespace arp::renderer {

enum class RenderPositionMode { Snap, Interpolate };

// Complete presentation facts. Render identities are assigned by the display
// owner. No game identity, hierarchy, component, or callable crosses here.
struct RenderProxyState {
    RenderWorldObjectId id;
    renderer::ProxyProperties properties;
    renderer::RenderProxyPayload payload;
    // Only translation is interpolated. Other properties become authoritative
    // at commit. Change motionEpoch for teleports or another discontinuity.
    RenderPositionMode positionMode = RenderPositionMode::Snap;
    std::uint64_t motionEpoch = 0;
};

struct RenderState {
    RenderStamp stamp;
    renderer::RenderEnvironment environment;
    core::pmr::Vector<RenderProxyState> objects{&core::defaultCpuMemoryResource()};

    RenderState() = default;

    RenderState(const RenderState& other) : RenderState() { *this = other; }

    RenderState& operator=(const RenderState&) = default;
    RenderState(RenderState&&) noexcept = default;
    RenderState& operator=(RenderState&&) noexcept = default;
};

enum class RenderLifecycleKind { Created, Removed, Updated };

// Creation retains the complete birth context even if a newer state already
// removed or reused this slot. A skipped latest state cannot erase lifecycle.
struct RenderLifecycleEvent {
    RenderLifecycleKind kind = RenderLifecycleKind::Created;
    RenderProxyState object;
};

struct RenderEvents {
    std::uint64_t epoch = 0, firstSequence = 0, lastSequence = 0, tick = 0;
    double simulationTime = 0;
    core::pmr::Vector<RenderLifecycleEvent> records{&core::defaultCpuMemoryResource()};

    RenderEvents() = default;

    RenderEvents(const RenderEvents& other) : RenderEvents() { *this = other; }

    RenderEvents& operator=(const RenderEvents&) = default;
    RenderEvents(RenderEvents&&) noexcept = default;
    RenderEvents& operator=(RenderEvents&&) noexcept = default;
};

using SceneRenderExchange = RenderExchange<RenderState, RenderEvents>;

} // namespace arp::renderer
