#pragma once

#include "renderer/scene/skin_mesh_resource.h"
#include "renderer/world/animation/animated_render_graph.h"
#include "renderer/world/animation/animated_render_object.h"
#include "renderer/world/animation/animated_render_state.h"
#include "renderer/world/animation/animation_intent_validation.h"
#include "renderer/world/proxy_render_runtime.h"

#include <stdexcept>

namespace arp::renderer {

struct AnimatedRenderRuntimeDesc {
    std::uint32_t contractVersion = 0;
    ProxyRenderRuntimeDesc proxies;
    renderer::RenderResourceRegistryDesc resources;
    std::uint32_t firstPoseResourceSlot = 0;
    std::size_t maxEventBatchesPerCommit = 0;
    std::size_t maxAnimatedObjectsPerCommit = 0, maxJointSamplesPerCommit = 0,
                maxJointsPerObject = 0;
    std::size_t maxParametersPerObject = 0, maxParameterAssignmentsPerCommit = 0;
    std::size_t maxRuntimeCpuBytes = 0, maxPlaybackCpuBytes = 0, maxPoseCpuBytes = 0;
    // Each quota bounds the aggregate workset, including accepted/candidate
    // overlap and references retained by packets. They are not per-frame limits.
    core::SharedPtr<core::CpuMemoryQuota> runtimeQuota, playbackQuota, poseQuota;
};

// Display-owned coordinator for RenderWorld. Resource publication slots
// for generated poses are reserved at initialization; callers can publish static
// immutable resources through this owner, never into its generated-pose range.
class AnimatedRenderRuntime final {
public:
    static const char* create(
        const AnimatedRenderRuntimeDesc& desc, core::UniquePtr<AnimatedRenderRuntime>& output)
    try {
        if (desc.contractVersion != 1 || !desc.proxies.maxObjects
            || desc.proxies.maxObjects > UINT32_MAX || !desc.proxies.maxEventsPerBatch
            || !desc.proxies.maxCommittedEvents || !desc.resources.maxResources
            || desc.resources.maxResources > UINT32_MAX || !desc.resources.maxVersions
            || !desc.resources.maxCpuBytes
            || desc.firstPoseResourceSlot >= desc.resources.maxResources
            || desc.proxies.maxObjects > desc.resources.maxResources - desc.firstPoseResourceSlot
            || !desc.maxEventBatchesPerCommit || !desc.maxAnimatedObjectsPerCommit
            || desc.maxAnimatedObjectsPerCommit > desc.proxies.maxObjects
            || !desc.maxJointSamplesPerCommit || !desc.maxJointsPerObject
            || desc.maxParametersPerObject > UINT32_MAX
            || !validQuota(desc.maxRuntimeCpuBytes, desc.runtimeQuota)
            || !validQuota(desc.maxPlaybackCpuBytes, desc.playbackQuota)
            || !validQuota(desc.maxPoseCpuBytes, desc.poseQuota))
            return "ANIMATED-RUNTIME-DESCRIPTOR";
        core::CpuMemoryQuotaScope scope(desc.runtimeQuota);
        auto next = core::makeUnique<AnimatedRenderRuntime>(ConstructionKey{}, desc);
        output = std::move(next);
        return nullptr;
    } catch (const std::bad_alloc&) {
        return "ANIMATED-RUNTIME-CPU-BUDGET";
    } catch (const std::length_error&) {
        return "ANIMATED-RUNTIME-DESCRIPTOR";
    }

    renderer::RenderResourceStatus registerCustomType(renderer::CustomRenderResourceType type)
    {
        requireOwner();
        return resources_.registerCustomType(type);
    }

    renderer::RenderResourceResult publishResource(
        renderer::RenderResourceId id, core::SharedPtr<const renderer::RenderResourceData> data)
    {
        requireOwner();
        if (reserved(id.slot))
            return {renderer::RenderResourceStatus::InvalidIdentity, {}};
        core::CpuMemoryQuotaScope scope(desc_.runtimeQuota);
        return resources_.publish(id, std::move(data));
    }

