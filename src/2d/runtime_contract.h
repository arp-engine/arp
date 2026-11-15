#pragma once

#include "core/math/math.h"
#include "renderer/sprites/sprite_view.h"
#include "rhi/gpu_common.h"

#include <cmath>
#include <cstdint>

namespace arp::scene2d {

inline constexpr std::uint32_t kRuntime2DContractVersion = 1;
enum class Execution2D { ValidatorOnly, Native, Equivalent, DiagnosticFailure };

// Availability comes from an installed executable, never the backend name.
struct Executor2DEvidence {
    bool installed = false;
    bool shaderInterfaceValidated = false;
    bool resourceBindingsValidated = false;
    bool nativePayloadAvailable = false;
};

struct Execution2DDecision {
    Execution2D mode = Execution2D::DiagnosticFailure;
    const char* diagnostic = "ARP-2D-EXECUTOR-UNAVAILABLE";

    bool executable() const
    {
        return mode == Execution2D::Native || mode == Execution2D::Equivalent;
    }
};

inline Execution2DDecision lowerExecution2D(rhi::Backend backend, Executor2DEvidence evidence)
{
    switch (backend) {
    case rhi::Backend::Null:
        return {Execution2D::ValidatorOnly, "ARP-2D-NULL-VALIDATOR-ONLY"};
    case rhi::Backend::Vulkan:
    case rhi::Backend::Metal:
    case rhi::Backend::WebGPU:
        if (evidence.installed && evidence.shaderInterfaceValidated
            && evidence.resourceBindingsValidated && evidence.nativePayloadAvailable)
            return {Execution2D::Native, "ARP-2D-NATIVE"};
        return {};
    case rhi::Backend::WebGL:
    default:
        return {Execution2D::DiagnosticFailure, "ARP-2D-BACKEND-UNSUPPORTED"};
    }
}

using Viewport2DMapping = renderer::Viewport2DMapping;

struct SpriteOrder {
    std::int32_t layer = 0, order = 0;
    bool ySort = false;
    float worldY = 0;
    std::uint64_t objectId = 0;
};

// Y sorting is a layer policy, applied consistently to all objects in a layer.
inline bool spriteOrderLess(const SpriteOrder& a, const SpriteOrder& b)
{
    if (a.layer != b.layer)
        return a.layer < b.layer;
    if (a.order != b.order)
        return a.order < b.order;
    if (a.ySort != b.ySort)
        return a.ySort < b.ySort;
    if (a.ySort && a.worldY != b.worldY)
        return a.worldY > b.worldY;
    return a.objectId < b.objectId;
}
} // namespace arp::scene2d
