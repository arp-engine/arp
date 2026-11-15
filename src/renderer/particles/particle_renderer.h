#pragma once

#include "assets/asset_pipeline.h"
#include "core/memory/cpu_allocator.h"
#include "renderer/materials/texture_upload.h"
#include "renderer/particles/particle_scene_draw_input.h"
#include "renderer/particles/prepared_particle_frame.h"
#include "renderer/raster_viewport.h"
#include "renderer/render_graph/render_graph.h"
#include "renderer/renderer_common.h"

#include <cmath>
#include <limits>
#include <memory>
#include <thread>

namespace arp::renderer {

namespace detail {

inline rhi::PipelineLayoutDesc particlePipelineLayoutDesc(const bool includeDepthSet = true,
    const std::uint32_t pushConstantBytes = sizeof(ParticlePushConstants))
{
    rhi::PipelineLayoutDesc desc;
    auto depthTexture = rhi::DescriptorBindingDesc{
        0, rhi::DescriptorType::SampledTexture, rhi::ShaderStage::Fragment};
    depthTexture.depthTexture = true;
    auto depthSampler =
        rhi::DescriptorBindingDesc{1, rhi::DescriptorType::Sampler, rhi::ShaderStage::Fragment};
    // WebGPU depth textures may only be sampled through a non-filtering
    // sampler. The particle shader uses explicit LOD for soft-particle depth.
    depthSampler.sampledTextureFilterable = false;
    desc.descriptorLayouts.push_back({
        "ParticleTextureSet",
        {
            {0, rhi::DescriptorType::SampledTexture, rhi::ShaderStage::Fragment},
            {1, rhi::DescriptorType::Sampler, rhi::ShaderStage::Fragment},
        },
    });
    if (includeDepthSet) {
        desc.descriptorLayouts.push_back({
            "ParticleDepthSet",
            {
                depthTexture,
                depthSampler,
            },
        });
    }
    desc.descriptorSets.push_back({kParticleTextureSetIndex, "ParticleTextureSet"});
    if (includeDepthSet) {
        desc.descriptorSets.push_back({kParticleDepthSetIndex, "ParticleDepthSet"});
    }
    desc.pushConstantRanges.push_back({
        rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment,
        0,
        pushConstantBytes,
    });
    return desc;
}

inline rhi::PipelineLayoutDesc meshParticlePipelineLayoutDesc()
{
    rhi::PipelineLayoutDesc desc;
    desc.pushConstantRanges.push_back({
        rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment,
        0,
        sizeof(MeshParticlePushConstants),
    });
    return desc;
}

inline void enableParticleAlphaBlend(rhi::RenderPipelineDesc& desc)
{
    if (desc.colorTargets.empty()) {
        desc.colorTargets.push_back({
            desc.colorFormat,
            false,
            {},
            {},
            rhi::ColorWriteMask::All,
            false,
        });
    }
    auto& target = desc.colorTargets[0];
    target.blendEnabled = true;
    target.colorBlend = {
        rhi::BlendFactor::One,
        rhi::BlendFactor::OneMinusSrcAlpha,
        rhi::BlendOp::Add,
    };
    target.alphaBlend = {
        rhi::BlendFactor::One,
        rhi::BlendFactor::OneMinusSrcAlpha,
        rhi::BlendOp::Add,
    };
}

inline void enableParticleAdditiveBlend(rhi::RenderPipelineDesc& desc)
{
    if (desc.colorTargets.empty()) {
        desc.colorTargets.push_back({
            desc.colorFormat,
            false,
            {},
            {},
            rhi::ColorWriteMask::All,
            false,
        });
    }
    auto& target = desc.colorTargets[0];
    target.blendEnabled = true;
    target.colorBlend = {
        rhi::BlendFactor::SrcAlpha,
        rhi::BlendFactor::One,
        rhi::BlendOp::Add,
    };
    target.alphaBlend = {
        rhi::BlendFactor::SrcAlpha,
        rhi::BlendFactor::One,
        rhi::BlendOp::Add,
    };
}

inline void applyParticlePipelineDefaults(rhi::RenderPipelineDesc& desc)
{
    desc.topology = rhi::PrimitiveTopology::TriangleList;
    desc.cullMode = rhi::CullMode::None;
    desc.frontFace = rhi::FrontFace::CounterClockwise;
    desc.depthStencil.depthTestEnabled = false;
    desc.depthStencil.depthWriteEnabled = false;
}

// The particle depth binding is required even when the caller does not supply
// a scene depth texture.  A newly allocated depth image is Undefined on native
// backends, so publish a real far-depth value through the normal RHI render
// pass path before exposing it as a sampled texture.
inline RendererResult initializeParticleDepthFallback(
    rhi::GpuDevice& device, rhi::GpuTexture& texture)
{
    rhi::CommandEncoderDesc recording{texture.desc().label + "Clear"};
    recording.maxVertexBufferSlots = 0u;
    // Two transitions and the clearing render pass's begin/end.
    recording.maxRecordedCommandCount = 2u + 2u;
    if (device.capabilities().explicitFeatures.ordinaryResourceOwnerReservation)
        recording.maxResourceOwners = 1u; // The depth target, also sampled after the clear.
    recording.maxDescriptorStorageBytes = 0u;
    auto objectCreation0 = device.createCommandEncoder(recording);
    if (!objectCreation0)
        return RendererResult{false, objectCreation0.status().diagnosticId()};
    auto encoder = std::move(objectCreation0).takeValue();

    rhi::TextureSubresourceRange range;
    range.aspect = rhi::TextureAspect::Depth;
    const auto toDepth = encoder->transition(
        texture, range, rhi::ResourceState::Undefined, rhi::ResourceState::DepthAttachment);
    if (!toDepth.ok()) {
        return RendererResult{false,
            arp::core::pmr::String(
                toDepth.status().diagnosticIdView(), &arp::core::defaultCpuMemoryResource())};
    }

    rhi::RenderPassDesc passDesc;
    passDesc.label = texture.desc().label + "Clear";
    passDesc.hasDepthStencilAttachment = true;
    passDesc.depthStencilAttachment = rhi::RenderPassDepthStencilAttachmentDesc{
        texture.desc().label,
        texture.id(),
        texture.desc().format,
        rhi::LoadOp::Clear,
        rhi::StoreOp::Store,
        rhi::LoadOp::DontCare,
        rhi::StoreOp::DontCare,
    };
    auto pass = encoder->beginRenderPass(passDesc);
    if (!pass) {
        return RendererResult{false,
            arp::core::pmr::String(
                pass.status().diagnosticIdView(), &arp::core::defaultCpuMemoryResource())};
    }
    const auto passEnded = pass.value()->end();
    if (!passEnded.ok()) {
        return RendererResult{false,
            arp::core::pmr::String(
                passEnded.status().diagnosticIdView(), &arp::core::defaultCpuMemoryResource())};
    }

    const auto toShader = encoder->transition(
        texture, range, rhi::ResourceState::DepthAttachment, rhi::ResourceState::ShaderRead);
    if (!toShader.ok()) {
        return RendererResult{false,
            arp::core::pmr::String(
                toShader.status().diagnosticIdView(), &arp::core::defaultCpuMemoryResource())};
    }
    return submitEncodedFrame(device, std::move(encoder));
}

} // namespace detail

class ParticleRenderer final {
public:
    explicit ParticleRenderer(rhi::GpuDevice& device) : device_(device) {}