    renderer::RenderResourceStatus retireResource(renderer::RenderResourceId id)
    {
        requireOwner();
        if (reserved(id.slot))
            return renderer::RenderResourceStatus::InvalidIdentity;
        return resources_.retire(id);
    }

    void prepareState(AnimatedRenderState& state)
    {
        requireOwner();
        state.objects.reserve(desc_.proxies.maxObjects);
    }

    void resetState(AnimatedRenderState& state) noexcept
    {
        state.objects.clear();
        state.environment = {};
        state.stamp = {};
    }

    void prepareEvents(AnimatedRenderEvents& events)
    {
        requireOwner();
        events.records.reserve(desc_.proxies.maxEventsPerBatch);
    }

    void resetEvents(AnimatedRenderEvents& events) noexcept { events.records.clear(); }

    bool validateState(const AnimatedRenderState& state) const
    {
        if (!owned())
            return false;
        const auto valid = projectState(state);
        projectedState_.objects.clear();
        projectedState_.environment = {};
        return valid;
    }

    bool validateEvents(const AnimatedRenderEvents& events) const
    {
        if (!owned())
            return false;
        const auto valid = projectEvents(events);
        validationEvents_.records.clear();
        return valid;
    }

    bool commit(
        const AnimatedRenderState& state, core::ArrayView<const AnimatedRenderEvents> events)
    {
        requireOwner();
        discardCandidate();
        lastDiagnostic_ = nullptr;

        struct Cleanup {
            AnimatedRenderRuntime& self;

            ~Cleanup() { self.discardCandidate(); }
        } cleanup{*this};

        try {
            core::CpuMemoryQuotaScope scope(desc_.runtimeQuota);
            if (!projectState(state))
                return reject("ANIMATED-RUNTIME-STATE");
            if (events.size() > desc_.maxEventBatchesPerCommit)
                return reject("ANIMATED-RUNTIME-EVENT-BUDGET");
            std::size_t eventCount = inbox_.size();
            for (std::size_t i = 0; i < events.size(); ++i) {
                if (!projectEvents(events[i]))
                    return reject("ANIMATED-RUNTIME-EVENT");
                if (events[i].records.size() > desc_.proxies.maxCommittedEvents - eventCount)
                    return reject("ANIMATED-RUNTIME-INBOX-BUDGET");
                eventCount += events[i].records.size();
                auto& projected = projectedEvents_[i];
                copyStamp(events[i], projected);
                projected.records = validationEvents_.records;
            }
            validationEvents_.records.clear();
            for (std::size_t slot = 0; slot < slots_.size(); ++slot)
                intentCursors_[slot] = {
                    slots_[slot].id, slots_[slot].intent, bool(slots_[slot].player)};
            for (const auto& batch : events)
                for (const auto& event : batch.records) {
                    auto& cursor = intentCursors_[event.object.proxy.id.slot];
                    if (event.kind == RenderLifecycleKind::Created)
                        cursor = {event.object.proxy.id, {}, false};
                    if (event.kind == RenderLifecycleKind::Removed) {
                        cursor = {};
                        continue;
                    }
                    if (cursor.id != event.object.proxy.id || !advanceIntent(cursor, event.object))
                        return reject("ANIMATED-RUNTIME-EVENT-EPOCH");
                }
            for (const auto& object : state.objects) {
                auto& cursor = intentCursors_[object.proxy.id.slot];
                if (cursor.id == object.proxy.id && !advanceIntent(cursor, object))
                    return reject("ANIMATED-RUNTIME-EVENT-EPOCH");
            }
            std::size_t assignments = 0;
            const auto admitParameters = [&](const RenderAnimationState& intent, bool defaults) {
                if (!intent.parameters && !defaults)
                    return true;
                const auto count = intent.asset->controller().parameters.size();
                if (count > desc_.maxParametersPerObject
                    || count > desc_.maxParameterAssignmentsPerCommit - assignments)
                    return false;
                assignments += count;
                return true;
            };
            for (std::size_t slot = 0; slot < slots_.size(); ++slot)
                present_[slot] = bool(slots_[slot].intent.parameters);
            for (const auto& batch : events)
                for (const auto& event : batch.records)
                    if (event.object.animation) {
                        auto& changed = present_[event.object.proxy.id.slot];
                        if (!admitParameters(*event.object.animation, changed))
                            return reject("ANIMATED-RUNTIME-PARAMETER-BUDGET");
                        changed = bool(event.object.animation->parameters);
                    }
            for (const auto& object : state.objects)
                if (object.animation
                    && !admitParameters(*object.animation, present_[object.proxy.id.slot]))
                    return reject("ANIMATED-RUNTIME-PARAMETER-BUDGET");
            std::fill(present_.begin(), present_.end(), false);
            std::size_t animated = 0, joints = 0;
            // Workset validation precedes player evaluation and resource reservations.
            for (const auto& contribution : state.objects) {
                const auto slot = contribution.proxy.id.slot;
                present_[slot] = true;
                if (!contribution.animation)
                    continue;
                const auto& intent = *contribution.animation;
                const auto count = intent.asset->mesh().skeleton.jointCount();
                if (++animated > desc_.maxAnimatedObjectsPerCommit
                    || count > desc_.maxJointSamplesPerCommit - joints)
                    return reject("ANIMATED-RUNTIME-WORKSET-BUDGET");
                joints += count;
                if (versions_[slot] == UINT64_MAX)
                    return reject("ANIMATED-RUNTIME-POSE-VERSION");
            }
            for (const auto& contribution : state.objects) {
                if (!contribution.animation)
                    continue;
                const auto slot = contribution.proxy.id.slot;
                const auto& intent = *contribution.animation;
                auto& accepted = slots_[slot];
                const bool reuse = accepted.player && accepted.id == contribution.proxy.id
                    && intent.playbackEpoch == accepted.intent.playbackEpoch
                    && sameAsset(intent.asset, accepted.intent.asset);
                const RenderAnimationState* initial = reuse ? &accepted.intent : &intent;
                if (!reuse) {
                    bool found = false;
                    for (const auto& batch : events) {
                        for (const auto& event : batch.records)
                            if (matches(event.object, contribution)) {
                                initial = &*event.object.animation;
                                found = true;
                                break;
                            }
                        if (found)
                            break;
                    }
                }
                AnimatedRenderObject* player = accepted.player.get();
                if (!reuse) {
                    const auto& mesh =
                        std::get<renderer::SkinnedMeshProxy>(contribution.proxy.payload);
                    const auto* skin =
                        dynamic_cast<const renderer::SkinMeshResource*>(mesh.mesh.data.get());
                    AnimatedRenderObjectDesc objectDesc{1,
                        intent.startSimulationTime,
                        {1,
                            desc_.maxJointsPerObject,
                            desc_.maxPoseCpuBytes,
                            desc_.poseQuota,
                            skin->rig()},
                        desc_.maxPlaybackCpuBytes,
                        desc_.playbackQuota};
                    if (const auto* issue = AnimatedRenderObject::create(
                            intent.asset, objectDesc, replacements_[slot]))
                        return reject(issue);
                    player = replacements_[slot].get();
                }
                candidatePlayers_[slot] = player;
                if (const auto* issue = player->beginIntent(*initial, reuse))
                    return reject(issue);
                for (const auto& batch : events)
                    for (const auto& event : batch.records)
                        if (event.kind != RenderLifecycleKind::Removed
                            && matches(event.object, contribution))
                            if (const auto* issue = player->applyIntent(
                                    *event.object.animation, batch.simulationTime, event.action))
                                return reject(issue);
                if (const auto* issue = player->applyIntent(intent, state.stamp.simulationTime))
                    return reject(issue);
                if (const auto* issue = player->finishIntent())
                    return reject(issue);
                publications_.push_back(
                    {{std::uint32_t(desc_.firstPoseResourceSlot + slot), 1, versions_[slot] + 1},
                        player->initialDisplayPose()});
            }
            const auto resourceStatus =
                resources_.prepareBatch({publications_.data(), publications_.size()}, leases_);
            if (resourceStatus != renderer::RenderResourceStatus::Success) {
                lastResourceStatus_ = resourceStatus;
                return reject("ANIMATED-RUNTIME-RESOURCE-PREPARATION");
            }
            resourceCandidate_ = true;
            std::size_t poseIndex = 0;
            for (std::size_t i = 0; i < state.objects.size(); ++i)
                if (state.objects[i].animation)
                    std::get<renderer::SkinnedMeshProxy>(projectedState_.objects[i].payload).pose =
                        leases_[poseIndex++];
            if (!solveStateAttachments(state))
                return reject("ANIMATED-RUNTIME-ATTACHMENT");
            if (!proxies_.prepare(projectedState_,
                    {projectedEvents_.data(), events.size()},
                    renderer::RenderResourceValidation::PreparedOrPublished))
                return reject("ANIMATED-RUNTIME-PROXY-PREPARATION");
            // All capacity/domain failures precede this same-owner no-fail commit
            // sequence. No drawing, callbacks or external mutation may interleave.
            if (!resources_.commitPrepared() || !proxies_.commitPrepared())
                throw core::DiagnosticError("ANIMATED-RUNTIME-COMMIT-INVARIANT");
            resourceCandidate_ = false;
            for (const auto& contribution : state.objects) {
                const auto slot = contribution.proxy.id.slot;
                auto& accepted = slots_[slot];
                if (contribution.animation) {
                    if (!candidatePlayers_[slot]->commitPrepared())
                        throw core::DiagnosticError("ANIMATED-RUNTIME-PLAYER-INVARIANT");
                    if (replacements_[slot])
                        accepted.player = std::move(replacements_[slot]);
                    accepted.id = contribution.proxy.id;
                    accepted.intent = *contribution.animation;
                    ++versions_[slot];
                } else
                    retirePlayer(slot, accepted.id == contribution.proxy.id);
                accepted.id = contribution.proxy.id;
                accepted.attachment = contribution.attachment;
            }
            for (std::size_t slot = 0; slot < slots_.size(); ++slot)
                if (!present_[slot])
                    retirePlayer(slot);
            attachmentOrder_.clear();
            for (const auto index : graph_.order())
                attachmentOrder_.push_back(state.objects[index].proxy.id.slot);
            for (const auto& batch : events)
                inbox_.insert(inbox_.end(), batch.records.begin(), batch.records.end());
            lastResourceStatus_ = renderer::RenderResourceStatus::Success;
            return true;
        } catch (const std::bad_alloc&) {
            return reject("ANIMATED-RUNTIME-CPU-BUDGET");
        }
    }

