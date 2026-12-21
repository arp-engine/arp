#pragma once

#include "renderer/pipeline/render_pipeline.h"
#include "renderer/pipeline/scene_opaque_producer.h"
#include "renderer/pipeline/scene_pbr_texture_publication.h"
#include "renderer/scene/skin_mesh_resource.h"

namespace arp::renderer {

struct ScenePbrVertex {
    core::Vec4 position, normal, tangent, uv, tint;
};

static_assert(sizeof(ScenePbrVertex) == 80u);
static_assert(offsetof(ScenePbrVertex, tangent) == 32u);
static_assert(offsetof(ScenePbrVertex, tint) == 64u);

struct ScenePbrInfluences {
    std::array<std::uint32_t, 4> joints{};
    std::array<float, 4> weights{};
};

static_assert(sizeof(ScenePbrInfluences) == 32u);
static_assert(offsetof(ScenePbrInfluences, weights) == 16u);

struct ScenePbrMaterialConstants {
    core::Vec4 baseColor, emissive, factors, flags;
};

static_assert(sizeof(ScenePbrMaterialConstants) == 64u);
static_assert(offsetof(ScenePbrMaterialConstants, factors) == 32u);

struct ScenePbrFrameConstants {
    core::Mat4 viewProjection;
    BasicForwardLightingConstants lighting;
    core::Vec4 cameraPosition;
};

static_assert(sizeof(ScenePbrFrameConstants) == 128u);
static_assert(offsetof(ScenePbrFrameConstants, cameraPosition) == 112u);

struct ScenePbrGeometryBudget {
    std::uint32_t contractVersion = 0u;
    bool prototypeOptIn = false;
    std::uint32_t maxItems = 0u, maxExpandedVertices = 0u, maxSections = 0u;
    std::uint64_t maxCpuBytes = 0u;
    std::shared_ptr<core::CpuMemoryQuota> quota;
    bool skinning = false;
    std::uint32_t maxPaletteMatrices = 0;
};

class ARP_API ScenePbrGeometry final {
public:
    struct Section {
        std::uint32_t firstVertex = 0u, vertexCount = 0u;
        std::size_t itemIndex = 0u;
        std::uint32_t materialSlot = 0u;
        ScenePbrMaterialConstants constants;
        std::shared_ptr<const resource::MaterialResource> material;
    };

    static std::array<std::string_view, 5> textureIds(const resource::MaterialResource&) noexcept;
    static const char* material(const resource::MaterialResource&,
        const resource::ShaderPackageResource&,
        std::string_view shaderId,
        ScenePbrMaterialConstants&);
    static const char* create(const RenderDrawPacket&,
        const resource::ShaderPackageResource&,
        std::string_view shaderId,
        const ScenePbrGeometryBudget&,
        std::shared_ptr<const ScenePbrGeometry>&);
    const char* validateCurrent(const RenderDrawPacket&) const noexcept;
    const char* prepareSkinMatrices(const RenderDrawPacket&, core::pmr::Vector<core::Mat4>&) const;

    core::ArrayView<ScenePbrVertex> vertices() const noexcept { return vertices_; }

    core::ArrayView<Section> sections() const noexcept { return sections_; }

    bool skinning() const noexcept { return skinning_; }

    core::ArrayView<ScenePbrInfluences> influences() const noexcept { return influences_; }

    std::size_t paletteSize() const noexcept { return paletteSize_; }

    std::size_t paletteBytes() const noexcept { return paletteSize_ * sizeof(core::Mat4); }

private:
    std::shared_ptr<core::CpuMemoryQuota> quota_;
    core::pmr::Vector<ScenePbrVertex> vertices_;
    core::pmr::Vector<Section> sections_;
    core::pmr::Vector<RenderProxy> snapshots_;
    core::pmr::Vector<ScenePbrInfluences> influences_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<std::size_t> paletteOffsets_{&core::defaultCpuMemoryResource()};
    std::size_t paletteSize_ = 0;
    bool skinning_ = false;
};

// Order is base-color, normal, metallic-roughness, occlusion, emissive.
// Explicit resource-ID to original GPU publication bindings, supplied cold by
// the caller's loader/uploader. No guessed paths or substitute images.
struct ScenePbrTextureBinding {
    core::pmr::String resourceId;
    std::shared_ptr<const rhi::OriginalCommandTextureViewSource> view;
    std::shared_ptr<const ScenePbrTexturePublication> publication;
};

struct ScenePbrMaterialBinding {
    std::array<ScenePbrTextureBinding, 5u> textures;
    std::shared_ptr<const rhi::OriginalCommandSamplerLease> sampler;
};

class ARP_API ScenePbrFrame final {
    friend class ScenePbrProducer;

    class Key {
        friend class ScenePbrProducer;
        Key() = default;
    };

public:
    ScenePbrFrame(Key,
        std::shared_ptr<const rhi::OriginalCommandBufferLease> geometry,
        std::shared_ptr<const rhi::OriginalCommandBufferLease> constants,
        ScenePbrFrameConstants values,
        std::shared_ptr<const rhi::OriginalCommandBufferLease> influences = {},
        std::shared_ptr<const rhi::OriginalCommandBufferLease> poses = {},
        core::ArrayView<const RenderProxy> snapshots = {})
        : geometry_(std::move(geometry)), constants_(std::move(constants)), values_(values),
          influences_(std::move(influences)), poses_(std::move(poses))
    {
        snapshots_.assign(snapshots.begin(), snapshots.end());
    }

