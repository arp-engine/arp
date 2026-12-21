#include "2d/scene_sprite_extractor.h"
#include "2d/sprite_animation_component.h"
#include "audio/audio_cue_presenter.h"
#include "core/io/filesystem_path.h"
#include "core/io/versioned_yaml_store.h"
#include "core/text/utf8.h"
#include "core/time/game_clock.h"
#include "input/input.h"
#include "logic.h"
#include "platform/input_bridge.h"
#include "platform/render_system.h"
#include "platform/renderdoc_capture_scope.h"
#include "renderer/scene_2d_pipeline.h"
#include "resource/audio_playback_registry.h"
#include "scene/script_world_bindings.h"
#include "script/runtime/script_session.h"
#include "ui/ui_bitmap_font_resource.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <stdexcept>
#include <string_view>
#include <thread>

#if defined(__EMSCRIPTEN__)
#include "core/io/browser_save_slot.h"

#include <emscripten.h>
#elif defined(__APPLE__)
#import <Foundation/Foundation.h>
#endif

namespace {
using namespace arp;
using namespace scene2d;
using Clock = std::chrono::steady_clock;

constexpr unsigned width = 960, height = 540, drawLimit = 128;
constexpr double tickSeconds = 1.0 / 60;
constexpr auto art = "15d66a38-f602-4599-87f5-4c9c93b88a10";
constexpr auto background = "15d66a38-f602-4599-87f5-4c9c93b88a11";
constexpr auto beacon = "15d66a38-f602-4599-87f5-4c9c93b88a16";
constexpr auto spark = "15d66a38-f602-4599-87f5-4c9c93b88a17";
constexpr auto clip = "15d66a38-f602-4599-87f5-4c9c93b88a18";
constexpr auto trail = "15d66a38-f602-4599-87f5-4c9c93b88a19";
constexpr auto fontAtlas = "36236de0-5cd5-42b1-a6e1-9f25554dbcc5";
constexpr auto fontId = "5cb8fc7c-4ea2-4c37-b702-3dd4722a8fee";
constexpr auto spriteFont = "15d66a38-f602-4599-87f5-4c9c93b88a20";
constexpr auto music = "cb812271-f235-4c58-8f7c-0b4b7b026512";
constexpr auto chime = "2b730142-349c-4902-b124-6295bffe4ecb";

void require(bool ok, const char* diagnostic)
{
    if (!ok)
        throw std::runtime_error(diagnostic);
}

// Export every reachable label, including states not seen in a single replay.
struct HudText {
    static constexpr unsigned maxBytes = 32;
    static constexpr auto title = "SKY RELAY";
    static constexpr auto score = "LIGHTS ";
    static constexpr auto best = "BEST ";
    static constexpr auto lives = "LIVES ";
    static constexpr const char* status[] = {"IN FLIGHT", "PAUSED", "DELIVERED", "SIGNAL LOST"};

    static core::pmr::String characters()
    {
        core::pmr::String text(title);
        text.append(score).append(best).append(lives);
        for (auto label : status)
            text.append(label);
        text.append("0123456789");
        return text;
    }
};

struct Record {
    static constexpr auto type() { return "SkyRelay"; }

    static constexpr unsigned version() { return 1; }

    static bool validate(const core::YamlContract::Node& node, core::pmr::String& error)
    {
        core::YamlContract::onlyKeys(node, {"type", "contractVersion", "best"});
        if (core::YamlContract::uint32(node, "best") > 8) {
            error = "RELAY-BEST-RANGE";
            return false;
        }
        return true;
    }

    unsigned best = 0;
    // Only startup and shutdown wait. The browser must yield to IndexedDB.
#if defined(__EMSCRIPTEN__)
    core::io::BrowserSaveSlot store;
    bool pending = false;

