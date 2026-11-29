#pragma once

#include "animation/skeleton.h"
#include "core/container/array_view.h"
#include "core/math/math.h"

namespace arp::renderer {

// GpuAnimationPose/1 owns original keys, never resamples/bakes a clip. This
// renderer contract is independent of Scene, components and native GPU handles.
struct alignas(16) GpuAnimationLocal {
    std::array<float, 4> translation{};
    std::array<float, 4> rotation{0, 0, 0, 1};
    std::array<float, 4> scale{1, 1, 1, 0};
};

struct alignas(16) GpuAnimationJoint {
    GpuAnimationLocal bind;
    core::Mat4 inverseBind;
    std::int32_t parent = -1;
    std::array<std::uint32_t, 3> reserved{};
};

struct GpuAnimationTrack {
    std::uint32_t firstKey = 0, keyCount = 0, interpolation = 0, sorted = 1;
};

struct GpuAnimationTracks {
    std::array<GpuAnimationTrack, 3> paths;
};

struct alignas(16) GpuAnimationKey {
    std::array<float, 4> value{};
    float time = 0;
    std::array<std::uint32_t, 3> reserved{};
};

struct GpuAnimationPoseBudget {
    std::uint32_t maxJoints = 0, maxKeys = 0, maxJobs = 0;
    std::uint64_t maxClipBytes = 0, maxWorkingBytes = 0;
};

// One dispatch batch uses one immutable clip. Flags: 1 blends from the
// second history slice, 2 interpolates from the first. Both are local TRS
// operations, in that order. No clock advance or GPU readback is implied.
struct alignas(16) GpuAnimationJob {
    float time = 0, duration = 0, transitionWeight = 1, displayAlpha = 1;
    std::uint32_t jointCount = 0, outputOffset = 0, historyOffset = 0, flags = 0;
};

struct alignas(16) GpuAnimationBatch {
    std::uint32_t jobCount = 0, totalJoints = 0, reserved0 = 0, reserved1 = 0;
};

struct alignas(16) GpuAnimationPalette {
    core::Mat4 model, skin;
};

class GpuAnimationClip final {
public:
    GpuAnimationClip(const animation::Skeleton&,
        core::ArrayView<animation::LocalTransform> bind,
        const animation::AnimationClip&,
        GpuAnimationPoseBudget);

    const auto& joints() const { return joints_; }

    const auto& tracks() const { return tracks_; }

    const auto& keys() const { return keys_; }

    float duration() const { return duration_; }

    std::uint64_t bytes() const;

    // Cold batch admission. Require disjoint, tightly packed output slices;
    // all ranges/clocks/budgets are checked before any GPU command is authored.
    const char* validateJobs(core::ArrayView<GpuAnimationJob>,
        std::size_t historyJoints,
        const GpuAnimationBatch&,
        const GpuAnimationPoseBudget&) const noexcept;

    static GpuAnimationLocal pack(const animation::LocalTransform&);

private:
    core::pmr::Vector<GpuAnimationJoint> joints_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<GpuAnimationTracks> tracks_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<GpuAnimationKey> keys_{&core::defaultCpuMemoryResource()};
    float duration_ = 0;
};

static_assert(sizeof(GpuAnimationLocal) == 48 && sizeof(GpuAnimationJoint) == 128);
static_assert(offsetof(GpuAnimationJoint, inverseBind) == 48);
static_assert(offsetof(GpuAnimationJoint, parent) == 112);
static_assert(sizeof(GpuAnimationTracks) == 48 && sizeof(GpuAnimationKey) == 32);
static_assert(sizeof(GpuAnimationJob) == 32 && sizeof(GpuAnimationBatch) == 16);
static_assert(sizeof(GpuAnimationPalette) == 128);
} // namespace arp::renderer
