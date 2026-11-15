#pragma once

#include "core/math/affine_bounds.h"
#include "renderer/world/render_state.h"
#include "scene/scene.h"

#include <cmath>

namespace arp::scene {

enum class RenderBoundsSpace { World, Local };

// Domain adapters resolve mesh/material/pose/UI resources to immutable leases
// and supply final world bounds. Channels allow several proxies per GameObject.
// These bindings are used synchronously on the scene owner only.
struct SceneRenderBinding {
    GameObjectId object;
    std::uint32_t channel = 0;
    renderer::ProxyProperties properties;
    renderer::RenderProxyPayload payload;
    renderer::RenderPositionMode positionMode = renderer::RenderPositionMode::Snap;
    std::uint64_t motionEpoch = 0;
    RenderBoundsSpace boundsSpace = RenderBoundsSpace::World;
};

struct SceneRenderPublisherDesc {
    std::uint64_t epoch = 0;
    std::size_t maxObjects = 0, maxTraversalNodes = 0, maxLifecycleEvents = 0;
};

// Typed publication policies add owned domain facts without duplicating scene
// traversal, identity allocation, lifecycle ordering or transport semantics.
// Policy methods run synchronously on the producer; no callable is published.
struct SceneProxyPublication {
    using Binding = SceneRenderBinding;
    using Object = renderer::RenderProxyState;
    using State = renderer::RenderState;
    using Events = renderer::RenderEvents;
    using Exchange = renderer::SceneRenderExchange;

    struct History {};

    struct Graph {
        explicit Graph(std::size_t) {}

        bool prepare(const State&) noexcept { return true; }
    };

    static Object& proxy(Object& object) noexcept { return object; }

    static void assign(const Binding&, Object&, double) noexcept {}

    static void validateHistory(const Object&, History&) noexcept {}

    template <class Append>
    static void appendEvents(const Binding&, const Object*, const Object&, const Append&) noexcept
    {}