    explicit Record(core::pmr::String key)
        : store(std::move(key), 4096, core::io::VersionedYamlStore<Record>::validateContents)
    {
        pending = store.load();
#else
    core::io::AtomicFileService files{1, 4096};
    core::io::VersionedYamlStore<Record> store{files};
    core::pmr::String path;
    core::PoolHandle pending{};

    explicit Record(core::pmr::String file) : path(std::move(file))
    {
        pending = store.load(path);
#endif
        require(bool(pending), "RELAY-SAVE-REQUEST");
        const auto result = wait();
        if (result.missing)
            return;
        require(result.success, "RELAY-SAVE-INVALID");
        auto node = core::YamlContract::parseSingleDocument(
            {reinterpret_cast<const char*>(result.bytes.data()), result.bytes.size()});
        best = core::YamlContract::uint32(node, "best");
    }

    bool take(core::io::AtomicFileResult& result)
    {
#if defined(__EMSCRIPTEN__)
        if (!store.take(result))
#else
        if (!store.take(pending, result))
#endif
            return false;
        pending = {};
        if (!result.success && !result.missing)
            std::fprintf(stderr, "RELAY-SAVE-FAILED %s\n", result.diagnostic.c_str());
        return true;
    }

    core::io::AtomicFileResult wait()
    {
        core::io::AtomicFileResult result;
        const auto expiry = Clock::now() + std::chrono::seconds(10);
        while (!take(result)) {
            require(Clock::now() < expiry, "RELAY-SAVE-TIMEOUT");
#if defined(__EMSCRIPTEN__)
            emscripten_sleep(1);
#else
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
#endif
        }
        return result;
    }

    void update(unsigned points)
    {
        core::io::AtomicFileResult result;
        if (pending && take(result)) {
            require(result.success && result.committed, "RELAY-SAVE-COMMIT");
        }
        if (points <= best || pending)
            return;
        auto node = core::YamlContract::Node::mapping();
        node["type"] = type();
        node["contractVersion"] = version();
        node["best"] = points;
#if defined(__EMSCRIPTEN__)
        pending = store.save(core::YamlContract::serialize(node));
#else
        pending = store.save(path, core::YamlContract::serialize(node));
#endif
        require(bool(pending), "RELAY-SAVE-REQUEST");
        best = points;
    }

    void finish()
    {
        if (pending) {
            auto result = wait();
            require(result.success && result.committed, "RELAY-SAVE-COMMIT");
        }
    }
};

void loadAssets(resource::ResourceManager& resources, const std::filesystem::path& path)
{
    resource::ResourceLoadContext limits;
    limits.maxDecodedBytes = 16u * 1024 * 1024;
    const auto atlas = [&](const char* id, const char* yaml, const char* png) {
        require(resources
                    .load<SpriteAtlasResource>(limits,
                        id,
                        core::FilePath::utf8(path / yaml),
                        core::FilePath::utf8(path / png),
                        limits.maxDecodedBytes)
                    .success,
            "RELAY-ATLAS");
    };
    atlas(art, "relay.atlas.yaml", "relay.png");
    atlas(fontAtlas, "font.atlas.yaml", "font.png");
    const auto slice = [&](const char* id, const char* name) {
        require(resources.load<SpriteResource>({}, id, art, name).success, "RELAY-SLICE");
    };
    slice(background, "harbor");
    slice(beacon, "beacon");
    slice(spark, "spark");
    core::pmr::Vector<SpriteAnimationFrame> frames;
    for (unsigned i = 0; i < 4; ++i) {
        char name[8], id[40];
        std::snprintf(name, sizeof(name), "ship%u", i);
        std::snprintf(id, sizeof(id), "15d66a38-f602-4599-87f5-4c9c93b88a1%u", i + 2);
        slice(id, name);
        frames.push_back({id, .1f, i + 1});
    }
    require(resources.load<SpriteAnimationResource>({}, clip, std::move(frames), true).success,
        "RELAY-CLIP");
    const auto effect = resources.load<SpriteParticleEffectResource>(
        {}, trail, spark, core::FilePath::utf8(path / "relay.trail.yaml"), 4096u);
    if (!effect.success)
        std::fprintf(stderr, "%s\n", effect.diagnostics.c_str());
    require(effect.success, "RELAY-TRAIL");
    require(
        resources.load<resource::AudioClipResource>(limits, music, path / "music.arpaudio").success
            && resources.load<resource::AudioClipResource>(limits, chime, path / "cue.arpaudio")
                .success,
        "RELAY-AUDIO");
    require(resources
                .load<ui::UiBitmapFontResource>(limits,
                    fontId,
                    core::FilePath::utf8(path / "font.yaml"),
                    fontAtlas,
                    128u * 1024,
                    95u)
                .success,
        "RELAY-FONT");
    const auto font = resources.find<ui::UiBitmapFontResource>(fontId);
    require(font.ready() && font.get()->valid() && font.get()->fontToken() == "ui.menu"
            && font.get()->sizePx() == 24,
        "RELAY-FONT-TOKEN");
    SpriteFontResourceDesc desc;
    desc.maxTextBytes = HudText::maxBytes;
    // Bind glyphs to the cooked font's own slices. No guessed cells or replacement glyphs.
    const auto decoded = core::decodeUtf8(HudText::characters());
    require(decoded.success, "RELAY-HUD-UTF8");
    for (unsigned code : decoded.codepoints) {
        if (std::any_of(desc.glyphs.begin(), desc.glyphs.end(), [code](const auto& entry) {
                return entry.codepoint == code;
            }))
            continue;
        const auto* glyph = font.get()->glyph(code);
        if (!glyph) {
            char error[48];
            std::snprintf(error, sizeof(error), "RELAY-GLYPH-MISSING U+%04X", code);
            throw std::runtime_error(error);
        }
        char id[40];
        std::snprintf(id, sizeof(id), "ed4c3e26-2119-460e-b5bb-%012u", code);
        require(resources.load<SpriteResource>({}, id, fontAtlas, glyph->sliceName).success,
            "RELAY-GLYPH-SLICE");
        require(font.get()->appendSpriteGlyph(code, resources.find<SpriteResource>(id), desc),
            "RELAY-FONT-UNITS");
    }
    require(resources.load<SpriteFontResource>({}, spriteFont, std::move(desc)).success,
        "RELAY-GLYPHS");
}

// ArpScript owns the route, state transitions, collection and loss rules.
class Flight final {
    scene::MainSceneRegistry scenes_;
    script::ScriptPluginRuntimeScope scope_;
    script::ScriptSession session_;
    script::ScriptSession::Entry step_;
    core::pmr::Vector<script::Value> arguments_;

public:
    int phase = 0, lane = 1, score = 0, missed = 0, cue = 0;
    std::array<core::Vec2, 4> lights{};
    std::size_t visible = 0;

