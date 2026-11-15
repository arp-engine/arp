#pragma once
#include "game.h"
#include "platform/render_system.h"
#include "rhi/gpu_device.h"

namespace arp::jimao {
class Renderer final {
public:
    explicit Renderer(platform::RenderSystem&, const Level&);
    void draw(const Game&);
    core::Vec3 marker(core::Vec3) const;
    unsigned frames = 0;

private:
    struct Vertex {
        core::Vec3 position, normal;
        core::Vec4 color;
    };

    struct Constants {
        core::Mat4 viewProjection;
        core::Mat4 lightViewProjection;
        core::Vec4 eyeTime;
        core::Vec4 settings;
    };

    void box(core::pmr::Vector<Vertex>&, core::Vec3, core::Vec3, core::Vec4, float yaw = 0);
    void scenery(const Level&);
    void shape(core::pmr::Vector<Vertex>&,
        const core::pmr::Vector<Vertex>&,
        core::Vec3,
        core::Vec3,
        core::Vec4,
        core::Quat = {});
    void rod(core::pmr::Vector<Vertex>&, core::Vec3, core::Vec3, float, core::Vec4);
    void sphere(core::pmr::Vector<Vertex>&, core::Vec3, core::Vec3, core::Vec4);
    void shadow(rhi::CommandEncoder&, const core::Mat4&);
    void actors(const Game&);
    void weapon(const Game&);
    core::UniquePtr<rhi::RenderPipeline> pipeline(const char*, unsigned, bool, bool = false);
    void pass(rhi::CommandEncoder&,
        rhi::GpuTexture&,
        bool,
        const rhi::RenderPipeline&,
        const rhi::GpuBuffer&,
        unsigned,
        const void*,
        unsigned);
    platform::RenderSystem& system_;
    rhi::GpuDevice& device_;
    core::UniquePtr<rhi::PipelineLayout> worldLayout_, skyLayout_, shadowLayout_;
    core::UniquePtr<rhi::RenderPipeline> world_, sky_, shadow_;
    core::UniquePtr<rhi::GpuTexture> depth_, shadowColor_, shadowDepth_;
    core::UniquePtr<rhi::GpuTextureView> shadowView_;
    core::UniquePtr<rhi::GpuSampler> shadowSampler_;
    core::UniquePtr<rhi::DescriptorArena> shadowArena_;
    core::UniquePtr<rhi::DescriptorSet> shadowSet_;
    core::UniquePtr<rhi::GpuBuffer> staticBuffer_, dynamicBuffer_, weaponBuffer_, skyBuffer_;
    core::UniquePtr<rhi::CommandEncoder> encoder_;
    core::UniquePtr<rhi::CommandBuffer> command_;
    std::shared_ptr<const rhi::GpuCompletion> completion_;
    core::pmr::Vector<Vertex> static_, dynamic_, weapon_, cylinder_, sphere_;
    std::array<Vertex, 36> cube_{};
    core::Mat4 viewProjection_{};
    static constexpr unsigned maxStaticVertices = 400000, maxDynamicVertices = 120000,
                              maxWeaponVertices = 24000, shadowSize = 1024;
};
} // namespace arp::jimao
