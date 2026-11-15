#pragma once

#include "renderer/world/animation/animated_render_state.h"

#include <algorithm>

namespace arp::renderer {

// Shared scene-owner/display admission of a complete attachment forest. Linear
// work and preallocated storage, with exact generation and rig-joint checking.
class AnimatedRenderGraph final {
public:
    explicit AnimatedRenderGraph(std::size_t capacity)
    {
        indices_.resize(capacity);
        marks_.resize(capacity);
        path_.reserve(capacity);
        order_.reserve(capacity);
    }

    bool prepare(const AnimatedRenderState& state)
    {
        if (state.objects.size() > indices_.size())
            return false;
        std::fill(indices_.begin(), indices_.end(), SIZE_MAX);
        std::fill(marks_.begin(), marks_.end(), 0);
        order_.clear();
        for (std::size_t i = 0; i < state.objects.size(); ++i) {
            const auto id = state.objects[i].proxy.id;
            if (!id.valid() || id.slot >= indices_.size() || indices_[id.slot] != SIZE_MAX)
                return false;
            indices_[id.slot] = i;
        }
        for (std::size_t start = 0; start < state.objects.size(); ++start) {
            path_.clear();
            auto current = start;
            while (marks_[current] != 2) {
                if (marks_[current] == 1)
                    return false;
                marks_[current] = 1;
                path_.push_back(current);
                const auto& object = state.objects[current];
                if (!object.attachment)
                    break;
                const auto& link = *object.attachment;
                if (link.parent.slot >= indices_.size() || indices_[link.parent.slot] == SIZE_MAX)
                    return false;
                const auto parent = indices_[link.parent.slot];
                const auto& ancestor = state.objects[parent];
                if (ancestor.proxy.id != link.parent
                    || (link.joint
                        && (!ancestor.animation || !ancestor.animation->asset
                            || *link.joint
                                >= ancestor.animation->asset->mesh().skeleton.jointCount())))
                    return false;
                current = parent;
            }
            for (auto it = path_.rbegin(); it != path_.rend(); ++it) {
                marks_[*it] = 2;
                order_.push_back(*it);
            }
        }
        return true;
    }

    core::ArrayView<const std::size_t> order() const { return {order_.data(), order_.size()}; }

private:
    core::pmr::Vector<std::size_t> indices_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<std::uint8_t> marks_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<std::size_t> path_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<std::size_t> order_{&core::defaultCpuMemoryResource()};
};
} // namespace arp::renderer