    static core::Vec2 position(int x, int lane)
    {
        require(lane >= 0 && lane < 3 && x >= 0 && x < 330, "RELAY-LANE");
        return {float(x - 160), float(44 - 43 * lane)};
    }

    explicit Flight(scene::Scene& scene)
    {
        require(scene::ScriptWorldBindings::install(scope_, scene, scenes_), "RELAY-MODULES");
        script::AotExecutionBudgetV5 budget;
        budget.instructionLimit = 100000;
        budget.recursionLimit = 64;
        budget.maxMemoryBytes = 16 * 1024 * 1024;
        budget.maxContainerValues = 1024;
        budget.maxFrameValues = 1024;
        budget.maxCallArguments = 16;
        budget.maxContinuationFrames = 64;
        arguments_.resize(3);
        if (!session_.build(gameScript, "logic", scope_.modules(), {"arp_scene"}, budget)
            || !session_.call("create", {}, arguments_[0])
            || !session_.resolve("arp-fn:logic/step", step_)) {
            std::fprintf(stderr, "RELAY-SCRIPT logic.arp %s\n", session_.diagnostic().c_str());
            throw std::runtime_error("RELAY-SCRIPT-BOOT");
        }
    }

    void step(int move, bool toggle)
    {
        arguments_[1] = script::makeInt(move);
        arguments_[2] = script::makeBool(toggle);
        script::Value result;
        if (!session_.invoke(step_, arguments_, result)) {
            std::fprintf(stderr, "RELAY-SCRIPT logic.arp %s\n", session_.diagnostic().c_str());
            throw std::runtime_error("RELAY-SCRIPT-STEP");
        }
        require(result.is<reflection::hlist>(), "RELAY-VIEW");
        const auto& view = result.cast<const reflection::hlist&>();
        require(
            view.size() >= 5 && view.size() <= 5 + 2 * lights.size() && (view.size() - 5) % 2 == 0,
            "RELAY-VIEW");
        for (const auto& value : view)
            require(value.is<int>(), "RELAY-VIEW-TYPE");
        phase = view[0].cast<int>();
        lane = view[1].cast<int>();
        score = view[2].cast<int>();
        missed = view[3].cast<int>();
        cue = view[4].cast<int>();
        require(phase >= 0 && phase <= 3 && lane >= 0 && lane <= 2 && score >= 0 && score <= 8
                && missed >= 0 && missed <= 3 && score + missed <= 8 && cue >= -1 && cue <= 1,
            "RELAY-VIEW-RANGE");
        visible = (view.size() - 5) / 2;
        for (std::size_t i = 0; i < visible; ++i)
            lights[i] = position(view[5 + i * 2].cast<int>(), view[6 + i * 2].cast<int>());
    }
};

class Sky final {
    resource::ResourceManager& resources_;
    SceneSpriteExtractor extractor_;
    scene::GameObject* ship_{};
    SpriteAnimationComponent* animation_{};
    ParticleEmitter2DComponent* emitter_{};
    std::array<scene::GameObject*, 4> beacons_{};
    SpriteDrawPlan plan_{drawLimit};
    core::pmr::Vector<SpriteDrawItem> items_, hud_;
    SpriteTextLayout layout_{HudText::maxBytes};
    std::array<int, 4> displayed_{-1, -1, -1, -1};

