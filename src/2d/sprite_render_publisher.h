#pragma once

#include "2d/sprite_draw_plan.h"
#include "renderer/world/render_state.h"

namespace arp::scene2d {

struct SpriteRenderPublisherDesc {
    std::uint64_t epoch = 0;
    std::uint32_t maxSprites = 0, maxAtlases = 0;
};

// Producer-only projection of already extracted sprite values. Game identity
// is kept solely in this mapping. Complete states may be replaced; creation
// and removal retain their full context in the reliable lifecycle channel.
class SpriteRenderPublisher final {
public:
    SpriteRenderPublisher(SpriteRenderPublisherDesc desc, renderer::SceneRenderExchange& exchange)
        : desc_(desc), exchange_(exchange)
    {
        require(desc.epoch && desc.maxSprites && desc.maxAtlases
                && std::size_t(desc.maxSprites) <= SIZE_MAX / 2,
            "ARP-2D-PRESENTATION-BUDGET");
        slots_.resize(desc.maxSprites);
        scratch_.resize(desc.maxSprites);
        published_.reserve(desc.maxSprites);
        lookup_.reserve(desc.maxSprites);
        nextLookup_.reserve(desc.maxSprites);
        state_.objects.reserve(desc.maxSprites);
        events_.records.reserve(std::size_t(desc.maxSprites) * 2);
        exchange_.prepare(
            [&](auto& state) {
                state.objects.reserve(desc.maxSprites);
            },
            [&](auto& events) {
                events.records.reserve(std::size_t(desc.maxSprites) * 2);
            });
    }