    template <class Resolver>
    static void resolve(const Binding&, Object&, double, const Resolver&) noexcept
    {}
};

template <class Publication> class TypedSceneRenderPublisher final {
public:
    using Binding = typename Publication::Binding;
    using Object = typename Publication::Object;
    using State = typename Publication::State;
    using Events = typename Publication::Events;
    using Exchange = typename Publication::Exchange;

    TypedSceneRenderPublisher(SceneRenderPublisherDesc desc, Exchange& exchange)
        : desc_(desc), exchange_(exchange), graph_(validatedCapacity(desc))
    {
        slots_.resize(desc.maxObjects);
        scratch_.resize(desc.maxObjects);
        present_.resize(desc.maxObjects);
        bindingIndices_.resize(desc.maxObjects);
        lookup_.reserve(desc.maxObjects);
        nextLookup_.reserve(desc.maxObjects);
        nodeLookup_.reserve(desc.maxTraversalNodes);
        transforms_.reserve(desc.maxTraversalNodes);
        state_.objects.reserve(desc.maxObjects);
        events_.records.reserve(desc.maxLifecycleEvents);
        exchange_.prepare(
            [&](auto& state) {
                state.objects.reserve(desc.maxObjects);
            },
            [&](auto& events) {
                events.records.reserve(desc.maxLifecycleEvents);
            });
    }

    // A complete state and its reliable lifecycle are one publication operation.
    // Validation precedes transport changes. Only event capacity may block this
    // scene-owner operation; exchange.cancel() cancels that wait.
    bool publishState(Scene& scene,
        core::ArrayView<const Binding> bindings,
        std::uint64_t tick,
        double simulationTime,
        const renderer::RenderEnvironment& environment = {})
    {
        require(owner_ == std::this_thread::get_id(), "SCENE-PRESENTATION-WRONG-THREAD");
        require(!scene_.valid()
                || (scene_ == scene.sceneId() && sceneLifetime_ == scene.renderContextIdentity()),
            "SCENE-PRESENTATION-SCENE-IDENTITY");
        require(bindings.size() <= desc_.maxObjects, "SCENE-PRESENTATION-OBJECT-BUDGET");
        require(revision_ != UINT64_MAX && tick >= tick_ && std::isfinite(simulationTime)
                && simulationTime >= time_,
            "SCENE-PRESENTATION-CLOCK");
        if (exchange_.cancelled())
            return false;
        collectTransforms(scene);
        scratch_ = slots_;
        std::fill(present_.begin(), present_.end(), false);
        state_.objects.clear();
        state_.environment = environment;
        events_.records.clear();
        nodeLookup_.clear();
        for (std::size_t i = 0; i < transforms_.size(); ++i)
            nodeLookup_.push_back({{transforms_[i].object.value(), 0}, i});
        std::sort(nodeLookup_.begin(), nodeLookup_.end(), less);
        nextLookup_.clear();
        for (std::size_t i = 0; i < bindings.size(); ++i)
            nextLookup_.push_back({{bindings[i].object.value(), bindings[i].channel}, i});
        std::sort(nextLookup_.begin(), nextLookup_.end(), less);
        // Mark retained identities first: new objects may reuse only absent slots.
        for (std::size_t i = 0; i < nextLookup_.size(); ++i) {
            const auto key = nextLookup_[i].key;
            require(key[0] && find(nodeLookup_, {key[0], 0}) != SIZE_MAX,
                "SCENE-PRESENTATION-STALE-OBJECT");
            require(!i || nextLookup_[i - 1].key != key, "SCENE-PRESENTATION-DUPLICATE-BINDING");
            const auto slot = find(lookup_, key);
            if (slot != SIZE_MAX)
                present_[slot] = true;
        }
        for (std::size_t slot = 0; slot < slots_.size(); ++slot)
            if (slots_[slot].active && !present_[slot]) {
                appendEvent({renderer::RenderLifecycleKind::Removed, slots_[slot].value});
                scratch_[slot].active = false;
                scratch_[slot].value = {};
                scratch_[slot].history = {};
            }
        std::size_t free = 0;
        for (auto& index : nextLookup_) {
            const auto& binding = bindings[index.slot];
            const auto bindingIndex = index.slot;
            require(binding.positionMode == renderer::RenderPositionMode::Snap
                    || binding.positionMode == renderer::RenderPositionMode::Interpolate,
                "SCENE-PRESENTATION-POSITION-MODE");
            auto slot = find(lookup_, index.key);
            const bool created = slot == SIZE_MAX;
            if (created) {
                while (free < scratch_.size()
                    && (scratch_[free].active || scratch_[free].generation == UINT32_MAX))
                    ++free;
                require(free < scratch_.size(), "SCENE-PRESENTATION-ID-EXHAUSTED");
                slot = free++;
                ++scratch_[slot].generation;
            }
            index.slot = slot;
            bindingIndices_[slot] = bindingIndex;
            auto& entry = scratch_[slot];
            if (created)
                entry.history = {};
            entry.active = true;
            auto& proxy = Publication::proxy(entry.value);
            proxy.id = {std::uint32_t(slot), entry.generation};
            proxy.properties = binding.properties;
            proxy.properties.id = {};
            const auto& node = transforms_[find(nodeLookup_, {binding.object.value(), 0})];
            proxy.properties.worldTransform = node.worldTransform;
            proxy.properties.visible = binding.properties.visible && node.activeInHierarchy;
            for (const auto value : proxy.properties.worldTransform.m)
                require(std::isfinite(value), "SCENE-PRESENTATION-TRANSFORM");
            const auto low = binding.properties.boundsMin, high = binding.properties.boundsMax;
            require(std::isfinite(low.x) && std::isfinite(low.y) && std::isfinite(low.z)
                    && std::isfinite(high.x) && std::isfinite(high.y) && std::isfinite(high.z)
                    && low.x <= high.x && low.y <= high.y && low.z <= high.z,
                "SCENE-PRESENTATION-BOUNDS");
            require(binding.boundsSpace == RenderBoundsSpace::World
                    || binding.boundsSpace == RenderBoundsSpace::Local,
                "SCENE-PRESENTATION-BOUNDS-SPACE");
            if (binding.boundsSpace == RenderBoundsSpace::Local) {
                // Solve every corner with the same final affine matrix used by
                // drawing. A decomposed hierarchy TRS loses shear and rotation.
                auto& properties = proxy.properties;
                require(
                    core::tryTransformAffineBounds(
                        node.worldTransform, low, high, properties.boundsMin, properties.boundsMax),
                    "SCENE-PRESENTATION-BOUNDS");
            }
            proxy.payload = binding.payload;
            proxy.positionMode = binding.positionMode;
            proxy.motionEpoch = binding.motionEpoch;
            Publication::assign(binding, entry.value, simulationTime);
            state_.objects.push_back(entry.value);
            if (created)
                appendEvent({renderer::RenderLifecycleKind::Created, entry.value});
        }
        // Every new identity exists before domain links resolve. This local
        // resolver never crosses publication or survives this call.
        const auto resolve = [&](GameObjectId object, std::uint32_t channel) -> const Object* {
            const auto slot = find(nextLookup_, {object.value(), channel});
            return slot == SIZE_MAX ? nullptr : &scratch_[slot].value;
        };
        for (std::size_t i = 0; i < nextLookup_.size(); ++i) {
            auto& entry = scratch_[nextLookup_[i].slot];
            Publication::resolve(bindings[bindingIndices_[nextLookup_[i].slot]],
                entry.value,
                simulationTime,
                resolve);
            Publication::validateHistory(entry.value, entry.history);
            state_.objects[i] = entry.value;
        }
        require(graph_.prepare(state_), "SCENE-PRESENTATION-DOMAIN-GRAPH");
        for (auto& event : events_.records)
            if (event.kind == renderer::RenderLifecycleKind::Created)
                event.object = scratch_[Publication::proxy(event.object).id.slot].value;
        for (const auto& index : nextLookup_) {
            const auto& previous = slots_[index.slot];
            const auto& next = scratch_[index.slot];
            Publication::appendEvents(bindings[bindingIndices_[index.slot]],
                previous.active && previous.generation == next.generation ? &previous.value
                                                                          : nullptr,
                next.value,
                [&](const auto& event) {
                    appendEvent(event);
                });
        }
        require(events_.records.size() <= UINT64_MAX - sequence_,
            "SCENE-PRESENTATION-SEQUENCE-EXHAUSTED");
        const auto watermark = sequence_ + events_.records.size();
        state_.stamp = {desc_.epoch, revision_ + 1, tick, watermark, simulationTime};
        if (!events_.records.empty()) {
            auto* writable = exchange_.writableEvents();
            if (!writable)
                return false;
            events_.epoch = desc_.epoch;
            events_.firstSequence = sequence_ + 1;
            events_.lastSequence = watermark;
            events_.tick = tick;
            events_.simulationTime = simulationTime;
            *writable = events_;
            exchange_.publishEvents();
        }
        exchange_.writableState() = state_;
        exchange_.writableState().stamp.publishedAt = std::chrono::steady_clock::now();
        exchange_.publishState([](State& state) noexcept {
            state.objects.clear();
            state.environment = {};
            state.stamp = {};
        });
        slots_.swap(scratch_);
        lookup_.swap(nextLookup_);
        scene_ = scene.sceneId();
        sceneLifetime_ = scene.renderContextIdentity();
        revision_ = state_.stamp.revision;
        tick_ = tick;
        time_ = simulationTime;
        sequence_ = watermark;
        // Scratch must not retain resources from removed logical objects.
        for (auto& slot : scratch_) {
            slot.value = {};
            slot.history = {};
        }
        events_.records.clear();
        state_.objects.clear();
        state_.environment = {};
        return true;
    }

private:
    void appendEvent(const typename decltype(Events::records)::value_type& event)
    {
        require(
            events_.records.size() < desc_.maxLifecycleEvents, "SCENE-PRESENTATION-EVENT-BUDGET");
        events_.records.push_back(event);
    }

    // Only the producer needs hierarchy facts. Reuse fixed-capacity value
    // storage instead of constructing component lists in a traversal snapshot.
    // Iteration also bounds deep-hierarchy work without recursive stack growth.
    struct TransformNode {
        GameObjectId object;
        core::Mat4 worldTransform;
        bool activeInHierarchy;
    };

    static core::Mat4 localMatrix(const Transform& transform)
    {
        core::Quat rotation;
        require(core::tryNormalize(transform.rotation, rotation), "SCENE-PRESENTATION-TRANSFORM");
        const auto result =
            core::multiply(core::multiply(core::Mat4::translation(transform.translation),
                               core::Mat4::rotation(rotation)),
                core::Mat4::scale(transform.scale));
        for (const auto value : result.m)
            require(std::isfinite(value), "SCENE-PRESENTATION-TRANSFORM");
        return result;
    }

    void collectTransforms(const Scene& scene)
    {
        transforms_.clear();
        transforms_.push_back(
            {scene.id(), localMatrix(scene.transform().localTransform()), scene.active()});
        for (std::size_t index = 0; index < transforms_.size(); ++index) {
            const auto parent = transforms_[index];
            const auto* object = scene.findObject(parent.object);
            require(object != nullptr, "SCENE-PRESENTATION-STALE-OBJECT");
            for (const auto childId : object->childIds()) {
                const auto* child = scene.findObject(childId);
                require(child != nullptr, "SCENE-PRESENTATION-STALE-OBJECT");
                require(
                    transforms_.size() < desc_.maxTraversalNodes, "SCENE-PRESENTATION-TRAVERSAL");
                transforms_.push_back({childId,
                    core::multiply(
                        parent.worldTransform, localMatrix(child->transform().localTransform())),
                    parent.activeInHierarchy && child->active()});
            }
        }
    }

    using Key = std::array<std::uint64_t, 2>;

    struct Index {
        Key key;
        std::size_t slot;
    };

    static bool less(const Index& a, const Index& b) { return a.key < b.key; }

    static std::size_t find(const core::pmr::Vector<Index>& index, Key key)
    {
        const auto found =
            std::lower_bound(index.begin(), index.end(), key, [](const Index& value, Key key) {
                return value.key < key;
            });
        return found != index.end() && found->key == key ? found->slot : SIZE_MAX;
    }

    static void require(bool value, const char* diagnostic)
    {
        if (!value)
            throw core::DiagnosticError(diagnostic);
    }

    static std::size_t validatedCapacity(const SceneRenderPublisherDesc& desc)
    {
        require(desc.epoch && desc.maxObjects && desc.maxObjects <= UINT32_MAX
                && desc.maxTraversalNodes && desc.maxObjects <= SIZE_MAX / 2
                && desc.maxLifecycleEvents >= desc.maxObjects * 2,
            "SCENE-PRESENTATION-BUDGET");
        return desc.maxObjects;
    }

    struct Slot {
        std::uint32_t generation = 0;
        bool active = false;
        Object value;
        typename Publication::History history;
    };

    SceneRenderPublisherDesc desc_;
    Exchange& exchange_;
    typename Publication::Graph graph_;
    core::pmr::Vector<std::size_t> bindingIndices_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<Slot> slots_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<Slot> scratch_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<std::uint8_t> present_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<Index> lookup_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<Index> nextLookup_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<Index> nodeLookup_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<TransformNode> transforms_{&core::defaultCpuMemoryResource()};
    State state_;
    Events events_;
    SceneId scene_;
    core::SharedPtr<RenderContextEpoch> sceneLifetime_;
    std::thread::id owner_ = std::this_thread::get_id();
    std::uint64_t revision_ = 0, sequence_ = 0, tick_ = 0;
    double time_ = 0;
};

using SceneRenderPublisher = TypedSceneRenderPublisher<SceneProxyPublication>;

} // namespace arp::scene