    void updateHud(const Flight& flight, unsigned best)
    {
        const std::array<int, 4> state{flight.phase, flight.score, flight.missed, int(best)};
        if (displayed_ == state)
            return;
        displayed_ = state;
        hud_.clear();
        std::uint64_t id = 1;
        const auto font = resources_.find<SpriteFontResource>(spriteFont);
        const auto label = [&](std::string_view text, float x, float y, core::Vec4 color) {
            require(layout_.prepare(text, font.get()->resolvedGlyphs())
                    && layout_.append(hud_, drawLimit, {x, y}, 8.f, color, 10, id),
                "RELAY-TEXT");
        };
        constexpr core::Vec4 gold{1, .8f, .31f, 1}, white{1, 1, 1, 1};
        const auto counter =
            [&](const char* prefix, unsigned value, float x, float y, core::Vec4 color) {
                char buffer[HudText::maxBytes + 1];
                const int bytes = std::snprintf(buffer, sizeof(buffer), "%s%u", prefix, value);
                require(bytes > 0 && static_cast<std::size_t>(bytes) < sizeof(buffer),
                    "RELAY-HUD-BYTES");
                label(buffer, x, y, color);
            };
        label(HudText::title, -151, 86, gold);
        counter(HudText::score, flight.score, -17, 86, white);
        counter(HudText::best, best, 119, 86, gold);
        counter(HudText::lives, 3 - flight.missed, -151, -76, white);
        label(HudText::status[flight.phase], 94, -76, gold);
    }

public:
    scene::Scene scene{"Harbor"};
    renderer::SpriteDrawPacket packet{drawLimit};
    unsigned animationEvents = 0, particles = 0;

    explicit Sky(resource::ResourceManager& resources)
        : resources_(resources), extractor_(resources, drawLimit)
    {
        items_.reserve(drawLimit);
        hud_.reserve(drawLimit);
        const auto object = [&](const char* name, const char* id, int layer) {
            auto& o = scene.createObject(name);
            SpriteRendererComponentDesc desc;
            desc.spriteResourceId = id;
            o.addComponent<SpriteRendererComponent>(desc).set_sorting(layer, 0, false);
            return &o;
        };
        object("Dusk", background, -2);
        ship_ = object("Airship", "15d66a38-f602-4599-87f5-4c9c93b88a12", 1);
        animation_ = &ship_->addComponent<SpriteAnimationComponent>(resources, 8);
        require(animation_->play_resource(clip), "RELAY-ANIMATION");
        for (auto& signal : beacons_)
            signal = object("Signal", beacon, 0);
        emitter_ =
            &scene.createObject("Flash").addComponent<ParticleEmitter2DComponent>(resources, 64);
        require(emitter_->configureEffect(trail, ParticleSpace2D::World), "RELAY-EMITTER");
    }

    void tick(const Flight& flight, std::uint64_t tick)
    {
        if (flight.phase == 1)
            return;
        const auto pos = Flight::position(52, flight.lane);
        ship_->transform().setLocalTranslation({pos.x, pos.y, 0});
        for (std::size_t i = 0; i < beacons_.size(); ++i) {
            beacons_[i]->setActive(i < flight.visible);
            if (i < flight.visible) {
                auto p = flight.lights[i];
                beacons_[i]->transform().setLocalTranslation({p.x, p.y, 0});
            }
        }
        if (flight.cue > 0)
            require(emitter_->burst(pos, 12), "RELAY-BURST");
        require(scene.fixedUpdate({float(tickSeconds), tick, 16, 32}).ok(), "RELAY-SCENE");
        for (const auto& event : animation_->animator().events())
            if (event.kind == SpriteAnimationEventKind::Frame)
                ++animationEvents;
        const auto stats = emitter_->telemetry();
        require(!stats.droppedSpawns, "RELAY-PARTICLE-BUDGET");
        particles += stats.spawnedThisFrame;
    }

    void prepare(const Flight& flight, unsigned best)
    {
        if (!extractor_.extractLive(scene, 16))
            throw std::runtime_error(extractor_.diagnostic());
        updateHud(flight, best);
        items_ = extractor_.items();
        require(items_.size() + hud_.size() <= drawLimit, "RELAY-DRAW-BUDGET");
        items_.insert(items_.end(), hud_.begin(), hud_.end());
        require(plan_.build(resources_, items_) && plan_.copyRenderPacket(packet), "RELAY-PACKET");
    }
};

class Sound final {
    audio::AudioSystem mixer_{{8, false}};
    resource::AudioPlaybackRegistry playing_;
    resource::ResourceHandle<resource::AudioClipResource> effect_;
    bool offline_;
    bool musicMuted_ = false;
    static constexpr float musicVolume = .25f;

public:
    unsigned chimes = 0;

    Sound(resource::ResourceManager& resources, bool offline)
        : playing_(resources, mixer_), effect_(resources.find<resource::AudioClipResource>(chime)),
          offline_(offline)
    {
        audio::AudioPlayRequest request;
        request.bus = audio::AudioBus::Music;
        const auto track = resources.find<resource::AudioClipResource>(music);
        require(
            mixer_.setBusVolume(audio::AudioBus::Music, musicVolume) == audio::AudioStatus::Ready
                && playing_.play(track, request).valid(),
            "RELAY-MUSIC");
        if (!offline_)
            require(mixer_.startDevice(), "RELAY-DEVICE-AUDIO");
    }

    ~Sound() { mixer_.stopDevice(); }