    void updateDisplay(double delta, const RenderStamp& committed)
    {
        requireOwner();
        if (!std::isfinite(delta) || delta < 0)
            throw core::DiagnosticError("ANIMATED-RUNTIME-DISPLAY-CLOCK");

        lastDisplayDiagnostic_ = nullptr;
        lastDisplayResourceStatus_ = renderer::RenderResourceStatus::Success;
        const auto displayReject = [&](const char* issue) {
            lastDisplayDiagnostic_ = issue;
        };

        struct Cleanup {
            AnimatedRenderRuntime& self;

            ~Cleanup() { self.discardDisplayCandidate(); }
        } cleanup{*this};

        try {
            core::CpuMemoryQuotaScope scope(desc_.runtimeQuota);
            std::fill(indices_.begin(), indices_.end(), SIZE_MAX);
            for (std::size_t slot = 0; slot < slots_.size(); ++slot) {
                auto* player = slots_[slot].player.get();
                if (!player || !player->needsDisplaySample(delta))
                    continue;
                if (versions_[slot] == UINT64_MAX) {
                    displayReject("ANIMATED-RUNTIME-POSE-VERSION");
                    return;
                }
                if (const auto* issue = player->prepareDisplay(delta)) {
                    displayReject(issue);
                    return;
                }
                publications_.push_back(
                    {{std::uint32_t(desc_.firstPoseResourceSlot + slot), 1, versions_[slot] + 1},
                        player->candidateDisplayPose()});
                const auto* current = proxies_.findProxy(slots_[slot].id);
                if (!current)
                    throw core::DiagnosticError("ANIMATED-RUNTIME-DISPLAY-IDENTITY");
                indices_[slot] = displayOverrides_.size();
                displayOverrides_.push_back({slots_[slot].id, {}, current->payload});
            }
            if (!publications_.empty()) {
                const auto status =
                    resources_.prepareBatch({publications_.data(), publications_.size()}, leases_);
                if (status != renderer::RenderResourceStatus::Success) {
                    lastDisplayResourceStatus_ = status;
                    displayReject("ANIMATED-RUNTIME-DISPLAY-RESOURCES");
                    return;
                }
                resourceCandidate_ = true;
                for (std::size_t i = 0; i < displayOverrides_.size(); ++i)
                    std::get<renderer::SkinnedMeshProxy>(*displayOverrides_[i].payload).pose =
                        leases_[i];
            }
            if (!solveDisplayAttachments(delta)) {
                displayReject("ANIMATED-RUNTIME-DISPLAY-ATTACHMENT");
                return;
            }
            if (!proxies_.prepareDisplay(delta,
                    committed,
                    {displayOverrides_.data(), displayOverrides_.size()},
                    renderer::RenderResourceValidation::PreparedOrPublished)) {
                displayReject("ANIMATED-RUNTIME-DISPLAY-PROXIES");
                return;
            }
            if ((resourceCandidate_ && !resources_.commitPrepared())
                || !proxies_.commitDisplayPrepared())
                throw core::DiagnosticError("ANIMATED-RUNTIME-DISPLAY-COMMIT-INVARIANT");
            resourceCandidate_ = false;
            for (const auto& publication : publications_) {
                const auto slot = publication.id.slot - desc_.firstPoseResourceSlot;
                slots_[slot].player->commitDisplay();
                ++versions_[slot];
            }
        } catch (const std::bad_alloc&) {
            displayReject("ANIMATED-RUNTIME-DISPLAY-CPU-BUDGET");
        }
    }

