#pragma once

#include "core/ownership/shared_owner_projection.h"
#include "renderer/particles/particle_draw_plan.h"
#include "renderer/particles/particle_render_resource.h"
#include "rhi/gpu_device.h"

#include <variant>

namespace arp::render_graph {
class FrameGraph;
class PassBuilder;
} // namespace arp::render_graph

namespace arp::renderer {

inline constexpr std::uint32_t kParticleTextureSetIndex = 1u;
inline constexpr std::uint32_t kParticleDepthSetIndex = 2u;

struct MeshParticlePushConstants {
    float viewProjection[16]{};
    std::uint32_t visualFamily = static_cast<std::uint32_t>(ParticleVisualFamily::MeshParticle);
    std::uint32_t pad0 = 0u;
    std::uint32_t pad1 = 0u;
    std::uint32_t pad2 = 0u;
};

struct MeshParticleVertex {
    float worldPosition[3]{};
    float color[4]{};
    float uv[2]{};
};

struct ParticleFramePreparationDesc {
    std::uint32_t contractVersion = 0;
    std::size_t maxProxies = 0, maxParticles = 0, maxDraws = 0;
    std::size_t maxVertexBytes = 0, maxIndexBytes = 0;
    std::size_t maxTextureBytes = 0, maxTextureUploads = 0, maxCpuBytes = 0;
    core::SharedPtr<core::CpuMemoryQuota> quota;
    bool allowPrototypeMesh = false;
    std::size_t maxResidentTextureBindings = 0, maxResidentTextureBytes = 0;

    bool valid() const noexcept
    {
        return contractVersion == 2 && maxProxies && maxParticles && maxDraws
            && maxDraws <= UINT32_MAX / 2 - 1 && maxVertexBytes && maxCpuBytes && quota
            && quota->limitBytes() == maxCpuBytes && maxResidentTextureBindings
            && maxResidentTextureBindings <= UINT32_MAX / 2 - 1;
    }
};

// Opaque immutable rendering input. Native allocation lifetime after recording
// is governed by RHI command/submission custody, never by a CPU frame serial.
class PreparedParticleFrame final {
    friend class ParticleRenderer;

    struct Generation {};

    struct Texture {
        core::SharedPtr<const particles::ParticleTextureImage> source;
        core::UniquePtr<rhi::DescriptorArena> arena;
        core::SharedPtr<rhi::GpuTexture> image;
        core::UniquePtr<rhi::GpuTextureView> view;
        core::UniquePtr<rhi::DescriptorSet> descriptors;
    };

    struct Draw {
        ParticleVisualFamily family = ParticleVisualFamily::Unknown;
        std::variant<ParticlePushConstants, TrailBeamPushConstants, MeshParticlePushConstants> push;
        core::UniquePtr<rhi::GpuBuffer> vertices;
        core::UniquePtr<rhi::GpuBuffer> indices;
        std::uint32_t count = 0;
        std::size_t texture = SIZE_MAX;
    };

    struct Storage {
        core::SharedPtr<const Generation> generation;
        core::UniquePtr<rhi::DescriptorArena> arena;
        core::pmr::Vector<core::SharedPtr<const Texture>> textures{
            &core::defaultCpuMemoryResource()};
        core::pmr::Vector<Draw> draws{&core::defaultCpuMemoryResource()};
        core::SharedPtr<rhi::GpuTexture> depthImage;
        core::UniquePtr<rhi::GpuTextureView> depthView;
        core::UniquePtr<rhi::DescriptorSet> depthSet;
        std::uint64_t revision = 0;
    };

public:
    bool valid() const noexcept { return bool(storage_); }

    std::uint64_t revision() const noexcept { return storage_ ? storage_->revision : 0; }

    void declareSampledReads(
        render_graph::FrameGraph& graph, render_graph::PassBuilder& pass) const;

private:
    core::SharedPtr<const Storage> storage_;
};

} // namespace arp::renderer
