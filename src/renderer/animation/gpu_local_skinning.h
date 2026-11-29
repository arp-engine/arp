#pragma once

#include "renderer/animation/gpu_animation_recipe.h"
#include "renderer/animation/gpu_animation_surface.h"
#include "renderer/render_graph/render_graph.h"

namespace arp::renderer {

// Original-key sampling, ordered action blends, display-local interpolation
// and hierarchy evaluation. The caller owns clocks and action history; no
// simulation object crosses this boundary.
struct alignas(16) GpuLocalSkinningRecord {
    GpuAnimationSurfaceRecord surface;
    std::uint32_t skeletonOffset = 0, previousOffset = 0, currentOffset = 0;
    float alpha = 1;
    std::uint32_t previousCount = 0, currentCount = 0, reserved0 = 0, reserved1 = 0;
    std::array<GpuAnimationSample, kGpuAnimationRecipeSteps> previousSteps{}, currentSteps{};
};

struct alignas(16) GpuLocalSkinningBatch {
    std::uint32_t count = 0, outputRows = 0, endpointCount = 0, uvCount = 0;
};

struct GpuLocalSkinningDesc {
    std::uint32_t frameSlots = 0, maxSurfaces = 0, maxFrameJoints = 0;
    std::uint32_t maxSkeletonJoints = 0, maxMappedJoints = 0, maxUvMatrices = 0;
    std::uint64_t maxSlotBytes = 0;
    std::uint32_t maxClipTracks = 0, maxClipKeys = 0;
    std::uint64_t maxClipBytes = 0;
    bool localEndpointUploads = true;
};

// One persistent resource owner, used directly by the production draw adapter.
// Models are sealed at create(); new immutable model versions use a separately
// prepared owner without rewriting in-flight inventories. No per-frame IO, pipeline
// creation, readback or waits. Every submitted pass retains actual completion.
class ARP_API GpuLocalSkinning final : private render_graph::PassSubmissionObserver {
public:
    explicit GpuLocalSkinning(GpuLocalSkinningDesc);
    std::uint32_t addModel(const animation::Skeleton&, core::ArrayView<std::uint32_t> mapping);
    void addClips(std::uint32_t model,
        core::ArrayView<animation::LocalTransform> bind,
        core::ArrayView<animation::AnimationClip> clips);
    void create(rhi::GpuDevice&, core::StringView shaderPath);
    bool ready(std::uint32_t slot) const;
    void begin(std::uint32_t slot);
    void append(std::uint32_t slot,
        std::uint32_t model,
        core::ArrayView<animation::LocalTransform> previous,
        core::ArrayView<animation::LocalTransform> current,
        float alpha,
        const GpuSkinningPalette& headerAndUv,
        std::uint32_t uvCount,
        core::SharedPtr<rhi::GpuBuffer> destination);
    void appendRecipes(std::uint32_t slot,
        std::uint32_t model,
        const GpuAnimationRecipe& previous,
        const GpuAnimationRecipe& current,
        float alpha,
        const GpuSkinningPalette& headerAndUv,
        std::uint32_t uvCount,
        core::SharedPtr<rhi::GpuBuffer> destination);
    // After draw batching, omit a private copy if all consumers read paletteOutput().
    // Record indices and rows in the batch output remain stable.
    void omitPrivateCopy(std::uint32_t slot, std::size_t record);
    void upload(std::uint32_t slot);
    void compose(render_graph::FrameGraph&, std::uint32_t slot);
    std::size_t count(std::uint32_t slot) const;

    // Skinning results in append order, each occupying kGpuAnimationSurfaceRows.
    // Callers declare their own graph read after composing this producer.
    const core::SharedPtr<rhi::GpuBuffer>& paletteOutput(std::uint32_t slot) const
    {
        return slots_.at(slot).buffers[4];
    }

private:
    struct Model {
        std::uint32_t skeletonOffset, mapOffset, jointCount, mappedCount;
        core::pmr::Vector<std::uint32_t> clips{&core::defaultCpuMemoryResource()};
        core::pmr::Vector<float> durations{&core::defaultCpuMemoryResource()};
    };

    struct Slot {
        core::pmr::Vector<GpuLocalSkinningRecord> records{&core::defaultCpuMemoryResource()};
        core::pmr::Vector<GpuAnimationLocal> endpoints{&core::defaultCpuMemoryResource()};
        core::pmr::Vector<core::Mat4> uv{&core::defaultCpuMemoryResource()};
        core::pmr::Vector<core::SharedPtr<rhi::GpuBuffer>> destinations{
            &core::defaultCpuMemoryResource()};
        std::array<core::SharedPtr<rhi::GpuBuffer>, 5> buffers;
        core::UniquePtr<rhi::DescriptorSet> descriptors;
        core::SharedPtr<const rhi::GpuCompletion> completion;
        std::uint64_t generation = 0;
        std::uint32_t frameJoints = 0;
        std::array<bool, 2> accepted{};
        bool uploaded = false, composed = false;
    };

    void onSubmitted(render_graph::PassSubmissionToken,
        const core::SharedPtr<const rhi::GpuCompletion>&) noexcept override;
    const char* validateSubmission(render_graph::PassSubmissionToken) const noexcept override;
    GpuLocalSkinningDesc desc_;
    core::pmr::Vector<Model> models_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<GpuAnimationJoint> joints_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<std::uint32_t> mapping_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<GpuAnimationTracks> tracks_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<GpuAnimationKey> keys_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<Slot> slots_{&core::defaultCpuMemoryResource()};
    rhi::GpuDevice* device_ = nullptr;
    core::SharedPtr<rhi::GpuBuffer> jointBuffer_, mapBuffer_;
    core::SharedPtr<rhi::GpuBuffer> trackBuffer_, keyBuffer_;
    GpuLocalSkinningRecord prepareRecord(std::uint32_t slot,
        std::uint32_t model,
        float alpha,
        const GpuSkinningPalette&,
        std::uint32_t uvCount,
        const core::SharedPtr<rhi::GpuBuffer>&);
    void finishRecord(std::uint32_t slot,
        const GpuLocalSkinningRecord&,
        const GpuSkinningPalette&,
        std::uint32_t uvCount,
        core::SharedPtr<rhi::GpuBuffer>);
    rhi::ShaderPackageDesc shader_;
    core::UniquePtr<rhi::PipelineLayout> layout_;
    core::UniquePtr<rhi::ComputePipeline> pipeline_;
    core::UniquePtr<rhi::DescriptorArena> arena_;
};

static_assert(sizeof(GpuLocalSkinningRecord) == 2208);
static_assert(offsetof(GpuLocalSkinningRecord, skeletonOffset) == 128);
static_assert(offsetof(GpuLocalSkinningRecord, alpha) == 140);
static_assert(sizeof(GpuLocalSkinningBatch) == 16);
} // namespace arp::renderer
