#pragma once

#include "core/diagnostics/diagnostic_error.h"
#include "core/memory/cpu_allocator.h"
#include "renderer/world/render_transform.h"
#include "renderer/world/render_world_object_id.h"

#include <optional>
#include <stdexcept>
#include <thread>

namespace arp::renderer {

// Display-owned value object. No component lifecycle, script, hierarchy,
// GameObject lookup or Scene traversal is involved.
class RenderWorldObject final {
public:
    explicit RenderWorldObject(RenderWorldObjectId id) : id_(id) {}

    RenderWorldObjectId id() const
    {
        requireOwner();
        return id_;
    }

    const RenderTransform& world_transform() const
    {
        requireOwner();
        return transform_;
    }

    void setWorldTransform(const RenderTransform& value)
    {
        requireOwner();
        transform_ = value;
    }

private:
    void requireOwner() const
    {
        if (owner_ != std::this_thread::get_id())
            throw core::DiagnosticError("PRESENTATION-WRONG-THREAD");
    }

    std::thread::id owner_ = std::this_thread::get_id();
    RenderWorldObjectId id_;
    RenderTransform transform_;
};

class RenderWorldObjectStore final {
public:
    explicit RenderWorldObjectStore(std::size_t capacity = 0) { reserve(capacity); }

    void reserve(std::size_t capacity)
    {
        requireOwner();
        if (capacity > UINT32_MAX)
            throw core::DiagnosticError("PRESENTATION-OBJECT-CAPACITY");
        if (count_)
            throw std::runtime_error("PRESENTATION-OBJECT-RESERVE-LIVE");
        slots_.resize(capacity);
    }

    RenderWorldObject& createObject()
    {
        requireOwner();
        for (std::size_t i = 0; i < slots_.size(); ++i) {
            auto& slot = slots_[i];
            if (slot.object || slot.generation == UINT32_MAX)
                continue;
            slot.object.emplace(RenderWorldObjectId{std::uint32_t(i), ++slot.generation});
            ++count_;
            return *slot.object;
        }
        throw std::runtime_error("PRESENTATION-OBJECT-CAPACITY");
    }

    bool destroyObject(RenderWorldObjectId id)
    {
        if (!findObject(id))
            return false;
        slots_[id.slot].object.reset();
        --count_;
        return true;
    }

    RenderWorldObject* findObject(RenderWorldObjectId id)
    {
        requireOwner();
        if (!id.valid() || id.slot >= slots_.size())
            return nullptr;
        auto& slot = slots_[id.slot];
        return slot.object && slot.generation == id.generation ? &*slot.object : nullptr;
    }

    const RenderWorldObject* findObject(RenderWorldObjectId id) const
    {
        requireOwner();
        if (!id.valid() || id.slot >= slots_.size())
            return nullptr;
        const auto& slot = slots_[id.slot];
        return slot.object && slot.generation == id.generation ? &*slot.object : nullptr;
    }

    struct ObjectCount {
        std::size_t count;

        bool empty() const { return count == 0; }

        std::size_t size() const { return count; }
    };

    ObjectCount objects() const
    {
        requireOwner();
        return {count_};
    }

private:
    void requireOwner() const
    {
        if (owner_ != std::this_thread::get_id())
            throw core::DiagnosticError("PRESENTATION-WRONG-THREAD");
    }

    std::thread::id owner_ = std::this_thread::get_id();

    struct Slot {
        std::uint32_t generation = 0;
        std::optional<RenderWorldObject> object;
    };

    core::pmr::Vector<Slot> slots_{&core::defaultCpuMemoryResource()};
    std::size_t count_ = 0;
};

} // namespace arp::renderer