    const renderer::RenderScene& renderScene() const
    {
        requireOwner();
        return proxies_.renderScene();
    }

    const AnimatedRenderObject* findAnimation(RenderWorldObjectId id) const
    {
        requireOwner();
        if (!id.valid() || id.slot >= slots_.size() || slots_[id.slot].id != id)
            return nullptr;
        return slots_[id.slot].player.get();
    }

    core::ArrayView<const AnimatedRenderLifecycleEvent> lifecycleEvents() const
    {
        requireOwner();
        return {inbox_.data(), inbox_.size()};
    }

    void acknowledgeLifecycleEvents(std::size_t count)
    {
        requireOwner();
        if (count > inbox_.size())
            throw core::DiagnosticError("ANIMATED-RUNTIME-EVENT-PREFIX");
        proxies_.acknowledgeLifecycleEvents(count);
        inbox_.erase(inbox_.begin(), inbox_.begin() + count);
    }

    const char* lastDiagnostic() const
    {
        requireOwner();
        return lastDiagnostic_;
    }

    renderer::RenderResourceStatus lastResourceStatus() const
    {
        requireOwner();
        return lastResourceStatus_;
    }

    const char* lastDisplayDiagnostic() const
    {
        requireOwner();
        return lastDisplayDiagnostic_;
    }

