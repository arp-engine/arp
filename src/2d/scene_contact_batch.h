#pragma once
#include "physics/2d/physics_world_2d.h"
#include "scene/scene.h"

#include <stdexcept>

namespace arp::physics2d {
// Snapshot both deliveries before a scene callback can change either collider.
class SceneContactBatch final {
public:
    static constexpr const char* missingObject = "ARP-PHYSICS2D-EVENT-OBJECT";

    explicit SceneContactBatch(std::size_t maxContacts) : limit_(maxContacts)
    {
        if (maxContacts > events_.max_size() / 2)
            throw std::invalid_argument("ARP-PHYSICS2D-EVENT-BUDGET");
        events_.reserve(maxContacts * 2);
    }

    const auto& events() const { return events_; }

    // nullptr means the complete current batch is ready. Never publish a partial pair.
    const char* collect(const PhysicsWorld2D& world, const scene::Scene& level)
    {
        events_.clear();
        if (world.events().size() > limit_)
            return "ARP-PHYSICS2D-EVENT-BUDGET";
        for (const auto& contact : world.events()) {
            const char* hook = nullptr;
            switch (contact.type) {
            case EventType::ContactBegin:
                hook = "on_collision_enter";
                break;
            case EventType::ContactEnd:
                hook = "on_collision_exit";
                break;
            case EventType::SensorBegin:
                hook = "on_trigger_enter";
                break;
            case EventType::SensorEnd:
                hook = "on_trigger_exit";
                break;
            default:
                events_.clear();
                return "ARP-PHYSICS2D-EVENT-TYPE";
            }
            std::uint64_t first = 0, second = 0;
            if (!world.objectId(contact.a, first) || !world.objectId(contact.b, second)) {
                events_.clear();
                return world.diagnostic();
            }
            // A map chunk can participate in physics without a GameObject.
            if (!first || !second)
                continue;
            const auto a = scene::GameObjectId::fromValue(first);
            const auto b = scene::GameObjectId::fromValue(second);
            if (!level.findObject(a) || !level.findObject(b)) {
                events_.clear();
                return missingObject;
            }
            events_.push_back({a, b, hook});
            events_.push_back({b, a, hook});
        }
        return nullptr;
    }

private:
    std::size_t limit_;
    core::pmr::Vector<scene::ScriptPhysicsEvent> events_;
};
} // namespace arp::physics2d
