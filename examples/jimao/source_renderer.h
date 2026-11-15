#pragma once
#include "core/math.h"
#include "native/source_scene.h"
#include "platform/render_system.h"
#include "rhi/gpu_device.h"

namespace arp::jimao {
class SourceRenderer final {
public:
    SourceRenderer(platform::RenderSystem&, native::SourceScene&);
    void prepare();
    void draw();

private:
    struct Pipeline {
        core::UniquePtr<rhi::PipelineLayout> layout;
        core::UniquePtr<rhi::RenderPipeline> object;
    };

    struct Texture {
        core::UniquePtr<rhi::GpuTexture> object;
        core::UniquePtr<rhi::GpuTextureView> view;
        core::UniquePtr<rhi::GpuTexture> mipObject;
        core::UniquePtr<rhi::GpuTextureView> mipView;
        bool repeat = false;
        core::Vec4 sampling;
    };

    struct Material {
        core::UniquePtr<rhi::DescriptorSet> set;
        core::UniquePtr<rhi::DescriptorSet> probeSet;
        core::UniquePtr<rhi::GpuBuffer> uniforms;
        const float* payload = nullptr;
        const float* effectUniforms = nullptr;
        unsigned pipelineIndex = 0;
        bool effect = false;
        bool transparent = false, depthWrite = true, additive = false;
    };

    struct Bucket {
        core::UniquePtr<rhi::GpuBuffer> buffer;
        unsigned sourceIndex = 0, material = 0, capacity = 0;
        bool view = false, planar = false;
        bool castShadow = false, receiveShadow = false;
    };

    struct Constants {
        core::Mat4 viewProjection, lightViewProjection;
        core::Vec4 eyeTime;
        std::array<float, 28> material{};
    };

    struct PostPass {
        Texture* target = nullptr;
        core::UniquePtr<rhi::DescriptorSet> set;
        std::array<core::Vec4, 4> constants{};
        unsigned parity = 2;
    };

    struct MaterialPipeline {
        unsigned key = 0;
        Pipeline pipeline;
    };

    struct Draw {
        const float* vertices = nullptr;
        unsigned count = 0;
        bool dirty = false;
    };

    struct EnvironmentPlan {
        std::array<Texture, 2> targets;
        Texture depth;
        core::pmr::Vector<core::UniquePtr<rhi::GpuBuffer>> geometry;
        std::array<core::UniquePtr<rhi::DescriptorSet>, 2> sets;
    };

    Pipeline pipeline(const char*,
        unsigned,
        unsigned,
        bool,
        bool = false,
        bool = false,
        rhi::TextureFormat = rhi::TextureFormat::Unknown,
        unsigned = 1,
        unsigned = 0xffffffffu);
    Texture texture(unsigned,
        unsigned,
        bool,
        bool,
        bool = false,
        rhi::TextureFormat = rhi::TextureFormat::Unknown);
    core::UniquePtr<rhi::CommandEncoder> encoder(unsigned, std::uint64_t);
    void submit(core::UniquePtr<rhi::CommandEncoder>, bool = true);
    void transition(rhi::CommandEncoder&, rhi::GpuTexture&, rhi::ResourceState);
    core::UniquePtr<rhi::DescriptorSet> binding(const Pipeline&, const Texture&);
    void generate(unsigned);
    void generateMaterialMips(Texture&);
    void upload(Texture&, const void*, unsigned);
    void fullscreen(rhi::CommandEncoder&,
        rhi::GpuTexture&,
        const Pipeline&,
        const void*,
        unsigned,
        const rhi::DescriptorSet* = nullptr);
    void preparePost();
    void prepareEnvironment();
    void prepareInterior();
    void captureInterior(const core::Mat4&, const core::pmr::Vector<Draw>&);
    void prepareReflection();
    void drawReflection(rhi::CommandEncoder&, const core::Mat4&, const core::pmr::Vector<Draw>&);
    void runPost(rhi::CommandEncoder&, rhi::GpuTexture&, const core::Mat4&);
    platform::RenderSystem& system_;
    native::SourceScene& source_;
    rhi::GpuDevice& device_;
    Pipeline generator_, postLinear_, postSrgb_, sky_, shadow_, depthCopy_;
    Texture opaqueDepthBits_;
    core::UniquePtr<rhi::DescriptorSet> depthCopySet_;
    Pipeline postHdr_, postPresent_;
    Pipeline environmentPipeline_;
    Pipeline environmentDepthPipeline_;
    EnvironmentPlan interior_;
    Pipeline reflectionPipeline_;
    Pipeline materialMipLinear_, materialMipSrgb_;
    Texture reflectionAtlas_, reflectionDepth_;
    core::pmr::Vector<Texture> reflectionMips_;
    core::pmr::Vector<core::UniquePtr<rhi::DescriptorSet>> reflectionSets_;
    core::UniquePtr<rhi::GpuBuffer> reflectionUniforms_;
    std::array<Texture, 2> environments_;
    core::pmr::Vector<core::UniquePtr<rhi::GpuBuffer>> environmentGeometry_;
    core::UniquePtr<rhi::GpuBuffer> lightingUniforms_;
    Texture hdr_, scene_, motion_, ldr_, depthHalf_, aoA_, aoB_, volA_, volB_, streakA_, streakB_,
        dirt_;
    std::array<Texture, 6> down_;
    std::array<Texture, 5> up_;
    std::array<Texture, 2> adapt_;
    core::UniquePtr<rhi::GpuBuffer> postUniforms_;
    core::pmr::Vector<PostPass> postPasses_;
    Texture depth_, shadowColor_, shadowDepth_;
    core::UniquePtr<rhi::GpuSampler> sampler_;
    core::UniquePtr<rhi::GpuSampler> postSampler_;
    core::UniquePtr<rhi::DescriptorArena> arena_;
    core::UniquePtr<rhi::DescriptorSet> skySet_;
    core::UniquePtr<rhi::GpuBuffer> corners_;
    core::pmr::Vector<Texture> textures_;
    core::pmr::Vector<Material> materials_;
    core::pmr::Vector<MaterialPipeline> materialPipelines_;
    core::pmr::Vector<Bucket> buckets_;
    core::UniquePtr<rhi::CommandEncoder> pendingEncoder_;
    core::UniquePtr<rhi::CommandBuffer> pending_;
    core::SharedPtr<const rhi::GpuCompletion> completion_;
    std::uint64_t retainedBytes_ = 0;
    const float *camera_ = nullptr, *post_ = nullptr, *shadowCamera_ = nullptr,
                *lighting_ = nullptr, *reflection_ = nullptr;
    unsigned frame_ = 0;
    unsigned shadowSize_ = 0;
};
} // namespace arp::jimao