    renderer::RenderResourceStatus lastDisplayResourceStatus() const
    {
        requireOwner();
        return lastDisplayResourceStatus_;
    }

    double displaySeconds() const
    {
        requireOwner();
        return proxies_.displaySeconds();
    }

    std::uint64_t displayFrames() const
    {
        requireOwner();
        return proxies_.displayFrames();
    }

    class ConstructionKey {
        friend class AnimatedRenderRuntime;
        ConstructionKey() = default;
    };

    AnimatedRenderRuntime(ConstructionKey, const AnimatedRenderRuntimeDesc& desc)
        : desc_(desc), resources_(desc.resources), proxies_(desc.proxies, &resources_),
          graph_(desc.proxies.maxObjects)
    {
        slots_.resize(desc.proxies.maxObjects);
        intentCursors_.resize(desc.proxies.maxObjects);
        replacements_.resize(desc.proxies.maxObjects);
        candidatePlayers_.resize(desc.proxies.maxObjects);
        versions_.resize(desc.proxies.maxObjects);
        present_.resize(desc.proxies.maxObjects);
        publications_.reserve(desc.proxies.maxObjects);
        leases_.reserve(desc.proxies.maxObjects);
        displayOverrides_.reserve(desc.proxies.maxObjects);
        indices_.resize(desc.proxies.maxObjects);
        attachmentOrder_.reserve(desc.proxies.maxObjects);
        sampledProperties_.resize(desc.proxies.maxObjects);
        projectedState_.objects.reserve(desc.proxies.maxObjects);
        projectedEvents_.resize(desc.maxEventBatchesPerCommit);
        for (auto& event : projectedEvents_)
            proxies_.prepareEvents(event);
        proxies_.prepareEvents(validationEvents_);
        inbox_.reserve(desc.proxies.maxCommittedEvents);
    }

private:
    // Public validation releases every temporary lease before returning. Commit
    // uses the same bounded projection and retains it only within its candidate.
    bool projectState(const AnimatedRenderState& state) const
    {
        projectedState_.objects.clear();
        projectedState_.environment = {};
        if (!std::isfinite(state.stamp.simulationTime) || state.stamp.simulationTime < 0
            || state.objects.size() > desc_.proxies.maxObjects)
            return false;
        projectedState_.stamp = state.stamp;
        projectedState_.environment = state.environment;
        for (const auto& object : state.objects) {
            if (!validAnimation(object, state.stamp.simulationTime))
                return false;
            if (object.animation && object.proxy.id.valid() && object.proxy.id.slot < slots_.size()
                && !validEpoch(object))
                return false;
            projectedState_.objects.push_back(object.proxy);
        }
        return proxies_.validateState(projectedState_) && graph_.prepare(state);
    }