    void toggleMusic()
    {
        const float level = musicMuted_ ? musicVolume : 0.f;
        require(mixer_.setBusVolume(audio::AudioBus::Music, level) == audio::AudioStatus::Ready,
            "RELAY-MUSIC-BUS");
        musicMuted_ = !musicMuted_;
        std::printf("RELAY-MUSIC muted=%d\n", int(musicMuted_));
    }

    void tick(int cue)
    {
        if (cue > 0) {
            audio::AudioPlayRequest request;
            request.bus = audio::AudioBus::Sfx;
            require(playing_.play(effect_, request).valid(), "RELAY-CHIME");
            ++chimes;
        }
        if (offline_) {
            constexpr auto count = audio::kAudioSampleRate / 60;
            std::array<float, count * audio::kAudioOutputChannels> samples;
            mixer_.render(samples.data(), count);
        }
    }

    auto stats() const { return mixer_.telemetry(); }
};

// Store stable names, not platform key codes or the ordinal of InputKey.
struct PilotKeys {
    input::InputKey up = input::InputKey::ArrowUp;
    input::InputKey down = input::InputKey::ArrowDown;

#if defined(_WIN32)
    static constexpr auto type() { return "SkyRelayKeys"; }

    static constexpr unsigned version() { return 1; }

    static bool decode(std::string_view name, input::InputKey& key)
    {
        using input::InputKey;
        if (name == "ArrowUp")
            key = InputKey::ArrowUp;
        else if (name == "ArrowDown")
            key = InputKey::ArrowDown;
        else if (name == "W")
            key = InputKey::W;
        else if (name == "S")
            key = InputKey::S;
        else
            return false;
        return true;
    }

    static bool validate(const core::YamlContract::Node& node, core::pmr::String& error)
    {
        using Y = core::YamlContract;
        Y::onlyKeys(node, {"type", "contractVersion", "up", "down"});
        PilotKeys keys;
        if (!decode(Y::text(node, "up"), keys.up) || !decode(Y::text(node, "down"), keys.down)) {
            error = "RELAY-KEY-UNKNOWN";
            return false;
        }
        if (keys.up == keys.down) {
            error = "RELAY-KEY-CONFLICT";
            return false;
        }
        return true;
    }

