#pragma once

#include "3d/dynamic_aabb_tree.h"
#include "core/math/conservative_clip_volume.h"
#include "renderer/scene/render_scene.h"

#include <optional>

namespace arp::renderer {

struct RenderSpatialTelemetry {
    std::size_t objects = 0, visible = 0, nodeTests = 0, candidateLeaves = 0;
    std::uint64_t dynamicUpdates = 0, queries = 0, cacheHits = 0, staticBuilds = 0;
};

// A render identity and bounds registry. Unlike Scene3DSpatialIndex it cannot
// resolve a GameObject or invoke a component, even through a cached context.
class RenderSpatialIndex final {
public:
    explicit RenderSpatialIndex(std::size_t capacity, core::storage::Storage storage = {})
        : entries_(core::storage::cpuStorage(std::move(storage))),
          tree_(entries_.get_allocator().storage())
    {
        reserve(capacity);
    }

    void reserve(std::size_t capacity)
    {
        if (telemetry_.objects)
            throw core::DiagnosticError("RENDER-SPATIAL-RESERVE-LIVE");
        entries_.resize(capacity);
        tree_.reserve(capacity);
    }

    void insert(RenderObjectId id, const scene3d::Aabb& bounds, bool outsideView = false)
    {
        if (!id.valid() || id.slot >= entries_.size() || entries_[id.slot].active)
            throw core::DiagnosticError("RENDER-SPATIAL-IDENTITY");
        auto& entry = entries_[id.slot];
        auto proxy = scene3d::DynamicAabbTree::invalid;
        if (treeActive_)
            proxy = tree_.insert({bounds, id.slot, 0});
        else
            scene3d::DynamicAabbTree::validateBounds(bounds);
        entry = {id, bounds, proxy, true, true, outsideView};
        ++telemetry_.objects;
        dirty_ = true;
    }

    void update(RenderObjectId id, const scene3d::Aabb& bounds)
    {
        auto& entry = require(id);
        if (!treeActive_)
            scene3d::DynamicAabbTree::validateBounds(bounds);
        else if (tree_.update(entry.proxy, bounds))
            ++telemetry_.dynamicUpdates;
        entry.bounds = bounds;
        dirty_ = true;
    }

    void erase(RenderObjectId id)
    {
        auto& entry = require(id);
        if (treeActive_)
            tree_.remove(entry.proxy);
        entry.active = false;
        --telemetry_.objects;
        dirty_ = true;
    }

    void setOutsideView(RenderObjectId id, bool value) { require(id).outsideView = value; }

    void query(const std::array<float, 16>* matrix)
    {
        telemetry_.nodeTests = telemetry_.candidateLeaves = 0;
        if (!dirty_ && bool(matrix) == bool(lastMatrix_) && (!matrix || *matrix == *lastMatrix_)) {
            ++telemetry_.cacheHits;
            return;
        }
        std::optional<core::ConservativeClipVolume> clip;
        if (matrix)
            clip.emplace(matrix->data());
        dirty_ = true;
        for (auto& entry : entries_)
            if (entry.active)
                entry.visible = !matrix;
        telemetry_.visible = telemetry_.nodeTests = telemetry_.candidateLeaves = 0;
        if (clip) {
            // Unculled views only need the identity and bounds registry. Build
            // from current generations on the first clipped view, then refit
            // incrementally even when alternating between view types.
            if (!treeActive_) {
                for (auto& entry : entries_)
                    if (entry.active)
                        entry.proxy = tree_.insert({entry.bounds, entry.id.slot, 0});
                treeActive_ = true;
            }
            Query query(*clip, telemetry_);
            Sink sink(entries_);
            tree_.query(query, sink);
        }
        for (const auto& entry : entries_)
            if (entry.active && entry.visible)
                ++telemetry_.visible;
        lastMatrix_ = matrix ? std::optional<std::array<float, 16>>(*matrix) : std::nullopt;
        dirty_ = false;
        ++telemetry_.queries;
    }

    bool visible(RenderObjectId id) const
    {
        if (!id.valid() || id.slot >= entries_.size())
            return false;
        const auto& entry = entries_[id.slot];
        return entry.active && entry.id == id && entry.visible;
    }

    bool extractable(RenderObjectId id) const
    {
        if (!id.valid() || id.slot >= entries_.size())
            return false;
        const auto& e = entries_[id.slot];
        return e.active && e.id == id && (e.visible || e.outsideView);
    }

    const auto& telemetry() const { return telemetry_; }

private:
    struct Entry {
        RenderObjectId id;
        scene3d::Aabb bounds;
        std::uint32_t proxy = scene3d::DynamicAabbTree::invalid;
        bool active = false, visible = false, outsideView = false;
    };

    struct Query final : scene3d::BvhQuery {
        Query(const core::ConservativeClipVolume& clip, RenderSpatialTelemetry& telemetry)
            : clip(clip), telemetry(telemetry)
        {}

        bool intersectsAabb(const scene3d::Aabb& aabb) const override
        {
            ++telemetry.nodeTests;
            return clip.intersects(&aabb.min.x, &aabb.max.x);
        }

        bool intersectsLeaf(const scene3d::BvhLeaf& leaf) const override
        {
            ++telemetry.candidateLeaves;
            return intersectsAabb(leaf.bounds);
        }

        const core::ConservativeClipVolume& clip;
        RenderSpatialTelemetry& telemetry;
    };

    struct Sink final : scene3d::BvhQuerySink {
        explicit Sink(core::storage::Vector<Entry>& entries) : entries(entries) {}

        void accept(const scene3d::BvhLeaf& leaf) override { entries[leaf.handle].visible = true; }

        core::storage::Vector<Entry>& entries;
    };

    Entry& require(RenderObjectId id)
    {
        if (!id.valid() || id.slot >= entries_.size() || !entries_[id.slot].active
            || entries_[id.slot].id != id)
            throw core::DiagnosticError("RENDER-SPATIAL-STALE-IDENTITY");
        return entries_[id.slot];
    }

    core::storage::Vector<Entry> entries_;
    scene3d::DynamicAabbTree tree_;
    bool treeActive_ = false;
    RenderSpatialTelemetry telemetry_;
    std::optional<std::array<float, 16>> lastMatrix_;
    bool dirty_ = true;
};

} // namespace arp::renderer