    static bool solveAttachment(const AnimatedRenderProxyState::Attachment& link,
        const renderer::ProxyProperties& parent,
        const core::Mat4& joint,
        renderer::ProxyProperties& child)
    {
        child.worldTransform =
            core::multiply(core::multiply(parent.worldTransform, joint), link.localTransform);
        return core::tryTransformAffineBounds(child.worldTransform,
            link.localBoundsMin,
            link.localBoundsMax,
            child.boundsMin,
            child.boundsMax);
    }

    bool solveStateAttachments(const AnimatedRenderState& state)
    {
        for (const auto index : graph_.order()) {
            const auto& object = state.objects[index];
            const auto slot = object.proxy.id.slot;
            auto properties = proxies_.initialProperties(object.proxy, state.stamp.simulationTime);
            if (object.attachment) {
                const auto& link = *object.attachment;
                const auto joint = link.joint
                    ? candidatePlayers_[link.parent.slot]->jointModelMatrix(*link.joint, true)
                    : core::Mat4::identity();
                if (!solveAttachment(link, sampledProperties_[link.parent.slot], joint, properties))
                    return false;
                projectedState_.objects[index].properties = properties;
                projectedState_.objects[index].positionMode = RenderPositionMode::Snap;
            }
            sampledProperties_[slot] = properties;
        }
        return true;
    }

    bool solveDisplayAttachments(double delta)
    {
        for (const auto slot : attachmentOrder_) {
            const auto& object = slots_[slot];
            auto properties = proxies_.sampleDisplayProperties(object.id, delta);
            if (object.attachment) {
                const auto& link = *object.attachment;
                const auto joint = link.joint
                    ? slots_[link.parent.slot].player->jointModelMatrix(*link.joint, false)
                    : core::Mat4::identity();
                if (!solveAttachment(link, sampledProperties_[link.parent.slot], joint, properties))
                    return false;
                const auto* current = proxies_.findProxy(object.id);
                const auto sameVector = [](core::Vec3 a, core::Vec3 b) {
                    return a.x == b.x && a.y == b.y && a.z == b.z;
                };
                if (indices_[slot] != SIZE_MAX)
                    displayOverrides_[indices_[slot]].properties = properties;
                else if (current->properties.worldTransform.m != properties.worldTransform.m
                    || !sameVector(current->properties.boundsMin, properties.boundsMin)
                    || !sameVector(current->properties.boundsMax, properties.boundsMax)) {
                    indices_[slot] = displayOverrides_.size();
                    displayOverrides_.push_back({object.id, properties, {}});
                }
            }
            sampledProperties_[slot] = properties;
        }
        return true;
    }