    const auto& geometry() const noexcept { return geometry_; }

    const auto& constants() const noexcept { return constants_; }

    const auto& values() const noexcept { return values_; }

    const auto& influences() const noexcept { return influences_; }

    const auto& poses() const noexcept { return poses_; }

private:
    std::shared_ptr<const rhi::OriginalCommandBufferLease> geometry_, constants_;
    ScenePbrFrameConstants values_;
    std::shared_ptr<const rhi::OriginalCommandBufferLease> influences_, poses_;
    core::pmr::Vector<RenderProxy> snapshots_{&core::defaultCpuMemoryResource()};
};

struct ScenePbrGraphContext {
    render_graph::OriginalFrameGraphExecution& execution;
    const ScenePbrFrame& frame;
    render_graph::TextureHandle color, depth;
    std::size_t pipeline = SIZE_MAX;
    core::ArrayView<std::size_t> sectionDescriptors;
    rhi::Color clear;
};

struct ScenePbrView {
    enum class Kind { Unspecified, Perspective, Orthographic };
    Kind kind = Kind::Unspecified;
    // Perspective: world camera position. Orthographic: surface-to-eye direction.
    core::Vec3 positionOrDirection;
};

class ARP_API ScenePbrProducer final {
public:
    ScenePbrProducer() = default;
    ScenePbrProducer(const ScenePbrProducer&) = delete;
    ScenePbrProducer& operator=(const ScenePbrProducer&) = delete;
    static const char* viewConstants(const ScenePbrView&, core::Vec4&) noexcept;
    static const char* frameConstants(const core::Mat4&,
        const BasicForwardLighting&,
        const ScenePbrView&,
        const ScenePbrGeometry&,
        ScenePbrFrameConstants&) noexcept;
    // Availability alone never grants sampled content; every binding requires
    // its exact Ready-decoded/upload-publication join.
    static const char* textureExecutionDiagnostic(
        rhi::Backend, std::uint64_t maxTextures, std::uint64_t maxPackedBytes) noexcept;
    static const char* validatePipeline(const rhi::RenderPipelineDesc&, bool skinning = false);
    static const char* validateMaterialBinding(
        const resource::MaterialResource&, const ScenePbrMaterialBinding&);
    rhi::Status create(rhi::GpuDevice&,
        const std::shared_ptr<const ScenePbrGeometry>&,
        core::ArrayView<ScenePbrMaterialBinding>,
        const SceneOpaqueProducerBudget&);
    rhi::Status prepareFrame(const RenderDrawPacket&,
        const core::Mat4&,
        const BasicForwardLighting&,
        const ScenePbrView&,
        std::shared_ptr<const ScenePbrFrame>&) const;
    const char* validate(const ScenePbrGraphContext&) const;
    const char* contribute(const ScenePbrGraphContext&) const;

    const auto& geometry() const noexcept { return geometry_; }

    const auto& geometryBuffer() const noexcept { return geometryBuffer_; }

    const auto& influenceBuffer() const noexcept { return influenceBuffer_; }

    const auto& materialBuffers() const noexcept { return materialBuffers_; }

    const auto& materialBindings() const noexcept { return bindings_; }

private:
    rhi::GpuDevice* device_ = nullptr;
    rhi::OriginalDeviceLifetimeTicket lifetime_;
    std::thread::id owner_;
    SceneOpaqueProducerBudget budget_;
    std::shared_ptr<const ScenePbrGeometry> geometry_;
    std::shared_ptr<const rhi::OriginalCommandBufferLease> geometryBuffer_;
    std::shared_ptr<const rhi::OriginalCommandBufferLease> influenceBuffer_;
    core::pmr::Vector<std::shared_ptr<const rhi::OriginalCommandBufferLease>> materialBuffers_;
    core::pmr::Vector<ScenePbrMaterialBinding> bindings_;
    mutable core::pmr::Vector<core::Mat4> poseScratch_{&core::defaultCpuMemoryResource()};
};

// Immutable geometry with optional per-frame skin poses on the public FrameGraph.
// This profile owns its uploads, views and per-frame descriptor sets end to end.
class ARP_API ScenePbrWindowPipeline final {
public:
    using Budget = ScenePbrWindowAssets::Budget;

    ScenePbrWindowPipeline() = default;
    ScenePbrWindowPipeline(const ScenePbrWindowPipeline&) = delete;
    ScenePbrWindowPipeline& operator=(const ScenePbrWindowPipeline&) = delete;
    RendererResult create(
        const RenderPipelineCreateContext&, const core::SharedPtr<const ScenePbrWindowAssets>&);
    bool frameInputsReady(std::uint32_t frame) const;
    RendererResult addPass(render_graph::FrameGraph&,
        render_graph::TextureHandle hdr,
        std::uint32_t frame,
        const core::Mat4&,
        const BasicForwardLighting&,
        const ScenePbrView&,
        rhi::Color clear,
        const RenderDrawPacket* animatedPacket = nullptr);

private:
    struct State;
    core::SharedPtr<State> state_;
};
} // namespace arp::renderer
