#include "2d/physics_components.h"
#include "2d/scene_component_factory.h"
#include "2d/scene_contact_batch.h"
#include "2d/scene_sprite_extractor.h"
#include "2d/screen_canvas_component.h"
#include "core/io/filesystem_path.h"
#include "core/math.h"
#include "core/math/seeded_random.h"
#include "core/time/game_clock.h"
#include "logic.h"
#include "physics/2d/physics_world_2d.h"
#include "resource/audio_source_component.h"
#include "scene/component_factory.h"
#include "scene/runtime_components.h"
#include "scene/script_component_module.h"
#include "scene/script_world_bindings.h"
#include "script/runtime/script_session.h"
#include "sprite_assets.h"
#include "sprite_view.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <optional>
#include <string_view>

namespace {
using namespace arp;

int canvasMarker(
    scene::Scene& level, script::ScriptSession& session, float ppu, core::Vec3 target, bool rotate)
{
    const auto turn = core::Mat4::rotation(core::Quat::fromYawPitchRoll(0, 0, 90));
    script::Value result;
    if (!session.call("place_marker",
            {script::makeFloat(ppu), script::Value(target), rotate, script::Value(turn)},
            result)) {
        std::fprintf(stderr, "ARP-MIXED2D-CANVAS %s\n", session.diagnostic().c_str());
        return 1;
    }
    auto* hud = level.findObjectByName("HUD");
    auto* canvas = hud ? hud->getComponent<scene2d::ScreenCanvas2DComponent>() : nullptr;
    const auto* marker = level.findObjectByName("Marker");
    if (!canvas || !marker || marker->parentId() != hud->id() || !canvas->applyCamera({0, 0})) {
        std::fputs("ARP-CANVAS-SETUP\n", stderr);
        return 1;
    }
    const auto pixels = marker->local_transform().translation;
    const auto before = marker->world_transform().translation;
    if (!canvas->applyCamera({3, -2})) {
        std::fputs("ARP-CANVAS-CAMERA\n", stderr);
        return 1;
    }
    const auto after = marker->world_transform().translation;
    if (!std::isfinite(before.x) || !std::isfinite(before.y) || !std::isfinite(after.x)
        || !std::isfinite(after.y)) {
        std::fputs("ARP-CANVAS-RANGE\n", stderr);
        return 1;
    }
    std::printf("{\"pixels\":[%.9g,%.9g],\"before\":[%.9g,%.9g],\"after\":[%.9g,%.9g]}\n",
        pixels.x,
        pixels.y,
        before.x,
        before.y,
        after.x,
        after.y);
    return 0;
}

int turnMount(scene::Scene& level, script::ScriptSession& session, double progress, bool reverse)
{
    const auto goal = core::Quat::fromYawPitchRoll(0, 0, 90);
    script::Value result;
    if (!session.call("turn_mount", {script::makeFloat(progress), script::Value(goal)}, result)) {
        std::fprintf(stderr, "ARP-TURN-SETUP %s\n", session.diagnostic().c_str());
        return 1;
    }
    const auto* pivot = level.findObjectByName("Pivot");
    const auto* tip = level.findObjectByName("Tip");
    if (!pivot || !tip || tip->parentId() != pivot->id()) {
        std::fputs("ARP-TURN-HIERARCHY\n", stderr);
        return 1;
    }
    const auto pose = pivot->local_transform();
    const auto translation = core::Mat4::translation(pose.translation);
    const auto rotation = core::Mat4::rotation(pose.rotation);
    if (!session.call("project_tip",
            {script::Value(translation),
                script::Value(rotation),
                script::Value(tip->local_transform().translation),
                reverse},
            result)
        || !result.is<core::Vec3>()) {
        std::fprintf(stderr, "ARP-TURN-PROJECT %s\n", session.diagnostic().c_str());
        return 1;
    }
    const auto actual = tip->world_transform().translation;
    const auto projected = result.cast<core::Vec3>();
    if (!(core::length(actual - projected) <= 1e-5f)) {
        std::fprintf(stderr,
            "ARP-TURN-ORDER scene=%g,%g,%g matrix=%g,%g,%g\n",
            actual.x,
            actual.y,
            actual.z,
            projected.x,
            projected.y,
            projected.z);
        return 1;
    }
    std::printf(
        "{\"progress\":%.9g,\"tip\":[%.9g,%.9g,%.9g]}\n", progress, actual.x, actual.y, actual.z);
    return 0;
}

int timeline(scene::Scene& level,
    core::GameClock& clock,
    script::ScriptSession& session,
    std::string_view mode)
{
    const auto reference = script::Value::native_reference(&clock);
    const auto action = script::makeString(mode);
    script::Value result;
    if (!session.call("setup_clock", {reference, action}, result) || !result.is<bool>()
        || !result.cast<bool>()) {
        std::fprintf(stderr, "ARP-MIXED2D-CLOCK-SETUP %s\n", session.diagnostic().c_str());
        return 1;
    }
    const auto checked = [](const scene::SceneUpdateResult& step) {
        if (!step.ok())
            std::fprintf(stderr, "ARP-MIXED2D-CLOCK-SCENE %s\n", step.diagnostic().message.c_str());
        return step.ok();
    };
    // Root, Cooldown and Panel: three transforms, Countdown, timer and two tweens.
    constexpr unsigned objects = 3, components = 7;
    constexpr float realSeconds = .25f;
    for (int index = 0; index < 4; ++index) {
        if (!session.call("clock_input", {reference, action, index}, result) || !result.is<bool>()
            || !result.cast<bool>()) {
            std::fprintf(stderr, "ARP-MIXED2D-CLOCK-INPUT %s\n", session.diagnostic().c_str());
            return 1;
        }
        core::FixedStepFrame frame;
        if (!clock.advance(realSeconds, frame)) {
            std::fputs("ARP-MIXED2D-CLOCK-ADVANCE\n", stderr);
            return 1;
        }
        const auto start = clock.ticks() - frame.steps;
        for (unsigned i = 0; i < frame.steps; ++i) {
            const auto tick = start + i + 1;
            if (!checked(level.fixedUpdate({float(frame.stepSeconds), tick, objects, components}))
                || !checked(level.dispatchEvents({0, tick, objects, components})))
                return 1;
            if (clock.paused()) {
                // A timer handler can interrupt the batch. Keep the remaining debt.
                if (!clock.returnUnexecutedSteps(frame.steps - i - 1)) {
                    std::fputs("ARP-MIXED2D-CLOCK-RETURN\n", stderr);
                    return 1;
                }
                break;
            }
        }
        // Report only executed game time. UI still receives one real delta per frame.
        const auto elapsed = float((clock.ticks() - start) * frame.stepSeconds);
        if (!checked(level.update({elapsed, unsigned(index), objects, components, realSeconds})))
            return 1;
        if (!session.call("clock_report", {}, result) || !result.is<core::pmr::String>()) {
            std::fprintf(stderr, "ARP-MIXED2D-CLOCK-REPORT %s\n", session.diagnostic().c_str());
            return 1;
        }
        std::printf("ARP-MIXED2D-CLOCK frame=%d %s debt=%g\n",
            index,
            result.cast<const core::pmr::String&>().c_str(),
            clock.debtSeconds());
    }
    return 0;
}

int label(scene::Scene& level,
    resource::ResourceManager& resources,
    script::ScriptSession& session,
    int score,
    bool missing,
    bool characters,
    const std::filesystem::path& assets,
    bool render,
    bool show,
    const core::pmr::String& capturePath)
{
    script::Value result;
    if (!session.call("score_characters", {}, result) || !result.is<core::pmr::String>()) {
        std::fprintf(stderr, "ARP-MIXED2D-CHARACTERS %s\n", session.diagnostic().c_str());
        return 1;
    }
    const auto& repertoire = result.cast<const core::pmr::String&>();
    // Export without touching the old font: it may not cover the new script.
    if (characters) {
        std::fwrite(repertoire.data(), 1, repertoire.size(), stdout);
        return 0;
    }
    project::SceneFont font;
    if (font.load(resources, assets, repertoire))
        return 1;
    if (!session.call("create_score", {}, result) || !result.is<bool>() || !result.cast<bool>()
        || !session.call("update_score", {score, missing}, result) || !result.is<bool>()
        || !result.cast<bool>()) {
        std::fprintf(stderr, "ARP-MIXED2D-LABEL-SCRIPT %s\n", session.diagnostic().c_str());
        return 1;
    }
    auto* owner = level.findObjectByName("Score");
    auto* text = owner ? owner->getComponent<scene2d::SpriteTextComponent>() : nullptr;
    if (!text || !text->layout().glyphCount()) {
        std::fputs("ARP-MIXED2D-LABEL-COMPONENT\n", stderr);
        return 1;
    }
    constexpr float ppu = project::scriptViewPixelsPerUnit;
    font.center(*owner, *text, ppu);
    scene2d::SceneSpriteExtractor extractor(resources, project::SceneFont::budget);
    if (!extractor.extract(level, level.extractTraversalSnapshot({2}))
        || extractor.items().size() != text->layout().glyphCount()) {
        std::fputs("ARP-MIXED2D-LABEL-EXTRACT\n", stderr);
        return 1;
    }
    if (render) {
        constexpr float w = project::SpriteView::width / ppu;
        constexpr float h = project::SpriteView::height / ppu;
        project::SpriteView screen{resources,
            resources.find<scene2d::SpriteAtlasResource>(project::SceneFont::fontAtlasId),
            extractor.items(),
            {-w / 2, -h / 2, w, h},
            "Script Label",
            "ARP-MIXED2D-"};
        if (screen.render(assets.parent_path(), show, capturePath))
            return 1;
    }
    const auto& first = extractor.items().front();
    std::printf("ARP-MIXED2D-LABEL score=%d glyphs=%zu layer=%d tint=%g,%g,%g\n",
        score,
        extractor.items().size(),
        first.sorting.layer,
        first.color.x,
        first.color.y,
        first.color.z);
    return 0;
}

int sound(scene::Scene& level,
    resource::ResourceManager& resources,
    audio::AudioSystem& mixer,
    script::ScriptSession& session,
    std::string_view mode,
    const std::filesystem::path& assets)
{
    constexpr auto id = "2b730142-349c-4902-b124-6295bffe4ecb";
    resource::ResourceLoadContext limits;
    limits.maxDecodedBytes = 64u * 1024 * 1024;
    const auto loaded =
        resources.load<resource::AudioClipResource>(limits, id, assets / "cue.arpaudio");
    const auto clip = resources.find<resource::AudioClipResource>(id);
    if (!loaded.success || !clip.ready()) {
        std::fprintf(stderr, "ARP-MIXED2D-CUE %s\n", loaded.diagnostics.c_str());
        return 1;
    }
    const std::string_view key = mode == "missing" ? "77eecdfa-0a97-4a38-bb08-9346e915d474" : id;
    script::Value result;
    if (!session.call("start_sound",
            {script::makeString(key), static_cast<int>(audio::AudioBus::Sfx)},
            result)
        || !result.is<bool>() || !result.cast<bool>()) {
        std::fprintf(stderr, "ARP-MIXED2D-START %s\n", session.diagnostic().c_str());
        return 1;
    }
    auto* actor = level.findObjectByName("Beacon");
    auto* source = actor ? actor->getComponent<resource::AudioResourceSourceComponent>() : nullptr;
    if (!source || !source->voice().valid()) {
        std::fputs("ARP-MIXED2D-VOICE\n", stderr);
        return 1;
    }
    const auto voice = source->voice();
    // Offline mixer: measure one complete iteration, including any leading silence.
    constexpr unsigned frames = 512;
    std::array<float, frames * audio::kAudioOutputChannels> block;
    float peak = 0;
    for (auto left = clip.get()->view().frameCount; left;) {
        const auto count = static_cast<unsigned>(std::min<std::uint64_t>(left, frames));
        mixer.render(block.data(), count);
        for (unsigned i = 0; i < count * audio::kAudioOutputChannels; ++i)
            peak = std::max(peak, std::abs(block[i]));
        left -= count;
    }
    // A one-shot only reports completion when the mixer asks for the next frame.
    mixer.render(block.data(), 1);
    if (mixer.telemetry().activeVoices != 1) {
        std::fputs("ARP-MIXED2D-LOOP\n", stderr);
        return 1;
    }
    if (mode == "unload") {
        // The observer requests a stop; the mixer still owns its borrowed PCM view.
        if (resources.unload(id).success || !clip.ready()) {
            std::fputs("ARP-MIXED2D-EARLY-UNLOAD\n", stderr);
            return 1;
        }
    } else if (!session.call("end_sound", {mode == "destroy"}, result) || !result.is<bool>()
        || !result.cast<bool>()) {
        std::fprintf(stderr, "ARP-MIXED2D-END %s\n", session.diagnostic().c_str());
        return 1;
    }
    mixer.render(block.data(), frames);
    if (!mixer.completionObserved(voice) || mixer.telemetry().activeVoices
        || (level.findObjectByName("Beacon") == nullptr) != (mode == "destroy")
        || std::any_of(block.begin(),
            block.end(),
            [](float sample) {
                return sample != 0;
            })
        || !resources.unload(id).success || clip.ready()) {
        std::fputs("ARP-MIXED2D-RELEASE\n", stderr);
        return 1;
    }
    std::printf("ARP-MIXED2D-SOUND mode=%s peak=%.9g active=0 unloaded=1\n", mode.data(), peak);
    return 0;
}

int sprites(scene::Scene& level,
    resource::ResourceManager& resources,
    script::ScriptSession& session,
    std::string_view mode,
    const std::filesystem::path& assets,
    bool render,
    bool show,
    const core::pmr::String& capturePath)
{
    using namespace scene2d;
    project::SpriteAssets bindings(resources);
    const bool finish = mode == "front" || mode == "behind" || mode == "loop";
    const bool loop = !finish || mode == "loop";
    if (!bindings.load(assets, true, true) || !bindings.loadClip(loop)) {
        std::fputs("ARP-MIXED2D-ASSET\n", stderr);
        return 1;
    }
    script::Value result;
    if (!session.call("setup_visual",
            {script::makeString(mode),
                script::makeString(std::string_view{project::spriteFrames[0].id}),
                script::makeString(std::string_view{bindings.clipId}),
                script::makeString(std::string_view{bindings.effectId})},
            result)
        || !result.is<bool>() || !result.cast<bool>()) {
        std::fprintf(stderr, "ARP-MIXED2D-SETUP %s\n", session.diagnostic().c_str());
        return 1;
    }
    // Root + actor, two transforms, renderer, animation and emitter.
    // The lesson gives the clip one second at 16 Hz, then samples after two more ticks.
    constexpr unsigned completionLimit = 16;
    unsigned completedAt = 0;
    unsigned sampleAt = finish ? completionLimit : 2;
    for (unsigned tick = 0; tick < sampleAt; ++tick) {
        if (!finish && tick
            && (!session.call("move_visual", {}, result) || !result.is<bool>()
                || !result.cast<bool>())) {
            std::fprintf(stderr, "ARP-MIXED2D-MOVE %s\n", session.diagnostic().c_str());
            return 1;
        }
        const auto step = level.fixedUpdate({0.0625, tick, 2, 5});
        if (!step.ok()) {
            std::fprintf(stderr, "ARP-MIXED2D-FIXED %s\n", step.diagnostic().message.c_str());
            return 1;
        }
        if (finish && !completedAt) {
            if (!session.call("finish_visual",
                    {script::makeString(std::string_view{bindings.clipId}), mode == "behind"},
                    result)
                || !result.is<bool>()) {
                std::fprintf(stderr, "ARP-MIXED2D-FINISH %s\n", session.diagnostic().c_str());
                return 1;
            }
            if (result.cast<bool>()) {
                completedAt = tick + 1;
                sampleAt = completedAt + 2;
            }
        }
    }
    if (finish && !completedAt) {
        std::fputs("ARP-MIXED2D-NOT-COMPLETE check loop, speed and clip duration\n", stderr);
        return 1;
    }
    auto* actor = level.findObjectByName("Actor");
    auto* animation = actor ? actor->getComponent<SpriteAnimationComponent>() : nullptr;
    SceneSpriteExtractor extractor(resources, 2);
    if (!animation || !extractor.extract(level, level.extractTraversalSnapshot({2}))
        || extractor.items().size() != 2) {
        std::fputs("ARP-MIXED2D-EXTRACT\n", stderr);
        return 1;
    }
    const auto& items = extractor.items();
    const auto* emitter = actor->getComponent<ParticleEmitter2DComponent>();
    const auto matchesEmitter = [emitter](const auto& item) {
        return item.sorting.layer == emitter->layer() && item.sorting.order == emitter->order();
    };
    if (!emitter || matchesEmitter(items[0]) == matchesEmitter(items[1])) {
        std::fputs("ARP-MIXED2D-LAYERS\n", stderr);
        return 1;
    }
    const auto& particle = matchesEmitter(items[0]) ? items[0] : items[1];
    if (mode == "tune") {
        const auto snapshot = emitter->editorAuthoringProperties();
        const auto& settings = snapshot.cast<const ParticleEmitter2DEditorProperties&>();
        if (settings.spriteId != project::spriteFrames[0].id || !emitter->sprite().ready()) {
            std::fputs("ARP-MIXED2D-TUNE-SPRITE\n", stderr);
            return 1;
        }
        std::printf(
            "ARP-MIXED2D-TUNE size=%g lifetime=%g\n", settings.size, settings.lifetimeSeconds);
    }
    if (render) {
        constexpr float w = project::SpriteView::width / project::scriptViewPixelsPerUnit;
        constexpr float h = project::SpriteView::height / project::scriptViewPixelsPerUnit;
        const core::pmr::String title = core::pmr::String("Script Sprites: ").append(mode);
        project::SpriteView preview{resources,
            resources.find<SpriteAtlasResource>(project::atlasId),
            items,
            {-w / 2, -h / 2, w, h},
            title.c_str(),
            "ARP-MIXED2D-"};
        if (preview.render(assets.parent_path(), show, capturePath))
            return 1;
    }
    if (finish) {
        std::printf("ARP-MIXED2D-FINISH tick=%u rest=%u layer=%d order=%d\n",
            completedAt,
            animation->animator().frame(),
            particle.sorting.layer,
            particle.sorting.order);
        return 0;
    }
    std::printf("ARP-MIXED2D-SPRITES frame=%u actor=%g particle=%g\n",
        animation->animator().frame(),
        actor->local_transform().translation.x,
        particle.world.translation.x);
    return 0;
}

int jointTrial(scene::Scene& level,
    physics2d::PhysicsWorld2D& world,
    script::ScriptSession& session,
    std::string_view mode,
    resource::ResourceManager& resources,
    const std::filesystem::path& assets,
    bool render,
    bool show,
    const core::pmr::String& capturePath)
{
    script::Value result;
    if (!session.call("setup_joint", {script::makeString(mode)}, result) || !result.is<bool>()
        || !result.cast<bool>()) {
        std::fprintf(stderr,
            "ARP-MIXED2D-JOINT-SETUP %s %s\n",
            world.diagnostic() ? world.diagnostic() : "",
            session.diagnostic().c_str());
        return 1;
    }
    auto* item = level.findObjectByName("Carriage");
    auto* body = item ? item->getComponent<physics2d::RigidBody2DComponent>() : nullptr;
    if (!body || world.telemetry().joints != (mode == "free" ? 0u : 1u)) {
        std::fputs("ARP-MIXED2D-JOINT-BINDING\n", stderr);
        return 1;
    }
    for (unsigned tick = 0; tick < 60; ++tick) {
        body->beforeStep();
        if (!world.step() || !body->afterStep() || !body->synchronize(level, 1)) {
            std::fprintf(stderr, "ARP-MIXED2D-STEP %s\n", world.diagnostic());
            return 1;
        }
    }
    const auto position = item->world_transform().translation;
    if (!session.call("read_joint", {}, result) || !result.is<physics2d::BodyState>()) {
        std::fprintf(stderr, "ARP-MIXED2D-JOINT-READ %s\n", session.diagnostic().c_str());
        return 1;
    }
    const auto state = result.cast<const physics2d::BodyState&>();
    if (position.x != state.position.x || position.y != state.position.y) {
        std::fputs("ARP-MIXED2D-JOINT-SYNC\n", stderr);
        return 1;
    }
    if (render) {
        project::SpriteAssets bindings(resources);
        if (!bindings.load(assets, false, false)
            || !session.call("mark_joint",
                {script::makeString(std::string_view{project::spriteFrames[0].id})},
                result)
            || !result.is<bool>() || !result.cast<bool>()) {
            std::fprintf(stderr, "ARP-MIXED2D-JOINT-MARKERS %s\n", session.diagnostic().c_str());
            return 1;
        }
        scene2d::SceneSpriteExtractor extractor(resources, 2);
        if (!extractor.extract(level, level.extractTraversalSnapshot({3}))
            || extractor.items().size() != 2) {
            std::fputs("ARP-MIXED2D-JOINT-EXTRACT\n", stderr);
            return 1;
        }
        constexpr float w = project::SpriteView::width / project::scriptViewPixelsPerUnit;
        constexpr float h = project::SpriteView::height / project::scriptViewPixelsPerUnit;
        project::SpriteView screen{resources,
            resources.find<scene2d::SpriteAtlasResource>(project::atlasId),
            extractor.items(),
            {1 - w / 2, -h / 2, w, h},
            "Joint Snapshot",
            "ARP-MIXED2D-"};
        if (screen.render(assets.parent_path(), show, capturePath))
            return 1;
    }
    std::printf("ARP-MIXED2D-JOINT mode=%s joints=%u x=%g y=%g angle=%g vx=%g\n",
        mode.data(),
        unsigned(world.telemetry().joints),
        state.position.x,
        state.position.y,
        state.angle,
        state.velocity.x);
    return 0;
}

int simulate(scene::Scene& level,
    physics2d::PhysicsWorld2D& world,
    const physics2d::WorldConfig& config,
    script::ScriptSession& session,
    double speed,
    std::string_view mode)
{
    const bool hooks = !mode.empty();
    script::Value result;
    if (!session.call("setup_contact", {speed, hooks, mode == "trigger"}, result)) {
        std::fprintf(stderr, "ARP-MIXED2D-SETUP %s\n", session.diagnostic().c_str());
        return 1;
    }
    auto* mover = level.findObjectByName("Mover");
    auto* target = level.findObjectByName("Target");
    if (!mover || !target || !target->getComponent<physics2d::RigidBody2DComponent>()
        || !result.is<int>() || result.cast<int>() != 2 || level.objects().size() != 2) {
        std::fputs("ARP-MIXED2D-BODIES expected Mover and Target\n", stderr);
        return 1;
    }

    const auto movingId = mover->id(), targetId = target->id();
    physics2d::SceneContactBatch batch(config.maxEvents);
    constexpr int ticks = 60;
    int first = 0;
    for (int tick = 1; tick <= ticks && !first; ++tick) {
        // Root Transform plus two objects with Transform, body, collider and Listener.
        const scene::SceneUpdateOptions step{config.fixedSeconds, unsigned(tick), 1 + 2, 1 + 2 * 4};
        if (hooks) {
            const auto fixed = level.fixedUpdate(step);
            if (!fixed.ok()) {
                std::fprintf(stderr,
                    "ARP-MIXED2D-FIXED tick=%d %s\n",
                    tick,
                    fixed.diagnostic().message.c_str());
                return 1;
            }
        }
        mover = level.findObject(movingId);
        auto* body = mover ? mover->getComponent<physics2d::RigidBody2DComponent>() : nullptr;
        if (!body || !level.findObject(targetId)) {
            std::fputs("ARP-MIXED2D-BODIES\n", stderr);
            return 1;
        }
        body->beforeStep();
        if (!world.step() || !body->afterStep() || !body->synchronize(level, 1)) {
            std::fprintf(stderr, "ARP-MIXED2D-STEP %s\n", world.diagnostic());
            return 1;
        }
        if (const auto* issue = batch.collect(world, level)) {
            std::fprintf(stderr, "%s\n", issue);
            return 1;
        }
        if (hooks && !batch.events().empty()) {
            const auto dispatched = level.dispatchPhysicsEvents(batch.events(), step);
            if (!dispatched.ok()) {
                std::fprintf(
                    stderr, "ARP-MIXED2D-DISPATCH %s\n", dispatched.diagnostic().message.c_str());
                return 1;
            }
        } else if (!hooks) {
            for (const auto& event : batch.events())
                if (event.target == movingId && event.other == targetId
                    && std::string_view(event.hook) == "on_collision_enter")
                    first = tick;
        }
    }

    // Only IDs survive script callbacks. Resolve the objects again for readback.
    mover = level.findObject(movingId);
    target = level.findObject(targetId);
    if (!mover || !target) {
        std::fputs("ARP-MIXED2D-BODIES\n", stderr);
        return 1;
    }
    const float x = mover->world_transform().translation.x;
    if (hooks) {
        core::pmr::String a, b;
        const auto history = [&](scene::GameObjectId id, core::pmr::String& trace) {
            auto* object = level.findObject(id);
            if (!object || !session.call("history", {object->nativeReflectionObject()}, result)
                || !result.is<core::pmr::String>())
                return false;
            trace = result.cast<const core::pmr::String&>();
            return true;
        };
        if (!history(movingId, a) || !history(targetId, b)) {
            std::fprintf(stderr, "ARP-MIXED2D-HISTORY %s\n", session.diagnostic().c_str());
            return 1;
        }
        std::printf("ARP-GAME-READY mixed2d mover=%s target=%s x=%g\n", a.c_str(), b.c_str(), x);
        return 0;
    }
    int points = 0;
    if (first) {
        if (!session.call("contact_points", {first}, result) || !result.is<int>()) {
            std::fprintf(stderr, "ARP-MIXED2D-SCORE %s\n", session.diagnostic().c_str());
            return 1;
        }
        points = result.cast<int>();
    }
    std::printf("ARP-GAME-READY mixed2d contactTick=%d points=%d x=%g\n", first, points, x);
    return 0;
}
} // namespace