    bool publishState(const SpriteDrawPlan& plan,
        core::ArrayView<const renderer::RenderResourceLease> textures,
        std::uint64_t tick,
        double simulationTime)
    {
        require(owner_ == std::this_thread::get_id(), "ARP-2D-PRESENTATION-WRONG-THREAD");
        require(!plan.diagnostic() && plan.instances().size() <= desc_.maxSprites
                && plan.instanceIds().size() == plan.instances().size()
                && textures.size() <= desc_.maxAtlases,
            "ARP-2D-PRESENTATION-INPUT");
        require(revision_ != UINT64_MAX && tick >= tick_ && std::isfinite(simulationTime)
                && simulationTime >= time_,
            "ARP-2D-PRESENTATION-CLOCK");
        if (exchange_.cancelled())
            return false;
        nextLookup_.clear();
        state_.objects.clear();
        events_.records.clear();
        // Batches partition draw order. Resolve each atlas once, retaining
        // only indices into this call's texture view while sorting by ID.
        for (const auto& batch : plan.batches()) {
            require(batch.first == nextLookup_.size() && batch.count
                    && batch.count <= plan.instances().size() - nextLookup_.size()
                    && batch.atlas.ready(),
                "ARP-2D-PRESENTATION-ATLAS");
            const auto& atlas = batch.atlas.get()->renderImage();
            const auto texture = std::find_if(textures.begin(), textures.end(), [&](const auto& t) {
                return t.valid(renderer::RenderResourceKind::Texture)
                    && t.data.get() == atlas.get();
            });
            require(atlas && texture != textures.end(), "ARP-2D-PRESENTATION-TEXTURE-VERSION");
            const auto textureIndex = static_cast<std::size_t>(texture - textures.begin());
            for (std::size_t offset = 0; offset < batch.count; ++offset) {
                const auto index = batch.first + offset;
                nextLookup_.push_back({plan.instanceIds()[index], index, textureIndex});
            }
        }
        require(nextLookup_.size() == plan.instances().size(), "ARP-2D-PRESENTATION-ATLAS");
        std::sort(nextLookup_.begin(), nextLookup_.end(), less);
        // Merge the two sorted ID sets before reusing any released slots.
        for (std::size_t i = 0; i < slots_.size(); ++i)
            scratch_[i] = {slots_[i].generation};
        auto previous = lookup_.begin();
        for (std::size_t i = 0; i < nextLookup_.size(); ++i) {
            auto& entry = nextLookup_[i];
            require(entry.key && (!i || nextLookup_[i - 1].key != entry.key),
                "ARP-2D-PRESENTATION-DUPLICATE");
            while (previous != lookup_.end() && previous->key < entry.key)
                ++previous;
            if (previous != lookup_.end() && previous->key == entry.key) {
                entry.slot = previous->slot;
                scratch_[entry.slot].stateIndex = i;
            }
        }
        for (std::size_t i = 0; i < scratch_.size(); ++i)
            if (slots_[i].stateIndex != SIZE_MAX && scratch_[i].stateIndex == SIZE_MAX)
                events_.records.push_back(
                    {renderer::RenderLifecycleKind::Removed, published_[slots_[i].stateIndex]});
        std::size_t free = 0;
        for (auto& entry : nextLookup_) {
            const auto index = entry.index;
            const bool created = entry.slot == SIZE_MAX;
            if (created) {
                while (free < scratch_.size()
                    && (scratch_[free].stateIndex != SIZE_MAX
                        || scratch_[free].generation == UINT32_MAX))
                    ++free;
                require(free < scratch_.size(), "ARP-2D-PRESENTATION-ID-EXHAUSTED");
                entry.slot = free++;
                ++scratch_[entry.slot].generation;
                scratch_[entry.slot].stateIndex = state_.objects.size();
            }
            const auto& instance = plan.instances()[index];
            require(!renderer::validateSpriteInstance(instance), "ARP-2D-PRESENTATION-INSTANCE");
            auto& target = state_.objects.emplace_back();
            target.id = {std::uint32_t(entry.slot), scratch_[entry.slot].generation};
            auto& p = target.properties;
            p.worldTransform =
                core::Mat4::translation({instance.origin.x, instance.origin.y, instance.origin.z});
            p.sortKey = index;
            p.castsShadow = false;
            p.boundsMin = {instance.origin.x + std::min(0.f, instance.axisX.x)
                    + std::min(0.f, instance.axisY.x),
                instance.origin.y + std::min(0.f, instance.axisX.y)
                    + std::min(0.f, instance.axisY.y),
                instance.origin.z};
            p.boundsMax = {instance.origin.x + std::max(0.f, instance.axisX.x)
                    + std::max(0.f, instance.axisY.x),
                instance.origin.y + std::max(0.f, instance.axisX.y)
                    + std::max(0.f, instance.axisY.y),
                instance.origin.z};
            require(std::isfinite(p.boundsMin.x) && std::isfinite(p.boundsMin.y)
                    && std::isfinite(p.boundsMax.x) && std::isfinite(p.boundsMax.y),
                "ARP-2D-PRESENTATION-BOUNDS");
            auto local = instance;
            local.origin.x = local.origin.y = local.origin.z = 0;
            target.payload = renderer::SpriteProxy{textures[entry.texture], local};
            if (created)
                events_.records.push_back({renderer::RenderLifecycleKind::Created, target});
        }
        require(events_.records.size() <= UINT64_MAX - sequence_,
            "ARP-2D-PRESENTATION-SEQUENCE-EXHAUSTED");
        const auto watermark = sequence_ + events_.records.size();
        state_.stamp = {desc_.epoch, revision_ + 1, tick, watermark, simulationTime};
        if (!events_.records.empty()) {
            auto* slot = exchange_.writableEvents();
            if (!slot)
                return false;
            events_.epoch = desc_.epoch;
            events_.firstSequence = sequence_ + 1;
            events_.lastSequence = watermark;
            events_.tick = tick;
            events_.simulationTime = simulationTime;
            *slot = events_;
            exchange_.publishEvents();
        }
        exchange_.writableState() = state_;
        exchange_.writableState().stamp.publishedAt = std::chrono::steady_clock::now();
        exchange_.publishState([](auto& state) noexcept {
            state.objects.clear();
            state.stamp = {};
        });
        slots_.swap(scratch_);
        lookup_.swap(nextLookup_);
        revision_ = state_.stamp.revision;
        tick_ = tick;
        time_ = simulationTime;
        sequence_ = watermark;
        // The next removal needs the last committed value, not a copy of
        // every proxy in every slot of the scratch transaction.
        published_.swap(state_.objects);
        state_.objects.clear();
        events_.records.clear();
        return true;
    }

private:
    struct Slot {
        std::uint32_t generation = 0;
        std::size_t stateIndex = SIZE_MAX;
    };

    struct Lookup {
        std::uint64_t key;
        std::size_t index;
        std::size_t texture;
        std::size_t slot = SIZE_MAX;
    };

    static bool less(const Lookup& a, const Lookup& b) { return a.key < b.key; }

    static void require(bool condition, const char* diagnostic)
    {
        if (!condition)
            throw core::DiagnosticError(diagnostic);
    }

    SpriteRenderPublisherDesc desc_;
    renderer::SceneRenderExchange& exchange_;
    core::pmr::Vector<Slot> slots_{&core::defaultCpuMemoryResource()},
        scratch_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<Lookup> lookup_{&core::defaultCpuMemoryResource()},
        nextLookup_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<renderer::RenderProxyState> published_{&core::defaultCpuMemoryResource()};
    renderer::RenderState state_;
    renderer::RenderEvents events_;
    std::thread::id owner_ = std::this_thread::get_id();
    std::uint64_t revision_ = 0, tick_ = 0, sequence_ = 0;
    double time_ = 0;
};

} // namespace arp::scene2d
