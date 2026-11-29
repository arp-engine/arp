#include "animation/animation.h"

#include "animation/pose_blend.h"
#include "core/diagnostics/diagnostic_error.h"
#include "core/math/math.h"
#include "core/memory/cpu_allocator.h"

#include <algorithm>
#include <cmath>

namespace animation {

namespace {

enum class SamplePath : std::uint8_t { Translation, Rotation, Scale, Ignored };
constexpr std::uint8_t kSamplePathMask = 3u, kSortedKeys = 4u;

SamplePath samplePath(const AnimationChannel& channel)
{
    if (channel.targetPath.empty() || channel.targetPath == "translation")
        return SamplePath::Translation;
    if (channel.targetPath == "rotation")
        return SamplePath::Rotation;
    if (channel.targetPath == "scale")
        return SamplePath::Scale;
    return SamplePath::Ignored;
}

float clampTime(const AnimationClip& clip, const float timeSeconds)
{
    if (clip.durationSeconds <= 0.0f) {
        return 0.0f;
    }
    return std::max(0.0f, std::min(timeSeconds, clip.durationSeconds));
}

float normalizedBetween(const float begin, const float end, const float value)
{
    const auto duration = end - begin;
    if (duration <= 0.0f) {
        return 0.0f;
    }
    return std::max(0.0f, std::min(1.0f, (value - begin) / duration));
}

Vec3 lerp(const Vec3 a, const Vec3 b, const float t)
{
    return Vec3{
        a.x + (b.x - a.x) * t,
        a.y + (b.y - a.y) * t,
        a.z + (b.z - a.z) * t,
    };
}

Quat normalize(const Quat value)
{
    const auto length =
        std::sqrt(value.x * value.x + value.y * value.y + value.z * value.z + value.w * value.w);
    if (length <= 0.000001f) {
        return Quat::identity();
    }
    return Quat{
        value.x / length,
        value.y / length,
        value.z / length,
        value.w / length,
    };
}

Quat nlerp(Quat a, const Quat b, const float t)
{
    const auto dot = a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w;
    if (dot < 0.0f) {
        a.x = -a.x;
        a.y = -a.y;
        a.z = -a.z;
        a.w = -a.w;
    }
    return normalize(Quat{
        a.x + (b.x - a.x) * t,
        a.y + (b.y - a.y) * t,
        a.z + (b.z - a.z) * t,
        a.w + (b.w - a.w) * t,
    });
}

JointTransform interpolateTransform(const JointTransform& previous,
    const JointTransform& next,
    const AnimationChannel& channel,
    SamplePath path,
    const float t)
{
    auto result = previous;
    if (channel.interpolation == ChannelInterpolation::GltfLinear) {
        if (path == SamplePath::Rotation) {
            arp::core::Quat a, b;
            arp::core::tryNormalize({previous.rotation.x,
                                        previous.rotation.y,
                                        previous.rotation.z,
                                        previous.rotation.w},
                a);
            arp::core::tryNormalize(
                {next.rotation.x, next.rotation.y, next.rotation.z, next.rotation.w}, b);
            const auto value = arp::core::quatSlerp(a, b, t);
            result.rotation = {value.x, value.y, value.z, value.w};
        } else {
            const auto& a = path == SamplePath::Scale ? previous.scale : previous.translation;
            const auto& b = path == SamplePath::Scale ? next.scale : next.translation;
            const Vec3 value{arp::core::lerpStable(a.x, b.x, t),
                arp::core::lerpStable(a.y, b.y, t),
                arp::core::lerpStable(a.z, b.z, t)};
            if (path == SamplePath::Scale)
                result.scale = value;
            else
                result.translation = value;
        }
        return result;
    }
    if (path == SamplePath::Rotation) {
        result.rotation = nlerp(previous.rotation, next.rotation, t);
    } else if (path == SamplePath::Scale) {
        result.scale = lerp(previous.scale, next.scale, t);
    } else {
        result.translation = lerp(previous.translation, next.translation, t);
    }
    return result;
}

JointTransform sampleChannel(
    const AnimationChannel& channel, const float timeSeconds, SamplePath path, bool sorted)
{
    if (channel.keyframes.empty()) {
        return JointTransform{};
    }
    if (timeSeconds <= channel.keyframes.front().timeSeconds) {
        return channel.keyframes.front().transform;
    }
    if (timeSeconds >= channel.keyframes.back().timeSeconds) {
        return channel.keyframes.back().transform;
    }

    if (sorted) {
        const auto next = std::lower_bound(channel.keyframes.begin() + 1,
            channel.keyframes.end(),
            timeSeconds,
            [](const JointKeyframe& key, float time) {
                return key.timeSeconds < time;
            });
        const auto& previous = *(next - 1);
        const auto t = normalizedBetween(previous.timeSeconds, next->timeSeconds, timeSeconds);
        return interpolateTransform(previous.transform, next->transform, channel, path, t);
    }

    for (std::size_t i = 1; i < channel.keyframes.size(); ++i) {
        const auto& previous = channel.keyframes[i - 1];
        const auto& next = channel.keyframes[i];
        if (timeSeconds <= next.timeSeconds) {
            const auto t = normalizedBetween(previous.timeSeconds, next.timeSeconds, timeSeconds);
            return interpolateTransform(previous.transform, next.transform, channel, path, t);
        }
    }
    return channel.keyframes.back().transform;
}

} // namespace

const char* validateClipSampling(const AnimationClip& clip) noexcept
{
    for (const auto& channel : clip.channels) {
        if (channel.interpolation != ChannelInterpolation::LegacyLinear
            && channel.interpolation != ChannelInterpolation::GltfLinear)
            return "ANIMATION-INTERPOLATION-UNKNOWN";
        if (channel.interpolation == ChannelInterpolation::LegacyLinear)
            continue;
        if (!std::isfinite(clip.durationSeconds) || clip.durationSeconds < 0)
            return "ANIMATION-GLTF-LINEAR-DURATION";
        if (channel.targetPath != "translation" && channel.targetPath != "rotation"
            && channel.targetPath != "scale")
            return "ANIMATION-GLTF-LINEAR-TARGET";
        if (channel.keyframes.empty())
            return "ANIMATION-GLTF-LINEAR-KEYFRAMES";
        float previous = -1;
        for (const auto& key : channel.keyframes) {
            if (!std::isfinite(key.timeSeconds) || key.timeSeconds < 0
                || key.timeSeconds <= previous || key.timeSeconds > clip.durationSeconds)
                return "ANIMATION-GLTF-LINEAR-TIME";
            previous = key.timeSeconds;
            if (channel.targetPath == "rotation") {
                const auto& q = key.transform.rotation;
                arp::core::Quat normalized;
                if (!arp::core::tryNormalize({q.x, q.y, q.z, q.w}, normalized))
                    return "ANIMATION-GLTF-LINEAR-VALUE";
            } else {
                const auto& v =
                    channel.targetPath == "scale" ? key.transform.scale : key.transform.translation;
                if (!std::isfinite(v.x) || !std::isfinite(v.y) || !std::isfinite(v.z))
                    return "ANIMATION-GLTF-LINEAR-VALUE";
            }
        }
    }
    return nullptr;
}

namespace {
void sampleIntoJoint(const AnimationChannel& channel,
    float sampledTime,
    SamplePath path,
    bool sorted,
    JointTransform& output)
{
    const auto sampled = sampleChannel(channel, sampledTime, path, sorted);
    if (path == SamplePath::Rotation) {
        if (channel.interpolation == ChannelInterpolation::GltfLinear) {
            arp::core::Quat value;
            arp::core::tryNormalize(
                {sampled.rotation.x, sampled.rotation.y, sampled.rotation.z, sampled.rotation.w},
                value);
            output.rotation = {value.x, value.y, value.z, value.w};
        } else
            output.rotation = sampled.rotation;
    } else if (path == SamplePath::Scale) {
        output.scale = sampled.scale;
    } else {
        output.translation = sampled.translation;
    }
}

bool sampleClipChannels(const AnimationClip& clip,
    const float timeSeconds,
    std::pmr::vector<JointTransform>& outPose,
    const std::uint8_t* plans)
{
    const auto sampledTime = clampTime(clip, timeSeconds);
    for (std::size_t index = 0; index < clip.channels.size(); ++index) {
        const auto& channel = clip.channels[index];
        const auto path =
            plans ? static_cast<SamplePath>(plans[index] & kSamplePathMask) : samplePath(channel);
        if (path == SamplePath::Ignored) {
            continue;
        }
        // Prepared sampling has already checked its immutable maximum joint
        // extent once, before any writes. The unprepared path retains its check.
        if (!plans && channel.jointIndex >= outPose.size()) {
            return false;
        }
        sampleIntoJoint(channel,
            sampledTime,
            path,
            plans && (plans[index] & kSortedKeys),
            outPose[channel.jointIndex]);
    }
    return true;
}
} // namespace

bool sampleClip(
    const AnimationClip& clip, const float timeSeconds, std::pmr::vector<JointTransform>& outPose)
{
    if (validateClipSampling(clip))
        return false;
    for (const auto& channel : clip.channels) {
        if (channel.interpolation == ChannelInterpolation::GltfLinear
            && !std::isfinite(timeSeconds))
            return false;
        const auto active = channel.targetPath.empty() || channel.targetPath == "translation"
            || channel.targetPath == "rotation" || channel.targetPath == "scale";
        if (active && channel.jointIndex >= outPose.size())
            return false;
    }
    return sampleClipChannels(clip, timeSeconds, outPose, nullptr);
}

PreparedClipSampler::PreparedClipSampler(arp::core::SharedPtr<const AnimationClip> clip)
    : clip_(std::move(clip))
{
    if (!clip_)
        throw arp::core::DiagnosticError("ANIMATION-SAMPLER-CLIP-REQUIRED");
    if (const auto* issue = validateClipSampling(*clip_))
        throw arp::core::DiagnosticError(issue);
    channelPlans_.reserve(clip_->channels.size());
    jointChannels_.reserve(clip_->channels.size());
    for (const auto& channel : clip_->channels) {
        finiteTimeRequired_ |= channel.interpolation == ChannelInterpolation::GltfLinear;
        const auto path = samplePath(channel);
        if (path != SamplePath::Ignored) {
            requiredJoints_ = std::max(requiredJoints_, std::uint64_t(channel.jointIndex) + 1);
            jointChannels_.push_back(channelPlans_.size());
        }
        bool sorted = true;
        float previous = -INFINITY;
        for (const auto& key : channel.keyframes) {
            sorted &= std::isfinite(key.timeSeconds) && previous <= key.timeSeconds;
            previous = key.timeSeconds;
        }
        channelPlans_.push_back(static_cast<std::uint8_t>(path) | (sorted ? kSortedKeys : 0u));
    }
    std::sort(jointChannels_.begin(), jointChannels_.end(), [&](std::size_t a, std::size_t b) {
        const auto x = clip_->channels[a].jointIndex, y = clip_->channels[b].jointIndex;
        return x != y ? x < y : a < b;
    });
}

bool PreparedClipSampler::sample(float timeSeconds, std::pmr::vector<JointTransform>& outPose) const
{
    if ((finiteTimeRequired_ && !std::isfinite(timeSeconds)) || outPose.size() < requiredJoints_)
        return false;
    return sampleClipChannels(*clip_, timeSeconds, outPose, channelPlans_.data());
}

bool PreparedClipSampler::sampleJoints(float timeSeconds,
    arp::core::ArrayView<std::uint32_t> joints,
    std::pmr::vector<JointTransform>& outPose) const
{
    if ((finiteTimeRequired_ && !std::isfinite(timeSeconds)) || outPose.size() != joints.size())
        return false;
    for (std::size_t output = 0; output < joints.size(); ++output)
        if (!sampleJoint(timeSeconds, joints[output], outPose[output]))
            return false;
    return true;
}

bool PreparedClipSampler::sampleJoint(
    float timeSeconds, std::uint32_t joint, JointTransform& output) const
{
    if ((finiteTimeRequired_ && !std::isfinite(timeSeconds)))
        return false;
    const auto time = clampTime(*clip_, timeSeconds);
    auto channel = std::lower_bound(jointChannels_.begin(),
        jointChannels_.end(),
        joint,
        [&](std::size_t index, std::uint32_t value) {
            return clip_->channels[index].jointIndex < value;
        });
    for (; channel != jointChannels_.end() && clip_->channels[*channel].jointIndex == joint;
        ++channel)
        sampleIntoJoint(clip_->channels[*channel],
            time,
            static_cast<SamplePath>(channelPlans_[*channel] & kSamplePathMask),
            (channelPlans_[*channel] & kSortedKeys) != 0,
            output);
    return true;
}

/// Determine the joint count a clip targets (max jointIndex + 1), so the
/// state machine can size its sampled/pose buffers. Returns 0 for a clip
/// with no channels.
std::size_t jointCountOf(const AnimationClip& clip)
{
    unsigned int maxIndex = 0;
    bool any = false;
    for (const auto& channel : clip.channels) {
        if (channel.jointIndex > maxIndex || !any) {
            maxIndex = channel.jointIndex;
            any = true;
        }
    }
    return any ? static_cast<std::size_t>(maxIndex + 1) : 0;
}

void AnimationStateMachine::ensurePoseCapacity(const std::size_t jointCount)
{
    if (jointCount == 0) {
        return;
    }
    if (currentSampled_.size() < jointCount) {
        currentSampled_.resize(jointCount);
    }
    if (previousSampled_.size() < jointCount) {
        previousSampled_.resize(jointCount);
    }
    if (currentPose_.size() < jointCount) {
        currentPose_.resize(jointCount);
    }
    if (previousPose_.size() < jointCount) {
        previousPose_.resize(jointCount);
    }
    if (blendedPose_.size() < jointCount) {
        blendedPose_.resize(jointCount);
    }
}

void AnimationStateMachine::sampleCurrentIntoPoses()
{
    if (current_ == nullptr) {
        return;
    }
    const auto jointCount = jointCountOf(*current_);
    if (jointCount == 0) {
        return;
    }
    ensurePoseCapacity(jointCount);

    // Sample current clip.
    for (std::size_t i = 0; i < jointCount; ++i) {
        currentSampled_[i] = JointTransform{};
    }
    if (!sampleClip(*current_, currentTimeSeconds_, currentSampled_)) {
        return;
    }
    for (std::size_t i = 0; i < jointCount; ++i) {
        currentPose_[i].translation = currentSampled_[i].translation;
        currentPose_[i].rotation = currentSampled_[i].rotation;
        currentPose_[i].scale = currentSampled_[i].scale;
    }

    if (previous_ != nullptr && blendWeight_ < 1.0f) {
        const auto prevJointCount = jointCountOf(*previous_);
        if (prevJointCount > 0) {
            ensurePoseCapacity(prevJointCount);
            for (std::size_t i = 0; i < prevJointCount; ++i) {
                previousSampled_[i] = JointTransform{};
            }
            if (sampleClip(*previous_, previousTimeSeconds_, previousSampled_)) {
                for (std::size_t i = 0; i < prevJointCount; ++i) {
                    previousPose_[i].translation = previousSampled_[i].translation;
                    previousPose_[i].rotation = previousSampled_[i].rotation;
                    previousPose_[i].scale = previousSampled_[i].scale;
                }
                blendPoses(previousPose_, currentPose_, blendWeight_, blendedPose_);
                return;
            }
        }
    }

    // No transition active: blendedPose = currentPose.
    for (std::size_t i = 0; i < jointCount; ++i) {
        blendedPose_[i] = currentPose_[i];
    }
}

void collectEvents(const AnimationClip& clip,
    const float previousTimeSeconds,
    const float currentTimeSeconds,
    const bool looping,
    std::pmr::vector<AnimationEvent>& outEvents)
{
    outEvents.clear();
    if (!looping || currentTimeSeconds >= previousTimeSeconds) {
        for (const auto& event : clip.events) {
            if (event.timeSeconds > previousTimeSeconds
                && event.timeSeconds <= currentTimeSeconds) {
                outEvents.push_back(event);
            }
        }
        return;
    }

    for (const auto& event : clip.events) {
        if (event.timeSeconds > previousTimeSeconds || event.timeSeconds <= currentTimeSeconds) {
            outEvents.push_back(event);
        }
    }
}

bool AnimationStateMachine::play(const AnimationClip& clip)
{
    if (clip.durationSeconds <= 0.0f || validateClipSampling(clip)) {
        return false;
    }
    current_ = &clip;
    previous_ = nullptr;
    currentTimeSeconds_ = 0.0f;
    previousTimeSeconds_ = 0.0f;
    transitionDurationSeconds_ = 0.0f;
    transitionElapsedSeconds_ = 0.0f;
    blendWeight_ = 1.0f;
    ensurePoseCapacity(jointCountOf(clip));
    sampleCurrentIntoPoses();
    return true;
}

bool AnimationStateMachine::transitionTo(const AnimationClip& clip, const float durationSeconds)
{
    if (clip.durationSeconds <= 0.0f || validateClipSampling(clip)) {
        return false;
    }
    previous_ = current_;
    previousTimeSeconds_ = currentTimeSeconds_;
    current_ = &clip;
    currentTimeSeconds_ = 0.0f;
    transitionDurationSeconds_ = std::max(0.0f, durationSeconds);
    transitionElapsedSeconds_ = 0.0f;
    blendWeight_ = transitionDurationSeconds_ <= 0.0f ? 1.0f : 0.0f;
    ensurePoseCapacity(jointCountOf(clip));
    if (previous_ != nullptr) {
        ensurePoseCapacity(jointCountOf(*previous_));
    }
    sampleCurrentIntoPoses();
    return true;
}

void AnimationStateMachine::advance(const float deltaSeconds)
{
    if (current_ == nullptr) {
        return;
    }

    const auto delta = std::max(0.0f, deltaSeconds);
    currentTimeSeconds_ += delta;
    if (current_->durationSeconds > 0.0f && currentTimeSeconds_ > current_->durationSeconds) {
        currentTimeSeconds_ = current_->durationSeconds;
    }

    if (transitionDurationSeconds_ > 0.0f && blendWeight_ < 1.0f) {
        transitionElapsedSeconds_ += delta;
        previousTimeSeconds_ += delta;
        if (previous_ != nullptr && previousTimeSeconds_ > previous_->durationSeconds) {
            previousTimeSeconds_ = previous_->durationSeconds;
        }
        blendWeight_ = std::min(1.0f, transitionElapsedSeconds_ / transitionDurationSeconds_);
        if (blendWeight_ >= 1.0f) {
            previous_ = nullptr;
        }
    }

    sampleCurrentIntoPoses();
}

const std::pmr::string& AnimationStateMachine::currentStateName() const
{
    static const std::pmr::string empty;
    return current_ == nullptr ? empty : current_->name;
}

float AnimationStateMachine::currentTimeSeconds() const
{
    return currentTimeSeconds_;
}

float AnimationStateMachine::blendWeight() const
{
    return blendWeight_;
}

} // namespace animation