    RendererResult create(const ParticleRendererDesc& desc)
    {
        if (std::this_thread::get_id() != ownerThread_)
            return {false, "PARTICLE-PREPARE-WRONG-THREAD"};
        reset();
        const auto initialize = [&]() -> RendererResult {
            generation_ = core::makeShared<PreparedParticleFrame::Generation>();
            colorFormat_ = desc.colorFormat;
            maxParticles_ = desc.maxParticles;

            const auto validated =
                detail::validateRendererCreateDesc(desc.shaderPath, desc.colorFormat, desc.extent);
            if (!validated.success) {
                return validated;
            }
            if (desc.maxParticles == 0) {
                return RendererResult{false, "particle budget is empty"};
            }
            if (desc.maxParticles > std::numeric_limits<std::uint32_t>::max() / 6u) {
                return RendererResult{false, "particle budget exceeds renderer capacity"};
            }

            auto layoutDesc = detail::particlePipelineLayoutDesc();
            auto objectCreation1 = device_.createPipelineLayout(layoutDesc);
            if (!objectCreation1)
                return RendererResult{false, objectCreation1.status().diagnosticId()};
            pipelineLayout_ = std::move(objectCreation1).takeValue();

            shaderPackage_ = detail::makeGraphicsShaderPackage(
                "ParticleRhi", desc.shaderPath, sizeof(ParticlePushConstants));
            const auto reflectionHydration =
                detail::validateGeneratedReflectionHydration(shaderPackage_);
            if (!reflectionHydration.success) {
                return reflectionHydration;
            }
            for (const auto& binding : layoutDesc.descriptorLayouts[0].bindings) {
                shaderPackage_.reflection.descriptorBindings.push_back(
                    rhi::makeShaderReflectionBinding(kParticleTextureSetIndex, binding));
            }
            if (layoutDesc.descriptorLayouts.size() > 1u) {
                for (const auto& binding : layoutDesc.descriptorLayouts[1].bindings) {
                    shaderPackage_.reflection.descriptorBindings.push_back(
                        rhi::makeShaderReflectionBinding(kParticleDepthSetIndex, binding));
                }
            }
            const auto shaderValidation = rhi::validateShaderPackage(shaderPackage_);
            if (!shaderValidation.success) {
                return RendererResult{false, shaderValidation.diagnostics};
            }

            // Both families consume the same shader and vertex ABI. Only the
            // authored blend equation differs; publish each pipeline on success.
            for (const bool additive : {false, true}) {
                auto pipelineDesc = detail::makeRenderPipelineDesc(
                    additive ? "ParticleRhiPipelineAdditive" : "ParticleRhiPipeline",
                    *pipelineLayout_,
                    shaderPackage_,
                    desc.colorFormat,
                    desc.extent);
                detail::applyParticlePipelineDefaults(pipelineDesc);
                if (additive)
                    detail::enableParticleAdditiveBlend(pipelineDesc);
                else
                    detail::enableParticleAlphaBlend(pipelineDesc);
                rhi::VertexBufferLayoutDesc vertexLayout;
                vertexLayout.slot = 0;
                vertexLayout.strideBytes = sizeof(ParticleVertex);
                vertexLayout.inputRate = rhi::VertexInputRate::Vertex;
                vertexLayout.attributes.push_back(
                    {0, offsetof(ParticleVertex, worldPosition), rhi::VertexFormat::Float32x3});
                vertexLayout.attributes.push_back(
                    {1, offsetof(ParticleVertex, corner), rhi::VertexFormat::Float32x2});
                vertexLayout.attributes.push_back(
                    {2, offsetof(ParticleVertex, color), rhi::VertexFormat::Float32x4});
                vertexLayout.attributes.push_back(
                    {3, offsetof(ParticleVertex, size), rhi::VertexFormat::Float32x4});
                pipelineDesc.vertexBuffers.push_back(std::move(vertexLayout));
                useDynamicRasterViewport(pipelineDesc);
                auto created = device_.createRenderPipeline(pipelineDesc);
                if (!created)
                    return RendererResult{false, created.status().diagnosticId()};
                (additive ? pipelineAdditive_ : pipelineAlpha_) = std::move(created).takeValue();
            }

            auto samplerCreation = device_.createSampler({
                "ParticleLinearClamp",
                rhi::SamplerFilter::Linear,
                rhi::SamplerFilter::Linear,
                rhi::SamplerAddressMode::ClampToEdge,
                rhi::SamplerAddressMode::ClampToEdge,
                rhi::SamplerAddressMode::ClampToEdge,
            });
            if (!samplerCreation)
                return {false, samplerCreation.status().diagnosticId()};
            sampler_ = std::move(samplerCreation).takeValue();
            auto depthSamplerCreation = device_.createSampler({
                "ParticleDepthNearestClamp",
                rhi::SamplerFilter::Nearest,
                rhi::SamplerFilter::Nearest,
                rhi::SamplerAddressMode::ClampToEdge,
                rhi::SamplerAddressMode::ClampToEdge,
                rhi::SamplerAddressMode::ClampToEdge,
                rhi::CompareOp::Never,
                rhi::SamplerMipFilter::Nearest,
            });
            if (!depthSamplerCreation)
                return {false, depthSamplerCreation.status().diagnosticId()};
            depthSampler_ = std::move(depthSamplerCreation).takeValue();
            auto textureCreation0 = device_.createTexture({
                "ParticleFallbackWhiteTexture",
                {1u, 1u, 1u},
                rhi::TextureFormat::Rgba8Unorm,
                rhi::TextureUsage::Sampled | rhi::TextureUsage::CopyDst,
                rhi::MemoryUsage::GpuOnly,
                rhi::ResourceState::Undefined,
            });
            if (!textureCreation0)
                return RendererResult{false, textureCreation0.status().diagnosticId()};
            fallbackTexture_ = std::move(textureCreation0).takeValue();
            static constexpr std::array<std::uint8_t, rhi::kTextureUploadRowPitchAlignment>
                kFallbackWhitePixels = [] {
                    std::array<std::uint8_t, rhi::kTextureUploadRowPitchAlignment> pixels{};
                    pixels[0] = 255u;
                    pixels[1] = 255u;
                    pixels[2] = 255u;
                    pixels[3] = 255u;
                    return pixels;
                }();
            const auto fallbackUploaded = uploadTextureRgba8(device_,
                *fallbackTexture_,
                kFallbackWhitePixels.data(),
                1u,
                1u,
                rhi::kTextureUploadRowPitchAlignment,
                1u);
            if (!fallbackUploaded.success) {
                return fallbackUploaded;
            }
            auto textureCreation1 = device_.createTexture({
                "ParticleDepthFallbackTexture",
                {1u, 1u, 1u},
                rhi::TextureFormat::D32Float,
                rhi::TextureUsage::RenderAttachment | rhi::TextureUsage::Sampled,
                rhi::MemoryUsage::GpuOnly,
                rhi::ResourceState::Undefined,
            });
            if (!textureCreation1)
                return RendererResult{false, textureCreation1.status().diagnosticId()};
            depthFallbackTexture_ = std::move(textureCreation1).takeValue();
            const auto depthFallbackInitialized =
                detail::initializeParticleDepthFallback(device_, *depthFallbackTexture_);
            if (!depthFallbackInitialized.success) {
                return depthFallbackInitialized;
            }
            // Trail/Beam shader package and pipeline
            {
                auto layoutDesc =
                    detail::particlePipelineLayoutDesc(false, sizeof(TrailBeamPushConstants));
                auto objectCreation5 = device_.createPipelineLayout(layoutDesc);
                if (!objectCreation5)
                    return RendererResult{false, objectCreation5.status().diagnosticId()};
                pipelineLayoutTrailBeam_ = std::move(objectCreation5).takeValue();

                const auto& tbPath = desc.trailBeamShaderPath;
                if (tbPath.empty())
                    return RendererResult{false, "PARTICLE-TRAIL-SHADER-PATH-REQUIRED"};
                shaderPackageTrailBeam_ = detail::makeGraphicsShaderPackage(
                    "TrailBeamRhi", tbPath, sizeof(TrailBeamPushConstants));
                const auto trailReflectionHydration =
                    detail::validateGeneratedReflectionHydration(shaderPackageTrailBeam_);
                if (!trailReflectionHydration.success) {
                    return trailReflectionHydration;
                }
                shaderPackageTrailBeam_.reflection.descriptorBindings.push_back({
                    kParticleTextureSetIndex,
                    0,
                    rhi::DescriptorType::SampledTexture,
                    rhi::ShaderStage::Fragment,
                });
                shaderPackageTrailBeam_.reflection.descriptorBindings.push_back({
                    kParticleTextureSetIndex,
                    1,
                    rhi::DescriptorType::Sampler,
                    rhi::ShaderStage::Fragment,
                });
                const auto shaderValidation = rhi::validateShaderPackage(shaderPackageTrailBeam_);
                if (!shaderValidation.success) {
                    return RendererResult{false, shaderValidation.diagnostics};
                }

                auto pipelineDesc = detail::makeRenderPipelineDesc("TrailBeamPipeline",
                    *pipelineLayoutTrailBeam_,
                    shaderPackageTrailBeam_,
                    desc.colorFormat,
                    desc.extent);
                detail::applyParticlePipelineDefaults(pipelineDesc);
                detail::enableParticleAlphaBlend(pipelineDesc);
                rhi::VertexBufferLayoutDesc trailBeamVertexLayout;
                trailBeamVertexLayout.slot = 0;
                trailBeamVertexLayout.strideBytes = sizeof(TrailBeamVertex);
                trailBeamVertexLayout.inputRate = rhi::VertexInputRate::Vertex;
                trailBeamVertexLayout.attributes.push_back(
                    {0, offsetof(TrailBeamVertex, worldPosition), rhi::VertexFormat::Float32x3});
                trailBeamVertexLayout.attributes.push_back(
                    {1, offsetof(TrailBeamVertex, corner), rhi::VertexFormat::Float32x2});
                trailBeamVertexLayout.attributes.push_back(
                    {2, offsetof(TrailBeamVertex, size), rhi::VertexFormat::Float32x1});
                trailBeamVertexLayout.attributes.push_back(
                    {3, offsetof(TrailBeamVertex, trailIndex), rhi::VertexFormat::Float32x1});
                trailBeamVertexLayout.attributes.push_back(
                    {4, offsetof(TrailBeamVertex, normalizedAge), rhi::VertexFormat::Float32x1});
                trailBeamVertexLayout.attributes.push_back(
                    {5, offsetof(TrailBeamVertex, color), rhi::VertexFormat::Float32x4});
                pipelineDesc.vertexBuffers.push_back(trailBeamVertexLayout);
                useDynamicRasterViewport(pipelineDesc);
                auto objectCreation6 = device_.createRenderPipeline(pipelineDesc);
                if (!objectCreation6)
                    return RendererResult{false, objectCreation6.status().diagnosticId()};
                pipelineTrailBeam_ = std::move(objectCreation6).takeValue();
            }

            // Mesh particles retain their existing explicit Prototype readiness.
            {
                const auto initializeMesh = [&]() -> RendererResult {
                    auto layout =
                        device_.createPipelineLayout(detail::meshParticlePipelineLayoutDesc());
                    if (!layout)
                        return {false, layout.status().diagnosticId()};
                    pipelineLayoutMeshParticle_ = std::move(layout).takeValue();
                    const auto& meshShaderPath = desc.meshParticleShaderPath;
                    if (meshShaderPath.empty())
                        return RendererResult{false, "PARTICLE-MESH-SHADER-PATH-REQUIRED"};
                    shaderPackageMeshParticle_ = detail::makeGraphicsShaderPackage(
                        "MeshParticleRhi", meshShaderPath, sizeof(MeshParticlePushConstants));
                    const auto hydrated =
                        detail::validateGeneratedReflectionHydration(shaderPackageMeshParticle_);
                    if (!hydrated.success)
                        return hydrated;
                    const auto shaderValidation =
                        rhi::validateShaderPackage(shaderPackageMeshParticle_);
                    if (!shaderValidation.success)
                        return {false, shaderValidation.diagnostics};
                    auto pipelineDesc = detail::makeRenderPipelineDesc("MeshParticlePipeline",
                        *pipelineLayoutMeshParticle_,
                        shaderPackageMeshParticle_,
                        desc.colorFormat,
                        desc.extent);
                    detail::applyParticlePipelineDefaults(pipelineDesc);
                    detail::enableParticleAlphaBlend(pipelineDesc);
                    rhi::VertexBufferLayoutDesc meshParticleVertexLayout;
                    meshParticleVertexLayout.slot = 0;
                    meshParticleVertexLayout.strideBytes = sizeof(MeshParticleVertex);
                    meshParticleVertexLayout.inputRate = rhi::VertexInputRate::Vertex;
                    meshParticleVertexLayout.attributes.push_back({0,
                        offsetof(MeshParticleVertex, worldPosition),
                        rhi::VertexFormat::Float32x3});
                    meshParticleVertexLayout.attributes.push_back(
                        {1, offsetof(MeshParticleVertex, color), rhi::VertexFormat::Float32x4});
                    meshParticleVertexLayout.attributes.push_back(
                        {2, offsetof(MeshParticleVertex, uv), rhi::VertexFormat::Float32x2});
                    pipelineDesc.vertexBuffers.push_back(meshParticleVertexLayout);
                    useDynamicRasterViewport(pipelineDesc);
                    auto pipeline = device_.createRenderPipeline(pipelineDesc);
                    if (!pipeline)
                        return {false, pipeline.status().diagnosticId()};
                    pipelineMeshParticle_ = std::move(pipeline).takeValue();
                    fallbackMeshParticleAsset_ = assets::MeshAsset::debugTriangle();
                    return {true, {}};
                };
                const auto mesh = initializeMesh();
                if (!mesh.success) {
                    pipelineMeshParticle_.reset();
                    pipelineLayoutMeshParticle_.reset();
                    shaderPackageMeshParticle_ = {};
                    fallbackMeshParticleAsset_ = {};
                    meshParticleUnavailableDiagnostics_ = mesh.diagnostics;
                }
            }

            return RendererResult{true, ""};
        };
        auto result = initialize();
        if (!result.success)
            reset();
        return result;
    }