    bool projectEvents(const AnimatedRenderEvents& events) const
    {
        validationEvents_.records.clear();
        if (!std::isfinite(events.simulationTime) || events.simulationTime < 0
            || events.records.size() > desc_.proxies.maxEventsPerBatch)
            return false;
        copyStamp(events, validationEvents_);
        for (const auto& event : events.records) {
            if (!validAnimation(event.object, events.simulationTime)
                || (event.action
                    && (event.kind != RenderLifecycleKind::Updated
                        || !AnimationIntentValidation::validAction(event.object, *event.action))))
                return false;
            validationEvents_.records.push_back({event.kind, event.object.proxy});
        }
        return proxies_.validateEvents(validationEvents_);
    }

    static bool validQuota(std::size_t bytes, const core::SharedPtr<core::CpuMemoryQuota>& quota)
    {
        return bytes && quota && quota->limitBytes() == bytes;
    }

    static bool sameAsset(const core::SharedPtr<const animation::AnimatorPlaybackAsset>& a,
        const core::SharedPtr<const animation::AnimatorPlaybackAsset>& b)
    {
        return a == b && !a.owner_before(b) && !b.owner_before(a);
    }

    struct IntentCursor {
        RenderWorldObjectId id;
        RenderAnimationState intent;
        bool animated = false;
    };

    static bool advanceIntent(IntentCursor& cursor, const AnimatedRenderProxyState& object)
    {
        if (object.animation) {
            if (!AnimationIntentContract::validSuccessor(
                    cursor.intent, cursor.animated, *object.animation))
                return false;
            cursor.intent = *object.animation;
        }
        cursor.animated = bool(object.animation);
        return true;
    }

    static bool matches(
        const AnimatedRenderProxyState& event, const AnimatedRenderProxyState& final)
    {
        return event.proxy.id == final.proxy.id && event.animation && final.animation
            && event.animation->playbackEpoch == final.animation->playbackEpoch
            && event.animation->startSimulationTime == final.animation->startSimulationTime
            && sameAsset(event.animation->asset, final.animation->asset);
    }

    bool validEpoch(const AnimatedRenderProxyState& object) const
    {
        const auto& accepted = slots_[object.proxy.id.slot];
        if (!accepted.intent.playbackEpoch || accepted.id != object.proxy.id)
            return true;
        const auto& intent = *object.animation;
        return intent.playbackEpoch > accepted.intent.playbackEpoch
            || (intent.playbackEpoch == accepted.intent.playbackEpoch && accepted.player
                && sameAsset(intent.asset, accepted.intent.asset)
                && intent.startSimulationTime == accepted.intent.startSimulationTime);
    }

    bool validAnimation(const AnimatedRenderProxyState& object, double time) const
    {
        if (!AnimationIntentValidation::valid(object, time))
            return false;
        return !object.animation
            || (object.animation->asset->mesh().skeleton.jointCount() <= desc_.maxJointsPerObject
                && object.animation->asset->controller().parameters.size()
                    <= desc_.maxParametersPerObject);
    }

    static void copyStamp(const AnimatedRenderEvents& source, RenderEvents& target)
    {
        target.epoch = source.epoch;
        target.firstSequence = source.firstSequence;
        target.lastSequence = source.lastSequence;
        target.tick = source.tick;
        target.simulationTime = source.simulationTime;
    }

    bool reserved(std::uint32_t slot) const
    {
        return slot >= desc_.firstPoseResourceSlot
            && std::size_t(slot - desc_.firstPoseResourceSlot) < desc_.proxies.maxObjects;
    }

