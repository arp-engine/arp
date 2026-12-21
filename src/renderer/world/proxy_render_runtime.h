#pragma once

#include "renderer/world/render_state.h"

#include <cmath>

namespace arp::renderer {

struct ProxyRenderRuntimeDesc {
    std::size_t maxObjects = 0, maxEventsPerBatch = 0, maxCommittedEvents = 0;
};

// Owning display-stage edits, resolved before one scene transaction. An absent
// field retains the sampled properties/current payload. Properties carry no
// render identity; the runtime assigns the exact live generation.
struct RenderDisplayOverride {
    RenderWorldObjectId id;
    std::optional<renderer::ProxyProperties> properties;
    std::optional<renderer::RenderProxyPayload> payload;
};

// Default value-state runtime for already solved domain contributions. Domain
// players consume the retained lifecycle inbox on this same display owner.
// Translation playback only traverses two committed endpoints. Its display
// clock stops at the newest known endpoint and never predicts simulation.
// Animation/action/effect event semantics belong to their domain adapters.
class ProxyRenderRuntime final {
public:
    explicit ProxyRenderRuntime(
        ProxyRenderRuntimeDesc desc, renderer::RenderResourceRegistry* resources = nullptr)
        : desc_(desc), scene_(desc.maxObjects, resources), batch_(desc.maxObjects)
    {
        if (!desc.maxObjects || !desc.maxEventsPerBatch || !desc.maxCommittedEvents)
            throw core::DiagnosticError("PROXY-PRESENTATION-BUDGET");
        slots_.resize(desc.maxObjects);
        scratch_.resize(desc.maxObjects);
        lifecycle_.resize(desc.maxObjects);
        stagedLifecycle_.resize(desc.maxObjects);
        present_.resize(desc.maxObjects);
        overrideIndices_.resize(desc.maxObjects);
        inbox_.reserve(desc.maxCommittedEvents);
        stagedInbox_.reserve(desc.maxCommittedEvents);
    }

    void prepareState(RenderState& state) { state.objects.reserve(desc_.maxObjects); }

    void resetState(RenderState& state) noexcept
    {
        state.objects.clear();
        state.environment = {};
        state.stamp = {};
    }

    void prepareEvents(RenderEvents& events) { events.records.reserve(desc_.maxEventsPerBatch); }

    void resetEvents(RenderEvents& events) noexcept { events.records.clear(); }

    bool validateState(const RenderState& state,
        renderer::RenderResourceValidation validation =
            renderer::RenderResourceValidation::Published) const
    {
        if (owner_ != std::this_thread::get_id())
            return false;
        if (scene_.validateEnvironment(state.environment, validation)
            != renderer::RenderSceneStatus::Success)
            return false;
        if (state.objects.size() > desc_.maxObjects)
            return false;
        std::fill(present_.begin(), present_.end(), false);
        for (const auto& object : state.objects) {
            if (!validObject(object, validation) || present_[object.id.slot])
                return false;
            present_[object.id.slot] = true;
        }
        return true;
    }

    bool validateEvents(const RenderEvents& events,
        renderer::RenderResourceValidation validation =
            renderer::RenderResourceValidation::Published) const
    {
        if (owner_ != std::this_thread::get_id())
            return false;
        if (events.records.empty() || events.records.size() > desc_.maxEventsPerBatch
            || events.lastSequence < events.firstSequence
            || events.lastSequence - events.firstSequence != events.records.size() - 1)
            return false;
        for (const auto& event : events.records)
            if ((event.kind != RenderLifecycleKind::Created
                    && event.kind != RenderLifecycleKind::Removed
                    && event.kind != RenderLifecycleKind::Updated)
                || !validObject(event.object, validation))
                return false;
        return true;
    }

    bool commit(const RenderState& state, core::ArrayView<const RenderEvents> events)
    {
        if (!prepare(state, events))
            return false;
        if (commitPrepared())
            return true;
        discardPrepared();
        return false;
    }

