#pragma once

#include "core/api.h"
#include "core/container/array_view.h"
#include "core/memory/cpu_allocator.h"

#include <cstdint>
#include <string>
#include <vector>

namespace animation {

struct Vec3 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

struct ARP_API Quat {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float w = 1.0f;

    static Quat identity();
};

struct JointTransform {
    Vec3 translation{};
    Quat rotation = Quat::identity();
    Vec3 scale{1.0f, 1.0f, 1.0f};
};

/// Local-space joint transform. Defined here (not in skeleton.h) to break the
/// circular include: skeleton.h includes animation.h for Vec3/Quat, and
/// animation.h needs LocalTransform for pose blending. Keeping LocalTransform
/// in animation.h (which defines its dependencies Vec3/Quat) breaks the cycle.
struct LocalTransform {
    Vec3 translation{};
    Quat rotation = Quat::identity();
    Vec3 scale{1.0f, 1.0f, 1.0f};
};

struct JointKeyframe {
    float timeSeconds = 0.0f;
    JointTransform transform{};
};

// Existing channels and blob versions 1-4 retain their original nlerp behavior.
// GltfLinear is explicit: vector lerp and shortest-arc quaternion slerp.
enum class ChannelInterpolation : std::uint8_t { LegacyLinear = 0, GltfLinear = 1 };

struct AnimationChannel {
    unsigned int jointIndex = 0;
    std::pmr::vector<JointKeyframe> keyframes;
    std::pmr::string targetPath = "translation";
    std::pmr::string jointName;
    ChannelInterpolation interpolation = ChannelInterpolation::LegacyLinear;
};

struct AnimationEvent {
    std::pmr::string name;
    float timeSeconds = 0.0f;
};

struct AnimationClip {
    std::pmr::string name;
    float durationSeconds = 0.0f;
    std::pmr::vector<AnimationChannel> channels;
    std::pmr::vector<AnimationEvent> events;
};

ARP_API bool sampleClip(
    const AnimationClip& clip, float timeSeconds, std::pmr::vector<JointTransform>& outPose);

// Cold preparation/persistence validation. Legacy channel content keeps its
// existing interpretation; unknown modes and invalid explicit glTF data fail.
ARP_API const char* validateClipSampling(const AnimationClip& clip) noexcept;

// Cold sampling plan for a retained, immutable clip version. The publisher must
// not retain mutable aliases. Channel ordering and glTF content are validated
// once; sampling still checks dynamic time and output capacity before writes.
// Sorted legacy keys retain first-key boundary semantics, including duplicates;
// unordered/nonfinite legacy keys keep their existing linear interpretation.
class ARP_API PreparedClipSampler final {
public:
    explicit PreparedClipSampler(arp::core::SharedPtr<const AnimationClip> clip);
    bool sample(float timeSeconds, std::pmr::vector<JointTransform>& outPose) const;

    // Output is compact: outPose[i] belongs to joints[i]. Caller initializes
    // bind values for channels absent from the clip. No allocation, no writes
    // on invalid time/shape; duplicate requests retain their own bind values.
    bool sampleJoints(float timeSeconds,
        arp::core::ArrayView<std::uint32_t> joints,
        std::pmr::vector<JointTransform>& outPose) const;

    // Sparse socket queries use the same prepared channel plan without allocating
    // a one-element vector or touching unrelated skeleton joints.
    bool sampleJoint(float timeSeconds, std::uint32_t joint, JointTransform& output) const;

    const AnimationClip& clip() const { return *clip_; }

private:
    arp::core::SharedPtr<const AnimationClip> clip_;
    // Cold path classification and sorted-key flag, one byte per channel.
    arp::core::pmr::Vector<std::uint8_t> channelPlans_{&arp::core::defaultCpuMemoryResource()};
    arp::core::pmr::Vector<std::size_t> jointChannels_{&arp::core::defaultCpuMemoryResource()};
    std::uint64_t requiredJoints_ = 0;
    bool finiteTimeRequired_ = false;
};

ARP_API void collectEvents(const AnimationClip& clip,
    float previousTimeSeconds,
    float currentTimeSeconds,
    bool looping,
    std::pmr::vector<AnimationEvent>& outEvents);

class ARP_API AnimationStateMachine {
public:
    bool play(const AnimationClip& clip);
    bool transitionTo(const AnimationClip& clip, float durationSeconds);
    void advance(float deltaSeconds);

    const std::pmr::string& currentStateName() const;
    float currentTimeSeconds() const;
    float blendWeight() const;

    /// Returns the blended local-space pose from the most recent advance().
    /// During a cross-fade transition this is the nlerp of the previous and
    /// current clips sampled at their respective times, weighted by
    /// blendWeight(). When no transition is active it equals the current
    /// clip's sampled pose. Empty until the first advance() after play().
    const std::pmr::vector<LocalTransform>& blendedPose() const { return blendedPose_; }

private:
    const AnimationClip* current_ = nullptr;
    const AnimationClip* previous_ = nullptr;
    float currentTimeSeconds_ = 0.0f;
    float previousTimeSeconds_ = 0.0f;
    float transitionDurationSeconds_ = 0.0f;
    float transitionElapsedSeconds_ = 0.0f;
    float blendWeight_ = 1.0f;

    std::pmr::vector<JointTransform> currentSampled_;
    std::pmr::vector<JointTransform> previousSampled_;
    std::pmr::vector<LocalTransform> currentPose_;
    std::pmr::vector<LocalTransform> previousPose_;
    std::pmr::vector<LocalTransform> blendedPose_;

    void ensurePoseCapacity(std::size_t jointCount);
    void sampleCurrentIntoPoses();
};

} // namespace animation