    bool owned() const noexcept { return owner_ == std::this_thread::get_id(); }

    void requireOwner() const
    {
        if (!owned())
            throw core::DiagnosticError("ANIMATED-RUNTIME-WRONG-THREAD");
    }

    bool reject(const char* issue)
    {
        lastDiagnostic_ = issue;
        return false;
    }

    void retirePlayer(std::size_t slot, bool keepEpoch = false)
    {
        auto& accepted = slots_[slot];
        if (accepted.player) {
            const auto result = resources_.retire(
                {std::uint32_t(desc_.firstPoseResourceSlot + slot), 1, versions_[slot]});
            if (result != renderer::RenderResourceStatus::Success)
                throw core::DiagnosticError("ANIMATED-RUNTIME-RETIRE-INVARIANT");
            accepted.player.reset();
        }
        if (keepEpoch)
            accepted.intent.asset.reset();
        else
            accepted = {};
    }

    void discardCandidate() noexcept
    {
        // candidatePlayers_ may refer to replacements_, so discard before free.
        for (auto*& player : candidatePlayers_) {
            if (player)
                player->discardPrepared();
            player = nullptr;
        }
        for (auto& replacement : replacements_)
            replacement.reset();
        proxies_.discardPrepared();
        if (resourceCandidate_)
            resources_.discardPrepared();
        resourceCandidate_ = false;
        projectedState_.objects.clear();
        projectedState_.environment = {};
        for (auto& events : projectedEvents_)
            events.records.clear();
        validationEvents_.records.clear();
        for (auto& cursor : intentCursors_)
            cursor = {};
        publications_.clear();
        leases_.clear();
        resources_.collect(); // CPU metadata only; never RHI completion.
    }

    void discardDisplayCandidate() noexcept
    {
        for (auto& slot : slots_)
            if (slot.player)
                slot.player->discardDisplay();
        proxies_.discardPrepared();
        if (resourceCandidate_)
            resources_.discardPrepared();
        resourceCandidate_ = false;
        publications_.clear();
        leases_.clear();
        displayOverrides_.clear();
        resources_.collect();
    }

    struct Slot {
        RenderWorldObjectId id;
        RenderAnimationState intent;
        std::optional<AnimatedRenderProxyState::Attachment> attachment;
        core::UniquePtr<AnimatedRenderObject> player;
    };

    AnimatedRenderRuntimeDesc desc_;
    renderer::RenderResourceRegistry resources_;
    ProxyRenderRuntime proxies_;
    core::pmr::Vector<Slot> slots_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<IntentCursor> intentCursors_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<core::UniquePtr<AnimatedRenderObject>> replacements_{
        &core::defaultCpuMemoryResource()};
    core::pmr::Vector<AnimatedRenderObject*> candidatePlayers_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<std::uint64_t> versions_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<std::uint8_t> present_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<renderer::RenderResourcePublication> publications_{
        &core::defaultCpuMemoryResource()};
    core::pmr::Vector<renderer::RenderResourceLease> leases_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<RenderDisplayOverride> displayOverrides_{&core::defaultCpuMemoryResource()};
    mutable AnimatedRenderGraph graph_;
    mutable core::pmr::Vector<std::size_t> indices_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<std::size_t> attachmentOrder_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<renderer::ProxyProperties> sampledProperties_{
        &core::defaultCpuMemoryResource()};
    mutable RenderState projectedState_;
    mutable RenderEvents validationEvents_;
    core::pmr::Vector<RenderEvents> projectedEvents_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<AnimatedRenderLifecycleEvent> inbox_{&core::defaultCpuMemoryResource()};
    const char* lastDiagnostic_ = nullptr;
    const char* lastDisplayDiagnostic_ = nullptr;
    renderer::RenderResourceStatus lastDisplayResourceStatus_ =
        renderer::RenderResourceStatus::Success;
    renderer::RenderResourceStatus lastResourceStatus_ = renderer::RenderResourceStatus::Success;
    bool resourceCandidate_ = false;
    std::thread::id owner_ = std::this_thread::get_id();
};
} // namespace arp::renderer