    // Compose domain players and reserved resource versions with the same
    // lifecycle/interpolation transaction. Inputs are copied before return;
    // neither a mailbox slot nor an event batch is borrowed by the candidate.
    // Publish reserved versions before commitPrepared(), on this same owner.
    bool prepare(const RenderState& state,
        core::ArrayView<const RenderEvents> events,
        renderer::RenderResourceValidation validation =
            renderer::RenderResourceValidation::Published)
    {
        requireOwner();
        discardPrepared();

        struct ReleaseCandidate {
            ProxyRenderRuntime& runtime;
            bool keep = false;

            ~ReleaseCandidate()
            {
                if (!keep)
                    runtime.discardPrepared();
            }
        } release{*this};

        if (state.objects.size() > desc_.maxObjects)
            return false;
        if (!std::isfinite(state.stamp.simulationTime)
            || state.stamp.simulationTime < simulationSeconds_ || scene_.revision() == UINT64_MAX)
            return false;
        std::size_t count = inbox_.size();
        stagedLifecycle_ = lifecycle_;
        for (const auto& batch : events) {
            if (!validateEvents(batch, validation)
                || batch.records.size() > desc_.maxCommittedEvents - count)
                return false;
            count += batch.records.size();
            for (const auto& event : batch.records) {
                const auto id = event.object.id;
                auto& life = stagedLifecycle_[id.slot];
                if (event.kind == RenderLifecycleKind::Created) {
                    if (life.active || id.generation <= life.generation)
                        return false;
                    life = {id.generation, true};
                } else {
                    if (!life.active || id.generation != life.generation)
                        return false;
                    if (event.kind == RenderLifecycleKind::Removed)
                        life.active = false;
                }
            }
        }
        stagedInterpolations_ = 0;
        batch_.upserts.clear();
        batch_.removals.clear();
        batch_.revision = scene_.revision() + 1;
        batch_.environment = state.environment;
        std::fill(present_.begin(), present_.end(), false);
        for (const auto& object : state.objects) {
            const auto id = object.id;
            if (!validPresentation(object) || present_[id.slot])
                return false;
            const auto& life = stagedLifecycle_[id.slot];
            if (!life.active || life.generation != id.generation)
                return false;
            const auto& previous = slots_[id.slot];
            auto& slot = scratch_[id.slot];
            const bool replaced = !previous.active || previous.presentation != id;
            slot.render = previous.render;
            if (replaced) {
                if (slot.render.generation == UINT32_MAX)
                    return false;
                if (previous.active)
                    batch_.removals.push_back(slot.render);
                slot.render = {id.slot, slot.render.generation + 1};
            }
            slot.active = true;
            slot.presentation = id;
            auto properties = object.properties;
            properties.id = slot.render;
            slot.start = translation(previous.target.worldTransform);
            slot.duration = state.stamp.simulationTime - simulationSeconds_;
            slot.elapsed = 0;
            slot.interpolating = !replaced && object.positionMode == RenderPositionMode::Interpolate
                && previous.positionMode == RenderPositionMode::Interpolate
                && previous.motionEpoch == object.motionEpoch && slot.duration > 0
                && !samePosition(slot.start, translation(properties.worldTransform));
            slot.target = properties;
            slot.positionMode = object.positionMode;
            slot.motionEpoch = object.motionEpoch;
            if (slot.interpolating) {
                // Scene preparation validates the environment and the actual
                // batch. Only interpolation replaces the original endpoint.
                if (scene_.validateProxy({properties, object.payload}, validation)
                    != renderer::RenderSceneStatus::Success)
                    return false;
                ++stagedInterpolations_;
                properties = sample(slot, 0);
            }
            batch_.upserts.push_back({properties, object.payload});
            present_[id.slot] = true;
        }
        for (std::size_t i = 0; i < slots_.size(); ++i) {
            if (stagedLifecycle_[i].active != bool(present_[i]))
                return false;
            if (!present_[i]) {
                if (slots_[i].active)
                    batch_.removals.push_back(slots_[i].render);
                // Inactive slots retain only the committed render generation.
                scratch_[i].render = slots_[i].render;
                scratch_[i].active = false;
            }
        }
        const auto status = scene_.prepare(batch_, validation);
        if (status != renderer::RenderSceneStatus::Success) {
            // Invalid input previously failed before scene preparation. Keep
            // the previous status unless the sampled scene itself failed.
            if (validateState(state, validation))
                lastSceneStatus_ = status;
            return false;
        }
        lastSceneStatus_ = status;
        for (const auto& batch : events)
            stagedInbox_.insert(stagedInbox_.end(), batch.records.begin(), batch.records.end());
        preparedSimulationSeconds_ = state.stamp.simulationTime;
        preparedRevision_ = batch_.revision;
        prepared_ = true;
        release.keep = true;
        return true;
    }