int main(int argc, char** argv)
{
    using namespace arp;
    if (argc == 2 && std::string_view(argv[1]) == "--check-sprites")
        return project::SpriteAssets::checkPackage(
            std::filesystem::absolute(argv[0]).parent_path() / "assets");
    const bool contact = argc == 3 && std::string_view(argv[1]) == "--contact";
    const bool hooks = argc > 1 && std::string_view(argv[1]) == "--hooks";
    const bool cast = argc > 1 && std::string_view(argv[1]) == "--cast";
    const bool polygon = argc > 1 && std::string_view(argv[1]) == "--polygon";
    const bool joint = argc > 1 && std::string_view(argv[1]) == "--joint";
    const bool visual = argc > 1 && std::string_view(argv[1]) == "--sprites";
    const bool text = argc > 1 && std::string_view(argv[1]) == "--label";
    const bool characters = argc == 2 && std::string_view(argv[1]) == "--font-characters";
    const bool audioMode = argc > 1 && std::string_view(argv[1]) == "--sound";
    const bool timing = argc > 1 && std::string_view(argv[1]) == "--clock";
    const bool steering = argc > 1 && std::string_view(argv[1]) == "--steer";
    const bool turning = argc > 1 && std::string_view(argv[1]) == "--turn";
    const bool canvas = argc > 1 && std::string_view(argv[1]) == "--canvas";
    const bool sceneMode = hooks || cast || polygon || joint || visual || audioMode || text
        || characters || timing || steering || turning || canvas;
    const std::string_view mode = sceneMode && argc >= 3 ? argv[2] : "";
    const bool canRender = visual || text || joint;
    const bool render = canRender && argc == 4 && std::string_view(argv[3]) == "--render";
    const bool show = canRender && argc == 4 && std::string_view(argv[3]) == "--show";
    const bool capture =
        canRender && argc == 5 && std::string_view(argv[3]) == "--capture" && *argv[4];
    if (polygon
        && (argc != 3
            || (mode != "compare" && mode != "filtered" && mode != "miss" && mode != "winding"
                && mode != "short" && mode != "zero"))) {
        std::fputs("ARP-MIXED2D-MODE expected --polygon compare|filtered|miss|winding|short|zero\n",
            stderr);
        return 2;
    }
    if (joint
        && ((argc != 3 && !render && !show && !capture)
            || (mode != "free" && mode != "distance" && mode != "hinge" && mode != "slider"
                && mode != "invalid"))) {
        std::fputs(
            "ARP-MIXED2D-MODE expected --joint free|distance|hinge|slider|invalid\n", stderr);
        return 2;
    }
    if (timing
        && (argc != 3
            || (mode != "run" && mode != "once" && mode != "pause" && mode != "slow"
                && mode != "interrupt" && mode != "invalid" && mode != "auto-timer"
                && mode != "auto-tween"))) {
        std::fputs(
            "ARP-MIXED2D-MODE expected --clock run|once|pause|slow|interrupt|invalid|auto-timer|auto-tween\n",
            stderr);
        return 2;
    }
    if (audioMode
        && (argc != 3
            || (mode != "stop" && mode != "destroy" && mode != "unload" && mode != "missing"))) {
        std::fputs("ARP-MIXED2D-MODE expected --sound stop|destroy|unload|missing\n", stderr);
        return 2;
    }
    int score = 0;
    if (text) {
        const auto parsed = std::from_chars(mode.data(), mode.data() + mode.size(), score);
        if ((argc != 3 && !show && !render && !capture)
            || (mode != "missing"
                && (parsed.ec != std::errc{} || parsed.ptr != mode.data() + mode.size()
                    || score < 0))) {
            std::fputs("ARP-MIXED2D-MODE expected --label <nonnegative score>|missing\n", stderr);
            return 2;
        }
    }
    if (visual
        && ((argc != 3 && !render && !show && !capture)
            || (mode != "local" && mode != "world" && mode != "paused" && mode != "missing"
                && mode != "front" && mode != "behind" && mode != "loop" && mode != "tune"
                && mode != "bad-life"))) {
        std::fputs(
            "ARP-MIXED2D-MODE expected --sprites local|world|paused|missing|front|behind|loop|tune|bad-life "
            "[--show|--render|--capture prefix]\n",
            stderr);
        return 2;
    }
    int selection = 0;
    if (cast && mode == "pick" && argc == 4) {
        const std::string_view input = argv[3];
        const auto end = input.data() + input.size();
        const auto parsed = std::from_chars(input.data(), end, selection);
        if (parsed.ec != std::errc{} || parsed.ptr != end) {
            std::fputs("ARP-MIXED2D-MODE expected --cast pick <integer>\n", stderr);
            return 2;
        }
    } else if (cast
        && (argc != 3 || (mode != "ray" && mode != "sweep" && mode != "miss" && mode != "stale"))) {
        std::fputs("ARP-MIXED2D-MODE expected --cast ray|sweep|miss|stale|pick <index>\n", stderr);
        return 2;
    }
    if (hooks && (argc != 3 || (mode != "collision" && mode != "trigger"))) {
        std::fputs("ARP-MIXED2D-MODE expected --hooks collision|trigger\n", stderr);
        return 2;
    }
    // ArpScript float uses a double at the ScriptSession call boundary.
    double value = 4;
    std::optional<core::SeededRandom> random;
    double radius = 0, travel = 0;
    float ppu = 0;
    core::Vec3 markerTarget{};
    if (steering || turning || canvas) {
        const auto parse = [](std::string_view text, auto& number) {
            const auto end = text.data() + text.size();
            const auto read = std::from_chars(text.data(), end, number);
            return read.ec == std::errc{} && read.ptr == end;
        };
        if (canvas) {
            if ((argc != 5 && !(argc == 6 && std::string_view(argv[5]) == "rotate"))
                || !parse(mode, ppu) || !parse(argv[3], markerTarget.x)
                || !parse(argv[4], markerTarget.y) || !std::isfinite(ppu)
                || !std::isfinite(markerTarget.x) || !std::isfinite(markerTarget.y)) {
                std::fputs("ARP-CANVAS-ARGS expected --canvas <ppu> <dx> <dy> [rotate]\n", stderr);
                return 2;
            }
        } else if (turning) {
            if ((argc != 3 && !(argc == 4 && std::string_view(argv[3]) == "reverse"))
                || !parse(mode, value) || !std::isfinite(value) || value < 0 || value > 1) {
                std::fputs("ARP-TURN-ARGS expected --turn <progress in [0,1]> [reverse]\n", stderr);
                return 2;
            }
        } else {
            std::uint64_t seed = 0;
            if (argc != 5 || !parse(argv[2], seed) || !parse(argv[3], radius)
                || !parse(argv[4], travel) || !std::isfinite(radius) || !std::isfinite(travel)
                || radius < 0 || travel < 0) {
                std::fputs("ARP-STEER-ARGS expected --steer <seed> <radius> <travel>\n", stderr);
                return 2;
            }
            random.emplace(seed);
        }
    } else if (!sceneMode) {
        const std::string_view input = contact ? argv[2] : argc == 2 ? argv[1] : "";
        const auto end = input.data() + input.size();
        const auto parsed = std::from_chars(input.data(), end, value);
        if (parsed.ec != std::errc{} || parsed.ptr != end || !std::isfinite(value)
            || std::abs(value) > 10) {
            std::fputs(contact ? "ARP-MIXED2D-SPEED expected speed in [-10,10]\n"
                               : "ARP-MIXED2D-POSITION expected x in [-10,10]\n",
                stderr);
            return 2;
        }
    }
    // The script service borrows this world. Destroy the session and scope before it.
    physics2d::WorldConfig config{{0, 0}, 32, 32, 8, 32, 64, 32, 16, 4, 1.f / 60};
    auto world = core::makeShared<physics2d::PhysicsWorld2D>(config);
    if (!world->valid()) {
        std::fprintf(stderr, "ARP-MIXED2D-WORLD %s\n", world->diagnostic());
        return 1;
    }

    resource::ResourceManager resources;
    core::GameClock gameClock(.125, 4);
    audio::AudioSystem mixer({1, false});
    resource::AudioPlaybackRegistry playback(resources, mixer);
    scene::SceneComponentFactory factory;
    scene::MainSceneRegistry scenes;
    scene::Scene level("Range");
    if (contact || (sceneMode && !steering && !turning)) {
        bool registered;
        if (canvas) {
            registered = factory.add("ScreenCanvas2DComponent", [] {
                return core::makeUnique<scene2d::ScreenCanvas2DComponent>();
            });
        } else if (timing) {
            level.configureEventCapacity(4);
            registered = factory.add("TimerComponent", [mode] {
                auto timer = core::makeUnique<scene::TimerComponent>(4);
                if (mode == "auto-timer") {
                    scene::TimerComponentEditorProperties settings;
                    settings.startOnEnable = true;
                    settings.eventName = "pulse";
                    if (!timer->applyEditorAuthoringProperties(script::Value(settings)))
                        timer.reset();
                }
                return timer;
            }) && factory.add("TweenComponent", [mode] {
                auto tween = core::makeUnique<scene::TweenComponent>();
                if (mode == "auto-tween") {
                    scene::TweenComponentEditorProperties settings;
                    settings.startOnEnable = true;
                    if (!tween->applyEditorAuthoringProperties(script::Value(settings)))
                        tween.reset();
                }
                return tween;
            });
        } else if (text || characters)
            registered = factory.add("SpriteTextComponent", [&resources] {
                auto component = core::makeUnique<scene2d::SpriteTextComponent>([&resources] {
                    return &resources;
                });
                if (!project::SceneFont::bind(*component, "0", 0))
                    component.reset();
                return component;
            });
        else if (audioMode)
            registered = factory.add("AudioResourceSourceComponent", [&playback] {
                return core::makeUnique<resource::AudioResourceSourceComponent>(playback);
            });
        else if (visual)
            registered = scene2d::registerSpriteComponents(factory, resources, 4, 1);
        else
            registered = factory.add("RigidBody2DComponent", [world] {
                return core::makeUnique<physics2d::RigidBody2DComponent>(world);
            });
        if (registered && joint)
            registered = factory.add("Joint2DComponent", [world] {
                return core::makeUnique<physics2d::Joint2DComponent>(world);
            });
        if (registered && joint && (render || show || capture))
            registered = factory.add("SpriteRendererComponent", [] {
                return core::makeUnique<scene2d::SpriteRendererComponent>(
                    scene2d::SpriteRendererComponentDesc{});
            });
        if (!registered) {
            std::fputs("ARP-MIXED2D-FACTORY\n", stderr);
            return 1;
        }
        level.setComponentFactory([&factory](auto&, const auto& name) {
            return factory.create(name);
        });
    } else if (!steering && !turning) {
        physics2d::BodyDesc target;
        target.objectId = 1;
        const auto body = world->createBody(target);
        physics2d::ShapeDesc circle;
        circle.radius = 0.5f;
        circle.filter.category = 2;
        circle.filter.mask = 1;
        if (!body || !world->createCollider(body, circle)) {
            std::fprintf(stderr, "ARP-MIXED2D-WORLD %s\n", world->diagnostic());
            return 1;
        }
    }
    script::ScriptPluginRuntimeScope scope;
    if (!scene::ScriptWorldBindings::install2D(scope, level, scenes, *world)) {
        std::fputs("ARP-MIXED2D-BINDINGS\n", stderr);
        return 1;
    }

    script::AotExecutionBudgetV5 budget;
    budget.instructionLimit = 100000;
    budget.recursionLimit = 64;
    budget.maxContainerValues = 1024;
    budget.maxCallArguments = 16;
    budget.maxFrameValues = 1024;
    budget.maxMemoryBytes = 16 * 1024 * 1024;
    budget.maxContinuationFrames = 64;
    script::ScriptComponentModule module;
    if (!module.load(gameScript,
            "logic",
            "9c63051a-0dc6-41e8-9d7a-aed13d03fe29",
            1,
            scope.modules(),
            {"arp_scene", "arp_scene2d"},
            budget,
            2)
        || !module.bind(level)) {
        std::fprintf(stderr, "ARP-MIXED2D-BUILD %s\n", module.diagnostic().c_str());
        return 1;
    }
    auto& session = module.session();
    if (canvas)
        return canvasMarker(level, session, ppu, markerTarget, argc == 6);
    if (turning)
        return turnMount(level, session, value, argc == 4);
    if (steering) {
        const auto stream = script::Value::native_reference(&*random);
        script::Value heading;
        if (!session.call(
                "steer", {stream, script::makeFloat(radius), script::makeFloat(travel)}, heading)
            || !heading.is<double>()) {
            std::fprintf(stderr, "ARP-MIXED2D-STEER %s\n", session.diagnostic().c_str());
            return 1;
        }
        const auto* courier = level.findObjectByName("Courier");
        if (!courier) {
            std::fputs("ARP-STEER-OBJECT\n", stderr);
            return 1;
        }
        const auto position = courier->local_transform().translation;
        if (!std::isfinite(position.x) || !std::isfinite(position.y)
            || !std::isfinite(heading.cast<double>())) {
            std::fputs("ARP-STEER-RANGE\n", stderr);
            return 1;
        }
        std::printf("{\"x\":%.9g,\"y\":%.9g,\"radians\":%.12g}\n",
            position.x,
            position.y,
            heading.cast<double>());
        return 0;
    }
    if (joint)
        return jointTrial(level,
            *world,
            session,
            mode,
            resources,
            std::filesystem::absolute(argv[0]).parent_path() / "assets",
            render || show || capture,
            show,
            capture ? core::FilePath::utf8(std::filesystem::absolute(argv[4]))
                    : core::pmr::String{});
    if (timing)
        return timeline(level, gameClock, session, mode);
    if (text || characters)
        return label(level,
            resources,
            session,
            score,
            mode == "missing",
            characters,
            std::filesystem::absolute(argv[0]).parent_path() / "assets",
            render || show || capture,
            show,
            capture ? core::FilePath::utf8(std::filesystem::absolute(argv[4]))
                    : core::pmr::String{});
    if (audioMode)
        return sound(level,
            resources,
            mixer,
            session,
            mode,
            std::filesystem::absolute(argv[0]).parent_path() / "assets");
    if (visual)
        return sprites(level,
            resources,
            session,
            mode,
            std::filesystem::absolute(argv[0]).parent_path() / "assets",
            render || show || capture,
            show,
            capture ? core::FilePath::utf8(std::filesystem::absolute(argv[4]))
                    : core::pmr::String{});
    if (contact || hooks)
        return simulate(level, *world, config, session, value, mode);
    script::Value result;
    if (polygon) {
        if (!session.call("polygon_queries", {script::makeString(mode)}, result)
            || !result.is<core::pmr::String>()) {
            const auto* diagnostic = world->diagnostic();
            std::fprintf(stderr,
                "ARP-MIXED2D-POLYGON %s %s\n",
                diagnostic ? diagnostic : "",
                session.diagnostic().c_str());
            return 1;
        }
        std::printf("ARP-MIXED2D-POLYGON %s\n", result.cast<const core::pmr::String&>().c_str());
        return 0;
    }
    if (cast) {
        if (!session.call("scan_path", {script::makeString(mode), selection}, result)
            || !result.is<core::pmr::String>()) {
            std::fprintf(stderr, "ARP-MIXED2D-CAST %s\n", session.diagnostic().c_str());
            return 1;
        }
        std::printf(
            "ARP-MIXED2D-CAST targets=%s\n", result.cast<const core::pmr::String&>().c_str());
        return 0;
    }
    const double x = value;
    if (!session.call("count_targets", {x}, result)) {
        std::fprintf(stderr, "ARP-MIXED2D-QUERY %s\n", session.diagnostic().c_str());
        return 1;
    }
    if (!result.is<int>() || result.cast<int>() < 0) {
        std::fputs("ARP-MIXED2D-RESULT expected nonnegative int\n", stderr);
        return 1;
    }
    std::printf("ARP-GAME-READY mixed2d x=%g hits=%d\n", x, result.cast<int>());
    return 0;
}
