#pragma once

#include "renderer/animation/gpu_animation_clip.h"
#include "renderer/mesh/gpu_skinning_contract.h"

namespace arp::renderer {

inline constexpr std::uint32_t kGpuAnimationSurfaceRows = sizeof(GpuSkinningPalette) / 16;

// GpuAnimationSurface/1 produces the existing fixed skinning UBO ABI. Flag 1
// folds parentWorld into the selected skin matrices. Inverse-transpose normal
// palettes are deliberately unsupported by this version, not approximated.
struct alignas(16) GpuAnimationSurfaceRecord {
    std::uint32_t jointCount = 0, mapOffset = 0, poseOffset = 0, outputRowOffset = 0;
    std::array<float, 4> worldTranslationAndScale{0, 0, 0, 1};
    std::array<float, 4> worldRotation{0, 0, 0, 1};
    core::Mat4 parentWorld = core::Mat4::identity();
    std::uint32_t flags = 0, uvOffset = 0, uvCount = 0, sourceJointCount = 0;
};

struct alignas(16) GpuAnimationSurfaceBatch {
    std::uint32_t surfaceCount = 0, outputRows = 0, poseCount = 0, mappedCount = 0;
    std::uint32_t uvCount = 0, surfaceStrideRows = 0, reserved1 = 0, reserved2 = 0;
};

struct GpuAnimationSurfaceBudget {
    std::uint32_t maxSurfaces = 0, maxPoseJoints = 0, maxMappedJoints = 0, maxUvMatrices = 0;
    std::uint64_t maxOutputBytes = 0;
    // From the public device buffer-binding contract, never a backend guess.
    std::uint64_t uniformOffsetAlignment = 0;
};

// Cold admission over the exact records uploaded by their owning producer.
// No source matrices are copied from CPU: poseCount names GPU-produced poses.
ARP_API const char* validateGpuAnimationSurfaces(core::ArrayView<GpuAnimationSurfaceRecord>,
    core::ArrayView<std::uint32_t> mappedJoints,
    core::ArrayView<core::Mat4> uvMatrices,
    const GpuAnimationSurfaceBatch&,
    const GpuAnimationSurfaceBudget&) noexcept;

static_assert(kGpuAnimationSurfaceRows == 1027);
static_assert(sizeof(GpuAnimationSurfaceRecord) == 128);
static_assert(offsetof(GpuAnimationSurfaceRecord, parentWorld) == 48);
static_assert(offsetof(GpuAnimationSurfaceRecord, flags) == 112);
static_assert(sizeof(GpuAnimationSurfaceBatch) == 32);

} // namespace arp::renderer