    bool hasPrepared() const noexcept
    {
        return owner_ == std::this_thread::get_id() && prepared_ && scene_.hasPrepared();
    }

    bool commitPrepared()
    {
        requireOwner();
        if (!hasPrepared() || scene_.revision() + 1 != preparedRevision_)
            return false;
        if (!scene_.commitPrepared()) {
            lastSceneStatus_ = renderer::RenderSceneStatus::InvalidResource;
            return false;
        }
        // All capacity, identity, resource and lifecycle checks precede this
        // point. Reserved value copies and swaps cannot allocate or fail.
        inbox_.insert(inbox_.end(), stagedInbox_.begin(), stagedInbox_.end());
        slots_.swap(scratch_);
        interpolations_ = stagedInterpolations_;
        lifecycle_.swap(stagedLifecycle_);
        simulationSeconds_ = preparedSimulationSeconds_;
        lastSceneStatus_ = renderer::RenderSceneStatus::Success;
        discardPrepared();
        return true;
    }

    void discardPrepared() noexcept
    {
        if (owner_ != std::this_thread::get_id())
            return;
        scene_.discardPrepared();
        prepared_ = false;
        displayPrepared_ = false;
        preparedDisplayDelta_ = 0;
        preparedRevision_ = 0;
        preparedSimulationSeconds_ = 0;
        stagedInbox_.clear();
        batch_.upserts.clear();
        batch_.removals.clear();
        batch_.environment.reset();
    }

    void updateDisplay(double delta, const RenderStamp& committed)
    {
        if (prepareDisplay(delta, committed) && !commitDisplayPrepared())
            discardPrepared();
    }

    // Domain pose/attachment owners reserve resources before this call and
    // publish them before commitDisplayPrepared(). No callbacks can interleave.
    bool prepareDisplay(double delta,
        const RenderStamp& committed,
        core::ArrayView<const RenderDisplayOverride> overrides = {},
        renderer::RenderResourceValidation validation =
            renderer::RenderResourceValidation::Published)
    {
        requireOwner();
        if (prepared_ || displayPrepared_)
            throw core::DiagnosticError("PROXY-PRESENTATION-PREPARATION-PENDING");
        if (!std::isfinite(delta) || delta < 0 || !std::isfinite(displaySeconds_ + delta)
            || !std::isfinite(committed.simulationTime)
            || committed.simulationTime != simulationSeconds_)
            throw core::DiagnosticError("PROXY-PRESENTATION-DISPLAY-CLOCK");

        struct Cleanup {
            ProxyRenderRuntime& self;
            bool keep = false;

            ~Cleanup()
            {
                if (!keep)
                    self.discardPrepared();
            }
        } cleanup{*this};

        lastSceneStatus_ = renderer::RenderSceneStatus::Success;
        if (overrides.size() > slots_.size()) {
            lastSceneStatus_ = renderer::RenderSceneStatus::CapacityExceeded;
            return false;
        }
        preparedDisplayDelta_ = delta;
        preparedDisplayRevision_ = scene_.revision();
        // Clock-only commits must not swap in a discarded scratch candidate.
        if (overrides.empty() && (!interpolations_ || delta == 0)) {
            displayPrepared_ = true;
            cleanup.keep = true;
            return true;
        }
        std::fill(present_.begin(), present_.end(), false);
        std::size_t changeIndex = 0;
        for (const auto& change : overrides) {
            if (!change.id.valid() || change.id.slot >= slots_.size()
                || !slots_[change.id.slot].active
                || slots_[change.id.slot].presentation != change.id || present_[change.id.slot]
                || (change.properties && change.properties->id.valid())) {
                lastSceneStatus_ = renderer::RenderSceneStatus::InvalidIdentity;
                return false;
            }
            present_[change.id.slot] = true;
            overrideIndices_[change.id.slot] = changeIndex++;
        }
        scratch_ = slots_;
        stagedInterpolations_ = interpolations_;
        batch_.upserts.clear();
        batch_.removals.clear();
        batch_.environment.reset();
        for (auto& slot : scratch_) {
            if (!slot.active
                || ((!slot.interpolating || delta == 0) && !present_[slot.presentation.slot]))
                continue;
            if (slot.interpolating)
                slot.elapsed += std::min(delta, slot.duration - slot.elapsed);
            const auto* current = scene_.find(slot.render);
            if (!current)
                throw core::DiagnosticError("PROXY-PRESENTATION-RENDER-IDENTITY");
            batch_.upserts.push_back(
                {slot.interpolating ? sample(slot, slot.elapsed / slot.duration)
                                    : current->properties,
                    current->payload});
            if (present_[slot.presentation.slot]) {
                const auto& change = overrides[overrideIndices_[slot.presentation.slot]];
                auto& next = batch_.upserts.back();
                if (change.properties) {
                    next.properties = *change.properties;
                    next.properties.id = slot.render;
                }
                if (change.payload)
                    next.payload = *change.payload;
            }
            if (slot.interpolating && slot.elapsed >= slot.duration) {
                slot.interpolating = false;
                --stagedInterpolations_;
            }
        }
        if (!batch_.upserts.empty()) {
            if (scene_.revision() == UINT64_MAX) {
                lastSceneStatus_ = renderer::RenderSceneStatus::InvalidRevision;
                return false;
            }
            batch_.revision = scene_.revision() + 1;
            lastSceneStatus_ = scene_.prepare(batch_, validation);
            if (lastSceneStatus_ != renderer::RenderSceneStatus::Success)
                return false;
        }
        displayPrepared_ = true;
        cleanup.keep = true;
        return true;
    }

