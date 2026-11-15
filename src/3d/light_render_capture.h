#pragma once

#include "3d/scene_3d_render_queue.h"
#include "scene/scene_render_publisher.h"

namespace arp::scene3d {

struct LightRenderCaptureDesc {
    std::uint32_t contractVersion = 0;
    std::size_t maxLights = 0;
    std::uint32_t channel = 0;
};

// A producer contribution. Compose it with other domains before publishing
// a complete state. No queue, component or logical identity reaches GPU code.
class LightRenderCapture final {
public:
    explicit LightRenderCapture(LightRenderCaptureDesc desc) : desc_(desc)
    {
        if (desc.contractVersion != renderer::kLightProxyContractVersion || !desc.maxLights)
            throw core::DiagnosticError("LIGHT-PRESENTATION-DESCRIPTOR");
        bindings_.reserve(desc.maxLights);
        scratch_.reserve(desc.maxLights);
        identities_.reserve(desc.maxLights);
    }

    LightRenderCapture(const LightRenderCapture&) = delete;
    LightRenderCapture& operator=(const LightRenderCapture&) = delete;

    const char* capture(const Scene3DRenderQueue& queue)
    {
        if (owner_ != std::this_thread::get_id())
            return "LIGHT-PRESENTATION-WRONG-THREAD";
        scratch_.clear();
        const auto* diagnostic = prepare(queue);
        if (!diagnostic)
            bindings_.swap(scratch_);
        scratch_.clear();
        return diagnostic;
    }

    core::ArrayView<const scene::SceneRenderBinding> bindings() const
    {
        if (owner_ != std::this_thread::get_id())
            throw core::DiagnosticError("LIGHT-PRESENTATION-WRONG-THREAD");
        return {bindings_.data(), bindings_.size()};
    }

private:
    const char* prepare(const Scene3DRenderQueue& queue)
    {
        if (queue.lights().size() > desc_.maxLights)
            return "LIGHT-PRESENTATION-CAPACITY";
        identities_.clear();
        for (const auto& source : queue.lights()) {
            if (!source.objectId.value())
                return "LIGHT-PRESENTATION-IDENTITY";
            renderer::LightProxy light{
                source.color, source.worldDirection, source.intensity, source.range};
            switch (source.type) {
            case LightType::Directional:
                light.kind = renderer::LightKind::Directional;
                break;
            case LightType::Point:
                light.kind = renderer::LightKind::Point;
                break;
            case LightType::Spot:
                light.kind = renderer::LightKind::Spot;
                break;
            default:
                return "LIGHT-PROXY-KIND";
            }
            light.decay = source.decay;
            light.spotConeAngle = source.spotConeAngle;
            light.spotPenumbra = source.spotPenumbra;
            if (const auto* diagnostic = renderer::validateLightProxy(light))
                return diagnostic;
            identities_.push_back(source.objectId.value());
            scene::SceneRenderBinding binding;
            binding.object = source.objectId;
            binding.channel = desc_.channel;
            binding.boundsSpace = scene::RenderBoundsSpace::Local;
            binding.properties.frustumCull = false;
            binding.properties.castsShadow = source.castShadow;
            binding.payload = light;
            scratch_.push_back(std::move(binding));
        }
        std::sort(identities_.begin(), identities_.end());
        if (std::adjacent_find(identities_.begin(), identities_.end()) != identities_.end())
            return "LIGHT-PRESENTATION-DUPLICATE-IDENTITY";
        return nullptr;
    }

    LightRenderCaptureDesc desc_;
    std::thread::id owner_ = std::this_thread::get_id();
    core::pmr::Vector<scene::SceneRenderBinding> bindings_{&core::defaultCpuMemoryResource()},
        scratch_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<std::uint64_t> identities_{&core::defaultCpuMemoryResource()};
};
} // namespace arp::scene3d