    RendererResult prepareFrame(const particles::ParticleSceneDrawInput& input,
        const ParticleFramePreparationDesc& desc,
        PreparedParticleFrame& output,
        rhi::GpuTexture* depthTexture = nullptr,
        bool sortBackToFront = true);

    RendererResult recordPass(render_graph::RenderContext& context,
        const RenderFrameContext& frame,
        const PreparedParticleFrame& prepared);

private:
    void reset();

    rhi::RenderPipeline* pipelineForFamily(ParticleVisualFamily family) const;

    RendererResult buildMeshParticleGeometry(const MeshParticleDrawPlan& plan,
        core::pmr::Vector<MeshParticleVertex>& outVertices,
        core::pmr::Vector<std::uint32_t>& outIndices) const;

    rhi::GpuDevice& device_;
    const std::thread::id ownerThread_ = std::this_thread::get_id();
    core::SharedPtr<const PreparedParticleFrame::Generation> generation_;
    core::pmr::Vector<core::SharedPtr<const PreparedParticleFrame::Texture>> textureCache_{
        &core::defaultCpuMemoryResource()};
    std::size_t textureCacheBytes_ = 0;
    rhi::TextureFormat colorFormat_ = rhi::TextureFormat::Unknown;
    rhi::ShaderPackageDesc shaderPackage_;
    arp::core::UniquePtr<rhi::PipelineLayout> pipelineLayout_;
    arp::core::UniquePtr<rhi::RenderPipeline> pipelineAlpha_;
    arp::core::UniquePtr<rhi::RenderPipeline> pipelineAdditive_;
    arp::core::UniquePtr<rhi::RenderPipeline> pipelineTrailBeam_;
    arp::core::UniquePtr<rhi::RenderPipeline> pipelineMeshParticle_;
    rhi::ShaderPackageDesc shaderPackageTrailBeam_;
    rhi::ShaderPackageDesc shaderPackageMeshParticle_;
    arp::core::UniquePtr<rhi::PipelineLayout> pipelineLayoutTrailBeam_;
    arp::core::UniquePtr<rhi::PipelineLayout> pipelineLayoutMeshParticle_;
    core::UniquePtr<rhi::GpuSampler> sampler_;
    core::UniquePtr<rhi::GpuSampler> depthSampler_;
    core::UniquePtr<rhi::GpuTexture> fallbackTexture_;
    core::UniquePtr<rhi::GpuTexture> depthFallbackTexture_;
    assets::MeshAsset fallbackMeshParticleAsset_;
    core::pmr::String meshParticleUnavailableDiagnostics_{&core::defaultCpuMemoryResource()};
    std::uint32_t maxParticles_ = 0;
};

} // namespace arp::renderer
