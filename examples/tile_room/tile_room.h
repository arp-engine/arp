#pragma once
#include "2d/tile_map_runtime.h"
#include "core/encoding/yaml_contract.h"

namespace arp::examples {
// Shared by the offline room checker and the windowed example. The physics
// world outlives the runtime that removes the chunk bodies on destruction.
class TileRoom final {
public:
    bool load(const std::filesystem::path&,
        resource::ResourceManager&,
        const core::YamlContract::Node* seal,
        const core::YamlContract::Node* portal = nullptr);
    bool contains(core::Vec2 point, float radius) const;
    bool startPlayer(core::Vec2 start, const physics2d::ShapeDesc& shape, float step);
    bool advancePlayer(core::Vec2 displacement, core::Vec2& position, bool& entered);

    core::pmr::String atlas;
    core::pmr::String objectiveId;
    core::Rect2<float> area{};
    std::size_t probeCount = 0;
    bool animated = false;
    core::UniquePtr<physics2d::PhysicsWorld2D> world;
    core::UniquePtr<scene2d::TileMapRuntime> runtime;
    core::UniquePtr<TileRoom> destination;
    core::Vec2 arrival{};
    physics2d::CollisionFilter walls;

private:
    bool prepareMap(resource::ResourceManager&, const core::pmr::String& map);
    physics2d::BodyHandle body_;
    physics2d::ColliderHandle player_, sensor_;
    core::Vec2 entry_{};
    float sensorRadius_ = 0;
};
} // namespace arp::examples
