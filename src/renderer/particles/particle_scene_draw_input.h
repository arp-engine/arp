#pragma once

#include "renderer/particles/particle_render_resource.h"
#include "renderer/scene/render_scene.h"
#include "renderer/scene/scene_constants.h"

namespace arp::renderer::particles {

struct ParticleSceneDrawBlock {
    RenderObjectId id;
    std::uint64_t sortKey = 0;
    core::SharedPtr<const ParticleDrawResource> particles;
    core::SharedPtr<const ParticleMaterialResource> material;
};

struct ParticleSceneDrawInputDesc {
    std::uint32_t contractVersion = 0;
    std::size_t maxProxies = 0, maxParticles = 0, maxCpuBytes = 0;
    core::SharedPtr<core::CpuMemoryQuota> quota;
};

class ParticleSceneDrawInput final {
    struct Storage {
        core::pmr::Vector<ParticleSceneDrawBlock> blocks{&core::defaultCpuMemoryResource()};
        std::size_t particleCount = 0;
        SceneConstants scene;
        std::uint64_t revision = 0;
    };

public:
    bool valid() const noexcept { return bool(storage_); }

    std::uint64_t revision() const noexcept { return storage_ ? storage_->revision : 0; }

    core::ArrayView<ParticleSceneDrawBlock> blocks() const noexcept
    {
        return storage_ ? core::ArrayView<ParticleSceneDrawBlock>(storage_->blocks)
                        : core::ArrayView<ParticleSceneDrawBlock>();
    }

    const SceneConstants& scene() const { return storage_->scene; }

    std::size_t particleCount() const noexcept { return storage_ ? storage_->particleCount : 0; }

    static const char* build(const RenderDrawPacket& packet,
        const RenderResourceRegistry& resources,
        const SceneConstants& scene,
        const ParticleSceneDrawInputDesc& desc,
        ParticleSceneDrawInput& output,
        RenderResourceValidation validation = RenderResourceValidation::Published)
    try {
        if (!resources.onOwnerThread())
            return "PARTICLE-SCENE-DRAW-WRONG-THREAD";
        if (desc.contractVersion != 1)
            return "PARTICLE-SCENE-DRAW-VERSION";
        if (!desc.maxProxies || !desc.maxParticles || !desc.maxCpuBytes || !desc.quota
            || desc.quota->limitBytes() != desc.maxCpuBytes)
            return "PARTICLE-SCENE-DRAW-BUDGET";
        for (auto value : scene.viewProjection)
            if (!std::isfinite(value))
                return "PARTICLE-SCENE-DRAW-VIEW";
        for (auto value : scene.cameraPosition)
            if (!std::isfinite(value))
                return "PARTICLE-SCENE-DRAW-VIEW";
        std::size_t count = 0, particles = 0;
        for (const auto& proxy : packet.proxies) {
            const auto* p = std::get_if<ParticleProxy>(&proxy.payload);
            if (!p)
                continue;
            if (++count > desc.maxProxies)
                return "PARTICLE-SCENE-DRAW-CAPACITY";
            if (!proxy.properties.id.valid() || proxy.properties.screenSpace)
                return "PARTICLE-SCENE-DRAW-PROXY";
            if (!finalParticleTransform(
                    proxy.properties.worldTransform, proxy.properties.screenSpace))
                return "PARTICLE-SCENE-DRAW-TRANSFORM";
            if (!resources.validates(p->particles, RenderResourceKind::Particles, validation)
                || !validParticleMaterial(p->material, resources, validation))
                return "PARTICLE-SCENE-DRAW-RESOURCE";
            const auto* values = dynamic_cast<const ParticleDrawResource*>(p->particles.data.get());
            if (!values)
                return "PARTICLE-SCENE-DRAW-RESOURCE";
            if (values->values().size() > desc.maxParticles - particles)
                return "PARTICLE-SCENE-DRAW-PARTICLE-CAPACITY";
            particles += values->values().size();
            const auto* material =
                static_cast<const ParticleMaterialResource*>(p->material.data.get());
            if (particleTextureRequired(*values) && !material->texture())
                return "PARTICLE-SCENE-DRAW-TEXTURE-REQUIRED";
        }
        if (sizeof(Storage) > desc.maxCpuBytes
            || count > (desc.maxCpuBytes - sizeof(Storage)) / sizeof(ParticleSceneDrawBlock))
            return "PARTICLE-SCENE-DRAW-BUDGET";
        core::CpuMemoryQuotaScope scope(desc.quota);
        auto next = core::makeShared<Storage>();
        next->blocks.reserve(count);
        next->scene = scene;
        next->revision = packet.revision;
        for (const auto& proxy : packet.proxies) {
            const auto* p = std::get_if<ParticleProxy>(&proxy.payload);
            if (!p)
                continue;
            next->blocks.push_back({proxy.properties.id,
                proxy.properties.sortKey,
                std::dynamic_pointer_cast<const ParticleDrawResource>(p->particles.data),
                std::dynamic_pointer_cast<const ParticleMaterialResource>(p->material.data)});
        }
        std::sort(next->blocks.begin(), next->blocks.end(), [](const auto& a, const auto& b) {
            return a.id.slot < b.id.slot;
        });
        for (std::size_t i = 1; i < next->blocks.size(); ++i)
            if (next->blocks[i - 1].id.slot == next->blocks[i].id.slot)
                return "PARTICLE-SCENE-DRAW-DUPLICATE";
        std::sort(next->blocks.begin(), next->blocks.end(), [](const auto& a, const auto& b) {
            return a.sortKey != b.sortKey ? a.sortKey < b.sortKey : a.id.slot < b.id.slot;
        });
        next->particleCount = particles;
        output.storage_ = std::move(next);
        return nullptr;
    } catch (const std::bad_alloc&) {
        return "PARTICLE-SCENE-DRAW-CPU-BUDGET";
    }

private:
    core::SharedPtr<const Storage> storage_;
};

} // namespace arp::renderer::particles
