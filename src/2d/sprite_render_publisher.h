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
        present_.resize(desc.maxSprites);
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
        scratch_ = slots_;
        std::fill(present_.begin(), present_.end(), false);
        nextLookup_.clear();
        state_.objects.clear();
        events_.records.clear();
        for (std::size_t i = 0; i < plan.instanceIds().size(); ++i)
            nextLookup_.push_back({plan.instanceIds()[i], i});
        std::sort(nextLookup_.begin(), nextLookup_.end(), less);
        for (std::size_t i = 0; i < nextLookup_.size(); ++i) {
            require(nextLookup_[i].key && (!i || nextLookup_[i - 1].key != nextLookup_[i].key),
                "ARP-2D-PRESENTATION-DUPLICATE");
            const auto retained = find(nextLookup_[i].key);
            if (retained != SIZE_MAX)
                present_[retained] = true;
        }
        for (std::size_t i = 0; i < scratch_.size(); ++i)
            if (scratch_[i].active && !present_[i]) {
                events_.records.push_back(
                    {renderer::RenderLifecycleKind::Removed, scratch_[i].value});
                scratch_[i].active = false;
                scratch_[i].value = {};
            }
        std::size_t free = 0;
        for (auto& entry : nextLookup_) {
            const auto index = entry.slot;
            auto slot = find(entry.key);
            const bool created = slot == SIZE_MAX;
            if (created) {
                while (free < scratch_.size()
                    && (scratch_[free].active || scratch_[free].generation == UINT32_MAX))
                    ++free;
                require(free < scratch_.size(), "ARP-2D-PRESENTATION-ID-EXHAUSTED");
                slot = free++;
                ++scratch_[slot].generation;
            }
            entry.slot = slot;
            auto& target = scratch_[slot];
            const auto& instance = plan.instances()[index];
            require(!renderer::validateSpriteInstance(instance), "ARP-2D-PRESENTATION-INSTANCE");
            const auto batch =
                std::find_if(plan.batches().begin(), plan.batches().end(), [index](const auto& b) {
                    return index >= b.first && index - b.first < b.count;
                });
            require(
                batch != plan.batches().end() && batch->atlas.ready(), "ARP-2D-PRESENTATION-ATLAS");
            const auto atlas = batch->atlas.get()->renderImage();
            const auto texture = std::find_if(textures.begin(), textures.end(), [&](const auto& t) {
                return t.valid(renderer::RenderResourceKind::Texture)
                    && t.data.get() == atlas.get();
            });
            require(atlas && texture != textures.end(), "ARP-2D-PRESENTATION-TEXTURE-VERSION");
            target.active = true;
            target.value = {};
            target.value.id = {std::uint32_t(slot), target.generation};
            auto& p = target.value.properties;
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
            target.value.payload = renderer::SpriteProxy{*texture, local};
            state_.objects.push_back(target.value);
            if (created)
                events_.records.push_back({renderer::RenderLifecycleKind::Created, target.value});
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
        for (auto& slot : scratch_)
            slot.value = {};
        state_.objects.clear();
        events_.records.clear();
        return true;
    }

private:
    struct Slot {
        std::uint32_t generation = 0;
        bool active = false;
        renderer::RenderProxyState value;
    };

    struct Lookup {
        std::uint64_t key;
        std::size_t slot;
    };

    static bool less(const Lookup& a, const Lookup& b) { return a.key < b.key; }

    std::size_t find(std::uint64_t key) const
    {
        const auto found = std::lower_bound(lookup_.begin(), lookup_.end(), Lookup{key, 0}, less);
        return found != lookup_.end() && found->key == key ? found->slot : SIZE_MAX;
    }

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
    core::pmr::Vector<std::uint8_t> present_{&core::defaultCpuMemoryResource()};
    renderer::RenderState state_;
    renderer::RenderEvents events_;
    std::thread::id owner_ = std::this_thread::get_id();
    std::uint64_t revision_ = 0, tick_ = 0, sequence_ = 0;
    double time_ = 0;
};

} // namespace arp::scene2d