    bool commitDisplayPrepared()
    {
        requireOwner();
        if (!displayPrepared_ || scene_.revision() != preparedDisplayRevision_)
            return false;
        if (!batch_.upserts.empty()) {
            if (!scene_.commitPrepared()) {
                lastSceneStatus_ = renderer::RenderSceneStatus::InvalidResource;
                return false;
            }
            slots_.swap(scratch_);
            interpolations_ = stagedInterpolations_;
        }
        displaySeconds_ += preparedDisplayDelta_;
        ++displayFrames_;
        discardPrepared();
        return true;
    }

    core::ArrayView<const RenderLifecycleEvent> lifecycleEvents() const
    {
        requireOwner();
        return {inbox_.data(), inbox_.size()};
    }

    void acknowledgeLifecycleEvents(std::size_t count)
    {
        requireOwner();
        if (count > inbox_.size())
            throw core::DiagnosticError("PROXY-PRESENTATION-EVENT-PREFIX");
        inbox_.erase(inbox_.begin(), inbox_.begin() + count);
    }

    renderer::RenderScene& renderScene()
    {
        requireOwner();
        return scene_;
    }

    const renderer::RenderProxy* findProxy(RenderWorldObjectId id) const
    {
        requireOwner();
        if (!id.valid() || id.slot >= slots_.size() || !slots_[id.slot].active
            || slots_[id.slot].presentation != id)
            return nullptr;
        return scene_.find(slots_[id.slot].render);
    }

    renderer::ProxyProperties sampleDisplayProperties(RenderWorldObjectId id, double delta) const
    {
        const auto* proxy = findProxy(id);
        if (!proxy || !std::isfinite(delta) || delta < 0)
            throw core::DiagnosticError("PROXY-PRESENTATION-DISPLAY-SAMPLE");
        const auto& slot = slots_[id.slot];
        auto result = slot.interpolating
            ? sample(slot,
                  (slot.elapsed + std::min(delta, slot.duration - slot.elapsed)) / slot.duration)
            : proxy->properties;
        result.id = {};
        return result;
    }

    renderer::ProxyProperties initialProperties(const RenderProxyState& object, double time) const
    {
        requireOwner();
        auto result = object.properties;
        if (!object.id.valid() || object.id.slot >= slots_.size())
            return result;
        auto slot = slots_[object.id.slot];
        if (slot.active && slot.presentation == object.id && time > simulationSeconds_
            && object.positionMode == RenderPositionMode::Interpolate
            && slot.positionMode == RenderPositionMode::Interpolate
            && slot.motionEpoch == object.motionEpoch) {
            slot.start = translation(slot.target.worldTransform);
            slot.target = result;
            result = sample(slot, 0);
        }
        result.id = {};
        return result;
    }

    const renderer::RenderScene& renderScene() const
    {
        requireOwner();
        return scene_;
    }

    renderer::RenderSceneStatus lastSceneStatus() const { return lastSceneStatus_; }

    double displaySeconds() const { return displaySeconds_; }

    double simulationSeconds() const { return simulationSeconds_; }

