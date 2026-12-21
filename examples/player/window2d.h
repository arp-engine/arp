#pragma once

#include "2d/particle_emitter_component.h"
#include "core/encoding/yaml_contract.h"
#include "renderer/sprites/sprite_draw_packet.h"
#include "resource/resource_manager.h"
#include "scene/component_factory.h"
#include "scene/scene.h"
#include "tile_room/room_checkpoint.h"
#include "tile_room/tile_room.h"

namespace arp::player {

class WindowsSession;

class Window2D final {
public:
    bool prepare(const std::filesystem::path& root,
        const core::YamlContract::Node& config,
        resource::ResourceManager&);
    int run(scene::Scene&,
        const scene::SceneComponentFactory&,
        resource::ResourceManager&,
        double fixedStep,
        std::uint32_t objects,
        std::uint32_t components,
        bool smoke,
        const WindowsSession&,
        examples::RoomCheckpoint*) const;

private:
    core::UniquePtr<examples::TileRoom> room_;
    core::YamlContract::Node scriptState_;
    physics2d::ShapeDesc actor_;
    core::pmr::Vector<core::pmr::String> steps_;
    core::Vec2 expectedPosition_{};
    std::uint32_t expectedBlocked_ = 0;
    bool prepareHud(const core::YamlContract::Node& hud,
        resource::ResourceManager& resources,
        const resource::ResourceSourceSet& sources,
        const core::pmr::String& font,
        const core::pmr::String& metadata,
        const core::pmr::String& image);
    core::pmr::String hudObject_, collectKey_, smokeKey_;
    renderer::SpriteAtlasLease hudAtlas_;

    // Each field owns the bounded set of pre-laid-out variants selectable at runtime.
    struct HudBinding {
        core::pmr::String field;
        bool boolean = false;
        core::pmr::Vector<core::pmr::Vector<renderer::SpriteInstance>> variants;
    };

    core::pmr::Vector<HudBinding> hudBindings_;
    std::uint32_t hudCapacity_ = 0;
    float headerHeight_ = 0;
    core::pmr::Vector<renderer::SpriteInstance> activeGlyphs_, inactiveGlyphs_;
    core::pmr::String shader_, atlas_, keyboardTarget_, audio_, cueObject_, smokeScene_;
    core::pmr::String animation_, animatedObject_, burstObject_;
    scene2d::ParticleEmitter2DEditorProperties burst_;
    std::uint32_t burstCount_ = 0, smokeFrames_ = 1;
    core::pmr::Vector<core::Vec2> smokeClicks_;
    std::uint32_t width_ = 0, height_ = 0, maxSprites_ = 0, stagingBytes_ = 0;
    float pixelsPerUnit_ = 0;
};

} // namespace arp::player
