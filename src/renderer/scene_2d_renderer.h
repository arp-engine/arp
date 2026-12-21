#pragma once
#include "renderer/materials/texture_upload.h"
#include "renderer/render_graph/render_graph.h"
#include "renderer/renderer_common.h"
#include "renderer/sprites/sprite_draw_packet.h"
#include "renderer/sprites/sprite_view.h"
#include "rhi/frontend/command/ordered_graphics_execution.h"
#include "rhi/gpu_swapchain.h"

#include <optional>

namespace arp::renderer {
struct Scene2DRendererDesc {
    core::pmr::String shaderPath{&core::defaultCpuMemoryResource()};
    rhi::TextureFormat colorFormat = rhi::TextureFormat::Unknown;
    std::uint32_t maxInstances = 0, maxAtlases = 0, frameSlots = 0;
    bool preserveColorAttachment = false;
    std::optional<rhi::OwnedGraphicsCommandBatchBudget> ownedBatch;
};

struct Scene2DOrderedRendererDesc {
    std::uint32_t contractVersion = 0;
    std::uint32_t maxSprites = 0, maxAtlases = 0, frameSlots = 0;
    std::uint64_t maxVertexBytesPerSlot = 0;
    std::shared_ptr<rhi::OriginalOrderedGraphicsExecution> execution;
    std::shared_ptr<rhi::RenderPipeline> pipeline;
    core::pmr::String shaderSourceSha256{&core::defaultCpuMemoryResource()};
};

struct Scene2DOrderedFrame {
    // Explicit world-to-clip affine camera; no native/backend coordinate inference.
    core::Vec4 projection;
    rhi::ScissorState clip;
    std::uint64_t frameIndex = 0;
};

class Scene2DRenderer final {
public:
    explicit Scene2DRenderer(rhi::GpuDevice& device) : device_(device) {}

    ~Scene2DRenderer();
    RendererResult create(const Scene2DRendererDesc&);
    RendererResult create(const Scene2DRendererDesc&, const ShaderPackagePreparationDesc&);
    RendererResult createOrdered(const Scene2DOrderedRendererDesc&);
    RendererResult addOrderedPass(render_graph::FrameGraph&,
        render_graph::TextureHandle target,
        const SpriteDrawPacket&,
        const Scene2DOrderedFrame&,
        rhi::LoadOp,
        rhi::Color clearColor = {});
    RendererResult prepareAtlas(SpriteAtlasLease atlas);
    RendererResult draw(rhi::GpuTexture& target,
        const SpriteDrawPacket& plan,
        const Viewport2DMapping& mapping,
        core::Vec2 camera,
        float pixelsPerUnit,
        std::uint64_t frameIndex);
    RendererResult drawGraph(render_graph::FrameGraph&,
        rhi::AcquiredSwapchainImage,
        const SpriteDrawPacket&,
        const Viewport2DMapping&,
        core::Vec2 camera,
        float pixelsPerUnit,
        std::uint64_t frameIndex);

    bool readyForFrame(std::uint64_t frameIndex) const
    {
        if (ordered_)
            return readyOrderedFrame(frameIndex);
        if (slots_.empty())
            return false;
        const auto& slot = slots_[frameIndex % slots_.size()];
        return !slot.pending || slot.completion && slot.completion->completed();
    }

    std::uint32_t lastDrawCount() const { return lastDrawCount_; }

    // Explicit cache retirement. A CPU packet release is not GPU completion.
    // Returns false while recorded/submitted work still references the atlas.
    bool retireAtlas(const SpriteAtlasLease&) noexcept;

private:
    RendererResult createImpl(const Scene2DRendererDesc&, const rhi::ShaderPackageDesc*);
    struct OrderedState;
    bool readyOrderedFrame(std::uint64_t) const;
    bool releaseOrderedReferences() noexcept;
    bool retireOrderedAtlas(const SpriteAtlasLease&) noexcept;
    bool releaseCompletedReferences() noexcept;
    RendererResult prepareOrderedAtlas(SpriteAtlasLease);

    struct Atlas {
        SpriteAtlasLease source;
        core::SharedPtr<rhi::GpuTexture> texture;
        core::UniquePtr<rhi::GpuTextureView> view;
        core::UniquePtr<rhi::DescriptorArena> arena;
        core::UniquePtr<rhi::DescriptorSet> set;
    };

    struct Slot {
        core::SharedPtr<rhi::GpuBuffer> instances;
        std::shared_ptr<const rhi::GpuCompletion> completion;
        core::UniquePtr<rhi::CommandBuffer> commands;
        bool pending = false;
    };

    RendererResult prepareFrame(Slot&, const SpriteDrawPacket&);
    rhi::CommandValidationResult recordSprites(rhi::RenderPassEncoder&,
        Slot&,
        const SpriteDrawPacket&,
        const Viewport2DMapping&,
        core::Vec2,
        float,
        rhi::Extent2D);

    rhi::GpuDevice& device_;
    Scene2DRendererDesc desc_;
    rhi::ShaderPackageDesc package_;
    core::UniquePtr<rhi::PipelineLayout> layout_;
    core::UniquePtr<rhi::RenderPipeline> pipeline_;
    core::UniquePtr<rhi::GpuSampler> sampler_;
    core::pmr::Vector<Atlas> atlases_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<Slot> slots_{&core::defaultCpuMemoryResource()};
    std::uint32_t lastDrawCount_ = 0;
    std::shared_ptr<OrderedState> ordered_;
};
} // namespace arp::renderer