    std::uint64_t displayFrames() const { return displayFrames_; }

private:
    bool validPresentation(const RenderProxyState& object) const
    {
        if (!object.id.valid() || object.id.slot >= desc_.maxObjects || object.properties.id.valid()
            || (object.positionMode != RenderPositionMode::Snap
                && object.positionMode != RenderPositionMode::Interpolate))
            return false;
        const auto& matrix = object.properties.worldTransform.m;
        return object.positionMode != RenderPositionMode::Interpolate
            || (matrix[12] == 0 && matrix[13] == 0 && matrix[14] == 0 && matrix[15] == 1);
    }

    bool validObject(
        const RenderProxyState& object, renderer::RenderResourceValidation validation) const
    {
        if (!validPresentation(object))
            return false;
        auto properties = object.properties;
        properties.id = {object.id.slot, 1};
        return scene_.validateProxy({properties, object.payload}, validation)
            == renderer::RenderSceneStatus::Success;
    }

    void requireOwner() const
    {
        if (owner_ != std::this_thread::get_id())
            throw core::DiagnosticError("PROXY-PRESENTATION-WRONG-THREAD");
    }

    struct Slot {
        RenderWorldObjectId presentation;
        renderer::RenderObjectId render;
        bool active = false;
        renderer::ProxyProperties target;
        core::Vec3 start{};
        double duration = 0, elapsed = 0;
        RenderPositionMode positionMode = RenderPositionMode::Snap;
        std::uint64_t motionEpoch = 0;
        bool interpolating = false;
    };

    static core::Vec3 translation(const core::Mat4& matrix)
    {
        // core::Mat4 stores row-major bytes and transforms column vectors.
        return {matrix.m[3], matrix.m[7], matrix.m[11]};
    }

    static bool samePosition(core::Vec3 a, core::Vec3 b)
    {
        return a.x == b.x && a.y == b.y && a.z == b.z;
    }

    static renderer::ProxyProperties sample(const Slot& slot, double alpha)
    {
        auto properties = slot.target;
        if (alpha >= 1)
            return properties;
        const auto mix = [alpha](float start, float end) {
            return static_cast<float>((1 - alpha) * double(start) + alpha * double(end));
        };
        const auto end = translation(slot.target.worldTransform);
        const core::Vec3 position{
            mix(slot.start.x, end.x), mix(slot.start.y, end.y), mix(slot.start.z, end.z)};
        properties.worldTransform.m[3] = position.x;
        properties.worldTransform.m[7] = position.y;
        properties.worldTransform.m[11] = position.z;
        // The current geometry/rotation already belongs to the new state. Move
        // its final world bounds with translation, keeping the index in sync.
        const auto offset = [](float bound, float position, float end) {
            return static_cast<float>(double(bound) + (double(position) - double(end)));
        };
        properties.boundsMin = {offset(properties.boundsMin.x, position.x, end.x),
            offset(properties.boundsMin.y, position.y, end.y),
            offset(properties.boundsMin.z, position.z, end.z)};
        properties.boundsMax = {offset(properties.boundsMax.x, position.x, end.x),
            offset(properties.boundsMax.y, position.y, end.y),
            offset(properties.boundsMax.z, position.z, end.z)};
        return properties;
    }

    struct Lifecycle {
        std::uint32_t generation = 0;
        bool active = false;
    };

    ProxyRenderRuntimeDesc desc_;
    renderer::RenderScene scene_;
    renderer::RenderSceneUpdateBatch batch_;
    core::pmr::Vector<Slot> slots_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<Slot> scratch_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<Lifecycle> lifecycle_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<Lifecycle> stagedLifecycle_{&core::defaultCpuMemoryResource()};
    mutable core::pmr::Vector<std::uint8_t> present_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<std::size_t> overrideIndices_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<RenderLifecycleEvent> inbox_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<RenderLifecycleEvent> stagedInbox_{&core::defaultCpuMemoryResource()};
    std::thread::id owner_ = std::this_thread::get_id();
    renderer::RenderSceneStatus lastSceneStatus_ = renderer::RenderSceneStatus::Success;
    double displaySeconds_ = 0, simulationSeconds_ = 0;
    std::uint64_t displayFrames_ = 0;
    bool prepared_ = false, displayPrepared_ = false;
    std::size_t interpolations_ = 0, stagedInterpolations_ = 0;
    double preparedDisplayDelta_ = 0;
    std::uint64_t preparedDisplayRevision_ = 0;
    double preparedSimulationSeconds_ = 0;
    std::uint64_t preparedRevision_ = 0;
};

} // namespace arp::renderer