    // The CLI writes settings in a separate invocation. Wait only at startup, never in play().
    static PilotKeys settings(const std::filesystem::path& path,
        const wchar_t* upName = nullptr,
        const wchar_t* downName = nullptr)
    {
        using Y = core::YamlContract;
        core::io::AtomicFileService files(1, 4096);
        core::io::VersionedYamlStore<PilotKeys> store(files);
        core::PoolHandle request;
        if (upName && downName) {
            auto node = Y::Node::mapping();
            node["type"] = type();
            node["contractVersion"] = version();
            node["up"] = core::FilePath::utf8(upName);
            node["down"] = core::FilePath::utf8(downName);
            request = store.save(core::FilePath::utf8(path), Y::serialize(node));
        } else {
            request = store.load(core::FilePath::utf8(path));
        }
        require(bool(request), "RELAY-KEY-REQUEST");
        core::io::AtomicFileResult result;
        const auto expiry = Clock::now() + std::chrono::seconds(10);
        while (!store.take(request, result)) {
            require(Clock::now() < expiry, "RELAY-KEY-TIMEOUT");
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        require(result.success, result.diagnostic.c_str());
        PilotKeys keys;
        if (upName) {
            require(result.committed, "RELAY-KEY-COMMIT");
            std::puts("{\"committed\":true}");
        } else {
            const auto node = Y::parseSingleDocument(
                {reinterpret_cast<const char*>(result.bytes.data()), result.bytes.size()});
            require(
                decode(Y::text(node, "up"), keys.up) && decode(Y::text(node, "down"), keys.down),
                "RELAY-KEY-UNKNOWN");
        }
        return keys;
    }
#endif
};

struct Options {
    std::filesystem::path root, record;
    core::pmr::String capture;
    PilotKeys replayInput;
#if defined(_WIN32)
    std::filesystem::path controls;
    bool explicitReplayKeys = false;
#endif
    bool replay = false, idle = false, offline = false;

#if defined(__EMSCRIPTEN__)
    Options(int argc, char** argv) : root("/")
    {
        require(argc == 1 || argc == 2, "RELAY-ARGS");
        if (argc == 2) {
            const std::string_view kind(argv[1]);
            idle = kind == "idle";
            require(idle || kind == "clear", "RELAY-REPLAY");
            replay = true;
            offline = true;
        }
    }
#else
    Options(int argc, std::filesystem::path::value_type** argv)
    {
#if defined(__APPLE__)
        const char* resources = NSBundle.mainBundle.resourcePath.fileSystemRepresentation;
        require(resources && NSBundle.mainBundle.bundleIdentifier, "RELAY-APP-BUNDLE");
        root = std::filesystem::canonical(resources);
#else
        root = std::filesystem::absolute(argv[0]).parent_path();
        record = root / "record.yaml";
#endif
        for (int i = 1; i < argc; ++i) {
            const auto arg = core::FilePath::utf8(argv[i]);
            if (arg == "--replay" && i + 1 < argc) {
                const auto kind = core::FilePath::utf8(argv[++i]);
                idle = kind == "idle";
                require(idle || kind == "clear", "RELAY-REPLAY");
                replay = true;
            } else if (arg == "--offline")
                offline = true;
            else if (arg == "--record" && i + 1 < argc)
                record = std::filesystem::absolute(argv[++i]);
#if defined(_WIN32)
            else if (arg == "--capture" && i + 1 < argc)
                capture = core::FilePath::utf8(std::filesystem::absolute(argv[++i]));
            else if (arg == "--controls" && i + 1 < argc && controls.empty())
                controls = std::filesystem::absolute(argv[++i]);
            else if (arg == "--replay-keys" && i + 2 < argc && !explicitReplayKeys) {
                explicitReplayKeys = true;
                require(PilotKeys::decode(core::FilePath::utf8(argv[++i]), replayInput.up)
                        && PilotKeys::decode(core::FilePath::utf8(argv[++i]), replayInput.down),
                    "RELAY-KEY-UNKNOWN");
                require(replayInput.up != replayInput.down, "RELAY-KEY-CONFLICT");
            }
#endif
            else
                throw std::runtime_error("RELAY-ARGS");
        }
        require(replay || (!offline && capture.empty()), "RELAY-REPLAY-REQUIRED");
#if defined(_WIN32)
        require(!explicitReplayKeys || (replay && !idle), "RELAY-KEY-REPLAY");
#endif
#if defined(__APPLE__)
        if (record.empty()) {
            // clang-format off
            NSURL* support = [[NSFileManager defaultManager]
                URLsForDirectory:NSApplicationSupportDirectory inDomains:NSUserDomainMask].firstObject;
            NSURL* folder = [support URLByAppendingPathComponent:NSBundle.mainBundle.bundleIdentifier
                                                     isDirectory:YES];
            // clang-format on
            require(folder && folder.fileSystemRepresentation, "RELAY-APP-SUPPORT");
            const std::filesystem::path directory(folder.fileSystemRepresentation);
            std::filesystem::create_directories(directory);
            record = directory / (replay ? "replay.yaml" : "record.yaml");
        }
        require(!core::FilePath::contains(
                    root.parent_path().parent_path(), std::filesystem::weakly_canonical(record)),
            "RELAY-APP-READONLY");
#endif
    }
#endif
};

void replayKeys(input::InputFrame& frame,
    std::uint64_t tick,
    bool idle,
    std::uint64_t window,
    const PilotKeys& keys)
{
    using namespace input;
    const auto key = [&](unsigned time, InputKey code) {
        if (tick != time && tick != time + 1)
            return;
        auto event = tick == time ? InputEvent::keyPressed(code) : InputEvent::keyReleased(code);
        event.windowId = window;
        frame.add(event);
    };
    key(30, InputKey::Space);
    key(60, InputKey::Space);
    if (!idle) {
        for (auto time : {215, 408, 582, 615, 793})
            key(time, keys.up);
        for (auto time : {300, 335, 505, 696})
            key(time, keys.down);
    }
}

void play(const Options& options)
{
    using namespace input;
#if defined(_WIN32)
    const auto bindings =
        options.controls.empty() ? PilotKeys{} : PilotKeys::settings(options.controls);
#endif
    resource::ResourceManager resources;
    loadAssets(resources, options.root / "assets");
#if defined(__EMSCRIPTEN__)
    Record record(options.replay ? "SkyRelay/replay.yaml" : "SkyRelay/record.yaml");
#else
    Record record(core::FilePath::utf8(options.record));
#endif
    const auto previous = record.best;
    Sky sky(resources);
    Flight flight(sky.scene);
    Sound sound(resources, options.offline);
    renderer::Viewport2DMapping mapping;
    require(mapping.configure(width, height, {width, height}, false), "RELAY-VIEWPORT");
    platform::WindowSystem windows;
    require(windows.initialize().success, "RELAY-WINDOW-SYSTEM");
    auto window =
        windows.createWindow({"Sky Relay", width, height, options.replay, true, false, false});
    require(window.valid(), "RELAY-WINDOW");
    std::uint32_t contacts = 0;
#if defined(__EMSCRIPTEN__) || defined(_WIN32)
    if (!options.replay)
        contacts = window.enableTouchInput();
#endif
    InputSystem input({1, window.id(), 1, contacts});
    InputActionMap map("pilot");
    require(map.bindButton("up", InputBinding::key(InputKey::ArrowUp)).ok()
            && map.bindButton("down", InputBinding::key(InputKey::ArrowDown)).ok()
            && map.bindButton("toggle", InputBinding::key(InputKey::Space)).ok()
            && map.bindButton("music", InputBinding::key(InputKey::M)).ok()
            && input.registerActionMap(std::move(map)).ok()
            && input.bindPlayerActionMap(0, "pilot").ok(),
        "RELAY-BINDINGS");
#if defined(_WIN32)
    if (!options.controls.empty())
        require(input.rebindAction("pilot", "up", InputBinding::key(bindings.up)).ok()
                && input.rebindAction("pilot", "down", InputBinding::key(bindings.down)).ok(),
            "RELAY-REBIND");
#endif
    const rhi::semantics::UploadStagingMetadataBudget staging{1, 65536};
#if defined(__EMSCRIPTEN__)
    constexpr auto presentation = rhi::PresentationMode::Auto;
#else
    constexpr auto presentation = rhi::PresentationMode::VSync;
#endif
    auto rendering = platform::createDefaultRenderSystem(
        windows, window, "Sky Relay", presentation, nullptr, nullptr, &staging);
    require(rendering.valid() && rendering.gpuDevice() && rendering.swapchain(), "RELAY-GPU");
    unsigned paused = 0, draws = 0;
    std::uint64_t frames = 0, ticks = 0;
    const auto run = [&]() {
        auto& device = *rendering.gpuDevice();
        renderer::Scene2DRendererDesc desc;
        desc.shaderPath = core::FilePath::utf8(options.root / "shaders" / "scene_2d_sprites.slang");
        desc.maxInstances = drawLimit;
        desc.maxAtlases = 2;
        desc.frameSlots = 2;
#if defined(__EMSCRIPTEN__)
        // One pass, two atlas batches. Retention counts repeated references to
        // the canvas, both atlases, and the instance stream, not just owners.
        desc.ownedBatch =
            rhi::OwnedGraphicsCommandBatchBudget{1, 32, 1024 * 1024, 64, 16 * 1024 * 1024};
#endif
        renderer::Scene2DRenderPipeline pipeline(std::move(desc));
        const auto created = pipeline.create(
            {device, rendering.colorFormat(), rhi::TextureFormat::Unknown, {width, height}});
        require(created.success, created.diagnostics.c_str());
        for (auto id : {art, fontAtlas}) {
            const auto atlas = resources.find<SpriteAtlasResource>(id);
            const auto upload = pipeline.prepareAtlas(atlas.get()->renderImage());
            require(upload.success, upload.diagnostics.c_str());
        }
        render_graph::FrameGraph graph(
            device, nullptr, render_graph::FrameGraph::BarrierTracing::Disabled);
        graph.reserveBuildStorage(2, 1, 1);
#if defined(_WIN32)
        platform::RenderDocCaptureScope capture;
#endif
        platform::WindowEventBatch events;
        core::GameClock clock(tickSeconds, 4);
        auto last = Clock::now();
        const auto deadline = last + std::chrono::seconds(90);
        int direction = 0;
        bool toggle = false;
        // clang-format off
        while (!options.replay || flight.phase < 2)
#if defined(__APPLE__)
            @autoreleasepool
#endif
        {
            // clang-format on
#if defined(__EMSCRIPTEN__)
                emscripten_sleep(0);
#endif
                events.clear();
                windows.pumpEvents(events);
                for (const auto& event : events.windowEvents) {
                    if (event.type == platform::WindowEventType::CloseRequested) {
                        require(!options.replay, "RELAY-INTERRUPTED");
                        return;
                    }
                }
                require(!options.replay || Clock::now() < deadline, "RELAY-TIMEOUT");
                require(
                    window.pixelWidth() == width && window.pixelHeight() == height, "RELAY-EXTENT");
                const bool ready = pipeline.readyForFrame(frames);
                if (!options.replay || ready) {
                    InputFrame frame;
                    if (options.replay)
                        replayKeys(
                            frame, ticks + 1, options.idle, window.id(), options.replayInput);
                    else
                        platform::applyWindowInputToInputFrame(events, frame);
                    require(input.beginFrame(frame).ok(), "RELAY-INPUT");
                    const auto& keys = input.actionState(0);
                    if (keys.pressed("down") || keys.pressed("up"))
                        direction = int(keys.pressed("down")) - int(keys.pressed("up"));
                    toggle |= keys.pressed("toggle");
                    if (keys.pressed("music"))
                        sound.toggleMusic();
                    // Read validated edges, not just the surviving contacts: a
                    // short tap can start and finish between two fixed steps.
                    for (const auto& event : frame.events()) {
                        if (event.kind == InputEventKind::FocusLost) {
                            direction = 0;
                            toggle = false;
                        } else if (event.kind == InputEventKind::Touch
                            && event.phase == TouchPhase::Begin) {
                            if (event.y < window.height() / 3.f)
                                direction = -1;
                            else if (event.y >= 2.f * window.height() / 3.f)
                                direction = 1;
                            else
                                toggle = true;
                        }
                    }
                }
                if (!ready) {
                    std::this_thread::yield();
                    continue;
                }
                const auto now = Clock::now();
                core::FixedStepFrame steps;
                require(clock.advance(options.replay
                                ? tickSeconds
                                : std::chrono::duration<double>(now - last).count(),
                            steps),
                    "RELAY-CLOCK");
                last = now;
                if (!steps.steps) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                    continue;
                }
                for (unsigned i = 0; i < steps.steps; ++i) {
                    flight.step(direction, toggle);
#if defined(__EMSCRIPTEN__)
                    if (!options.replay && (direction || toggle))
                        std::printf("ARP-WEB-INPUT lane=%d phase=%d\n", flight.lane, flight.phase);
#endif
                    toggle = false;
                    direction = 0;
                    if (flight.phase == 1)
                        ++paused;
                    sky.tick(flight, ++ticks);
                    sound.tick(flight.cue);
                    record.update(flight.score);
                }
                sky.prepare(flight, record.best);
#if defined(_WIN32)
                const bool captureNow = frames == 180 && !options.capture.empty();
                if (captureNow)
                    require(capture.begin(options.capture), "RELAY-CAPTURE-BEGIN");
#endif
                const auto frame = rendering.swapchain()->acquireNextFrame();
                require(frame.success, "RELAY-ACQUIRE");
                auto image = rendering.swapchain()->acquiredImage(frame);
                require(image.success && image.texture, "RELAY-IMAGE");
                const auto result = pipeline.renderGraphFrame(
                    graph, std::move(image), sky.packet, mapping, {}, 3.f, frames);
                require(result.success, result.diagnostics.c_str());
                require(graph.submissionCompletion()
                        && rendering.swapchain()
                            ->present(frame, {graph.submissionCompletion()})
                            .success,
                    "RELAY-PRESENT");
#if defined(__EMSCRIPTEN__)
                if (!frames)
                    std::puts("ARP-WEB-READY SkyRelay RenderGraph Interpreter");
#elif defined(_WIN32)
            if (captureNow)
                require(capture.end(), "RELAY-CAPTURE-END");
#endif
                draws = pipeline.lastDrawCount();
                ++frames;
            }
    };
    // Destroy graph and pipeline before waiting for final device retirement.
    std::exception_ptr error;
    try {
        run();
    } catch (...) {
        error = std::current_exception();
    }
    rhi::semantics::ShutdownDrainRequest drain;
    drain.deadline = Clock::now() + std::chrono::seconds(5);
    const auto drained = rendering.drainGpuForShutdown(drain);
    require(drained.completed(), drained.diagnosticId.c_str());
    if (error)
        std::rethrow_exception(error);
    record.finish();
    record.update(flight.score);
    record.finish();
    const auto audio = sound.stats();
    std::printf("{\"phase\":%d,\"score\":%d,\"missed\":%d,\"bestBefore\":%u,\"best\":%u,"
                "\"pausedTicks\":%u,\"frames\":%llu,\"draws\":%u,\"animationEvents\":%u,"
                "\"particles\":%u,\"chimes\":%u,\"audioFrames\":%llu,\"device\":%s}\n",
        flight.phase,
        flight.score,
        flight.missed,
        previous,
        record.best,
        paused,
        static_cast<unsigned long long>(frames),
        draws,
        sky.animationEvents,
        sky.particles,
        sound.chimes,
        static_cast<unsigned long long>(audio.renderedFrames),
        audio.deviceRunning ? "true" : "false");
}
} // namespace

#if defined(__EMSCRIPTEN__) || defined(__APPLE__)
int main(int argc, char** argv)
#else
int wmain(int argc, wchar_t** argv)
#endif
try {
#if defined(_WIN32)
    if (argc == 2 && std::wstring_view(argv[1]) == L"--check-sprites") {
        resource::ResourceManager resources;
        loadAssets(resources, std::filesystem::absolute(argv[0]).parent_path() / "assets");
        std::puts("ARP-SPRITE-PACKAGE-READY");
        return 0;
    }
    if (argc == 2 && std::wstring_view(argv[1]) == L"--font-characters") {
        const auto text = HudText::characters();
        require(core::decodeUtf8(text).success, "RELAY-HUD-UTF8");
        return std::fwrite(text.data(), 1, text.size(), stdout) == text.size() ? 0 : 1;
    }
    if (argc == 5 && std::wstring_view(argv[1]) == L"--save-controls") {
        PilotKeys::settings(std::filesystem::absolute(argv[2]), argv[3], argv[4]);
        return 0;
    }
#endif
#if defined(__APPLE__)
    // clang-format off
    @autoreleasepool {
        play(Options(argc, argv));
    }
    // clang-format on
#else
    play(Options(argc, argv));
#endif
    return 0;
} catch (const std::exception& error) {
    std::fprintf(stderr, "RELAY-ERROR %s\n", error.what());
    return 1;
}
