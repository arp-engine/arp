#include "window2d.h"

#include "2d/scene_sprite_extractor.h"
#include "2d/sprite_animation_component.h"
#include "core/hash/sha256.h"
#include "core/io/file_io.h"
#include "core/io/filesystem_path.h"
#include "core/time/game_clock.h"
#include "input/input.h"
#include "platform/render_system.h"
#include "platform/renderdoc_capture_scope.h"
#include "reflection/serialization.h"
#include "renderer/gui/bitmap_text_resolver.h"
#include "renderer/scene_2d_pipeline.h"
#include "resource/audio_clip_resource.h"
#include "scene/script_behavior_component.h"
#include "session_windows.h"

#include <charconv>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <thread>

namespace arp::player {
namespace {
constexpr std::size_t fontMetadataBytes = 128u * 1024u;
constexpr std::size_t fontAtlasBytes = 16u * 1024u * 1024u;
constexpr std::uint32_t maxHudGlyphs = 95;

int failure(const char* diagnostic)
{
    std::fprintf(stderr, "%s\n", diagnostic);
    return 1;
}

const char* direction(platform::WindowKey key)
{
    switch (key) {
    case platform::WindowKey::ArrowLeft:
        return "left";
    case platform::WindowKey::ArrowRight:
        return "right";
    case platform::WindowKey::ArrowUp:
        return "up";
    case platform::WindowKey::ArrowDown:
        return "down";
    default:
        return nullptr;
    }
}
} // namespace

bool Window2D::prepareHud(const core::YamlContract::Node& hud,
    resource::ResourceManager& resources,
    const resource::ResourceSourceSet& sources,
    const core::pmr::String& font,
    const core::pmr::String& metadata,
    const core::pmr::String& image)
{
    using Y = core::YamlContract;
    const auto id = Y::text(hud, "fontId");
    const auto atlas = Y::text(hud, "atlasId");
    if (!resource::isResourceUuid(id) || !resource::isResourceUuid(atlas) || id == atlas
        || atlas == atlas_)
        return false;
    resource::ResourceLoadContext context;
    context.sources = &sources;
    context.requirePreloadedSources = true;
    context.maxDecodedBytes = fontAtlasBytes;
    const auto loaded = resources.load<scene2d::SpriteAtlasResource>(
        context, atlas, metadata, image, fontAtlasBytes);
    if (!loaded.success) {
        failure(loaded.diagnostics.c_str());
        return false;
    }
    const auto bound = resources.load<ui::UiBitmapFontResource>(
        context, id, font, atlas, fontMetadataBytes, maxHudGlyphs);
    if (!bound.success) {
        failure(bound.diagnostics.c_str());
        return false;
    }
    const auto handle = resources.find<ui::UiBitmapFontResource>(id);
    if (!handle.ready())
        return false;
    hudAtlas_ = handle.get()->atlas().get()->renderImage();
    core::pmr::Vector<renderer::ui::UiDrawCommand> input(1), quads;
    auto& command = input.front();
    command.kind = renderer::ui::UiDrawCommandKind::Text;
    command.fontToken = Y::text(hud, "fontToken");
    command.rect = {0, 0, float(width_), float(height_)};
    command.clipRect = {0, 0, float(width_), float(height_)};
    const auto layout = [&](const core::pmr::String& text, auto& glyphs) {
        command.text = text;
        const auto result =
            renderer::BitmapTextResolver::resolve(input, *handle.get(), maxHudGlyphs, quads);
        if (!result.success || quads.empty()) {
            failure(result.success ? "PLAYER-WINDOW2D-HUD-EMPTY" : result.diagnostics.c_str());
            return false;
        }
        // BitmapTextResolver uses top-left pixels; sprite origins are bottom-left world units.
        for (const auto& quad : quads) {
            const auto& r = quad.rect;
            const auto& uv = quad.textureSourceRect;
            if (r.x < 0 || r.y < 0 || r.x + r.width > width_ || r.y + r.height > height_) {
                failure("PLAYER-WINDOW2D-HUD-BOUNDS");
                return false;
            }
            glyphs.push_back({{(r.x - width_ * 0.5f) / pixelsPerUnit_,
                                  (height_ * 0.5f - r.y - r.height) / pixelsPerUnit_,
                                  0,
                                  0},
                {r.width / pixelsPerUnit_, 0, 0, 0},
                {0, r.height / pixelsPerUnit_, 0, 0},
                {uv.x, uv.y, uv.width, uv.height},
                {1, 1, 1, 1},
                {}});
        }
        return true;
    };
    if (!hudAtlas_)
        return false;
    if (!room_) {
        hudObject_ = Y::text(hud, "object");
        command.rect.x = float(Y::uint32(hud, "x"));
        command.rect.y = float(Y::uint32(hud, "y"));
        if (hudObject_.empty() || !layout(Y::text(hud, "activeText"), activeGlyphs_)
            || !layout(Y::text(hud, "inactiveText"), inactiveGlyphs_))
            return false;
        hudCapacity_ =
            static_cast<std::uint32_t>(std::max(activeGlyphs_.size(), inactiveGlyphs_.size()));
        return true;
    }
    const auto& bindings = Y::sequence(hud, "bindings");
    headerHeight_ = height_ - room_->area.height * pixelsPerUnit_;
    if (bindings.empty() || bindings.size() > 4 || headerHeight_ <= 0)
        return false;
    const float column = float(width_) / bindings.size();
    const float left = room_->area.x + room_->area.width * 0.5f - width_ * 0.5f / pixelsPerUnit_;
    const float top = room_->area.y + room_->area.height + headerHeight_ / pixelsPerUnit_;
    for (const auto& inputBinding : bindings) {
        Y::onlyKeys(inputBinding, {"label", "field", "max"});
        const auto label = Y::text(inputBinding, "label");
        HudBinding binding;
        binding.field = Y::text(inputBinding, "field");
        binding.boolean = !inputBinding.contains("max");
        const unsigned maximum = binding.boolean ? 1 : Y::uint32(inputBinding, "max");
        if (maximum > 99 || label.empty() || label.size() > 16 || binding.field.empty())
            return false;
        for (const auto& previous : hudBindings_)
            if (previous.field == binding.field)
                return false;
        command.rect.y = 0;
        std::uint32_t capacity = 0;
        float widest = 0, tallest = 0;
        for (unsigned value = 0; value <= maximum; ++value) {
            core::pmr::String text(label);
            text += ' ';
            if (binding.boolean)
                text += value ? "YES" : "NO";
            else {
                char digits[2];
                const auto number = std::to_chars(digits, digits + sizeof(digits), value);
                text.append(digits, number.ptr);
            }
            auto& glyphs = binding.variants.emplace_back();
            if (!layout(text, glyphs))
                return false;
            capacity = std::max(capacity, static_cast<std::uint32_t>(glyphs.size()));
            for (const auto& quad : quads) {
                widest = std::max(widest, quad.rect.x + quad.rect.width);
                tallest = std::max(tallest, quad.rect.y + quad.rect.height);
            }
        }
        if (widest > column || tallest > headerHeight_) {
            failure("PLAYER-ROOM-HUD-BOUNDS");
            return false;
        }
        // Anchor to the widest value so the label never jumps when a digit changes.
        const float x = std::floor(column * hudBindings_.size() + (column - widest) * 0.5f);
        const float y = std::floor((headerHeight_ - tallest) * 0.5f);
        for (auto& variant : binding.variants) {
            for (std::size_t i = 0; i < variant.size(); ++i) {
                auto& glyph = variant[i];
                glyph.origin.x += left + (x + width_ * 0.5f) / pixelsPerUnit_;
                glyph.origin.y += top - (y + height_ * 0.5f) / pixelsPerUnit_;
                glyph.color = i < label.size() ? core::Vec4{0.62f, 0.83f, 0.9f, 1}
                                               : core::Vec4{1, 0.72f, 0.25f, 1};
            }
        }
        hudCapacity_ += capacity;
        hudBindings_.push_back(std::move(binding));
    }
    ++smokeFrames_; // Render the initial fields once before injecting the first move.
    return true;
}

bool Window2D::prepare(const std::filesystem::path& root,
    const core::YamlContract::Node& config,
    resource::ResourceManager& resources)
{
    using Y = core::YamlContract;
    Y::onlyKeys(config,
        {"width",
            "height",
            "pixelsPerUnit",
            "maxSprites",
            "keyboardTarget",
            "tileRoom",
            "collectKey",
            "hud",
            "shader",
            "atlasId",
            "atlasMetadata",
            "atlasImage",
            "atlasBytes",
            "stagingMetadataBytes",
            "spriteId",
            "slice",
            "extraSprites",
            "animation",
            "burst",
            "mediaSha256",
            "audio",
            "smoke"});
    width_ = Y::uint32(config, "width");
    height_ = Y::uint32(config, "height");
    pixelsPerUnit_ = static_cast<float>(Y::number(config, "pixelsPerUnit"));
    maxSprites_ = Y::uint32(config, "maxSprites");
    stagingBytes_ = Y::uint32(config, "stagingMetadataBytes");
    keyboardTarget_ = Y::text(config, "keyboardTarget");
    if (!width_ || width_ > 4096 || !height_ || height_ > 4096 || !std::isfinite(pixelsPerUnit_)
        || pixelsPerUnit_ <= 0 || !maxSprites_ || maxSprites_ > 4096 || !stagingBytes_
        || stagingBytes_ > 1024 * 1024 || keyboardTarget_.empty())
        return false;
    const auto resolve = [&](const core::pmr::String& relative) {
        if (relative.find('\0') != relative.npos || !core::FilePath::isSafeRelativePath(relative))
            return core::pmr::String{};
        std::error_code error;
        const auto absolute = std::filesystem::canonical(
            root / std::filesystem::u8path(relative.begin(), relative.end()), error);
        return !error && core::FilePath::contains(root, absolute) ? core::FilePath::utf8(absolute)
                                                                  : core::pmr::String{};
    };
    shader_ = resolve(Y::text(config, "shader"));
    resource::ResourceSourceSet sources;
    resource::ResourceLoadContext context;
    const auto acquire =
        [&](const core::pmr::String& file, const core::pmr::String& digest, std::uint32_t limit) {
            auto data = core::readBinaryFile(std::filesystem::u8path(file), limit);
            if (!data.success || !core::Sha256::isHexDigest(digest)
                || !core::Sha256::matchesHexDigest(
                    {reinterpret_cast<const char*>(data.bytes.data()), data.bytes.size()}, digest))
                return false;
            resource::ResourceSourceBuffer source;
            source.pathScope = core::io::FilePathScope::HostFilesystem;
            source.path = file;
            source.bytes = std::move(data.bytes);
            return sources.add(std::move(source));
        };
    const auto loadHud = [&]() {
        if (!config.contains("hud"))
            return true;
        const auto& hud = Y::required(config, "hud");
        if (room_) {
            if (scriptState_.is_null())
                return false;
            Y::onlyKeys(hud, {"sha256", "fontId", "atlasId", "fontToken", "bindings"});
        } else
            Y::onlyKeys(hud,
                {"sha256",
                    "fontId",
                    "atlasId",
                    "fontToken",
                    "object",
                    "activeText",
                    "inactiveText",
                    "x",
                    "y"});
        const auto& seal = Y::required(hud, "sha256");
        Y::onlyKeys(seal, {"font.yaml", "font.atlas.yaml", "font.png"});
        const auto font = resolve("media/font.yaml");
        const auto meta = resolve("media/font.atlas.yaml");
        const auto png = resolve("media/font.png");
        if (!acquire(font, Y::text(seal, "font.yaml"), fontMetadataBytes)
            || !acquire(meta, Y::text(seal, "font.atlas.yaml"), fontMetadataBytes)
            || !acquire(png, Y::text(seal, "font.png"), fontAtlasBytes)) {
            failure("PLAYER-WINDOW2D-FONT-FINGERPRINT");
            return false;
        }
        return prepareHud(hud, resources, sources, font, meta, png);
    };
    if (config.contains("tileRoom")) {
        Y::onlyKeys(config,
            {"width",
                "height",
                "pixelsPerUnit",
                "maxSprites",
                "stagingMetadataBytes",
                "keyboardTarget",
                "hud",
                "shader",
                "tileRoom"});
        const auto& level = Y::required(config, "tileRoom");
        Y::onlyKeys(level,
            {"sha256",
                "radius",
                "steps",
                "expectX",
                "expectY",
                "expectBlocked",
                "portal",
                "scriptState"});
        if (level.contains("scriptState")) {
            scriptState_ = Y::required(level, "scriptState");
            Y::onlyKeys(scriptState_, {"expectArrival", "expectFinish"});
            if (!level.contains("portal")
                || !Y::required(scriptState_, "expectArrival").is_mapping()
                || !Y::required(scriptState_, "expectFinish").is_mapping())
                return false;
        }
        actor_.radius = static_cast<float>(Y::number(level, "radius"));
        expectedPosition_ = {
            float(Y::number(level, "expectX")), float(Y::number(level, "expectY"))};
        expectedBlocked_ = Y::uint32(level, "expectBlocked");
        const auto& steps = Y::sequence(level, "steps");
        if (shader_.empty() || steps.empty() || steps.size() > 120
            || expectedBlocked_ > steps.size() || !std::isfinite(actor_.radius)
            || actor_.radius <= 0)
            return false;
        for (const auto& step : steps) {
            auto key = Y::text(step);
            if (key != "left" && key != "right" && key != "up" && key != "down")
                return false;
            steps_.emplace_back(key.data(), key.size());
        }
        smokeFrames_ = static_cast<std::uint32_t>(steps_.size());
        room_ = core::makeUnique<examples::TileRoom>();
        const auto* portal = level.contains("portal") ? &Y::required(level, "portal") : nullptr;
        if (!room_->load(root, resources, &Y::required(level, "sha256"), portal))
            return false;
        atlas_ = room_->atlas;
        return loadHud() && room_->runtime->items().size() < maxSprites_
            && (!room_->destination || room_->destination->runtime->items().size() < maxSprites_)
            && room_->contains(expectedPosition_, actor_.radius);
    }
    const auto atlasBytes = Y::uint32(config, "atlasBytes");
    atlas_ = Y::text(config, "atlasId");
    const auto sprite = Y::text(config, "spriteId");
    const auto slice = Y::text(config, "slice");
    if (!atlasBytes || atlasBytes > 16 * 1024 * 1024 || !resource::isResourceUuid(atlas_)
        || !resource::isResourceUuid(sprite) || slice.empty())
        return false;
    const auto metadata = resolve(Y::text(config, "atlasMetadata"));
    const auto image = resolve(Y::text(config, "atlasImage"));
    if (shader_.empty() || metadata.empty() || image.empty())
        return false;
    if (config.contains("mediaSha256")) {
        const auto& seal = Y::required(config, "mediaSha256");
        Y::onlyKeys(seal, {"atlasMetadata", "atlasImage"});
        if (!acquire(metadata, Y::text(seal, "atlasMetadata"), atlasBytes)
            || !acquire(image, Y::text(seal, "atlasImage"), atlasBytes)) {
            failure("PLAYER-WINDOW2D-MEDIA-FINGERPRINT");
            return false;
        }
        context.sources = &sources;
        context.requirePreloadedSources = true;
        context.maxDecodedBytes = atlasBytes;
    }
    if (config.contains("audio")) {
        const auto& audio = Y::required(config, "audio");
        Y::onlyKeys(audio, {"resourceId", "package", "sha256", "onDeactivated", "maxBytes"});
        audio_ = Y::text(audio, "resourceId");
        cueObject_ = Y::text(audio, "onDeactivated");
        const auto relative = Y::text(audio, "package");
        if (!resource::isResourceUuid(audio_) || cueObject_.empty()
            || !core::FilePath::isSafeRelativePath(relative)
            || relative.find('\0') != relative.npos)
            return false;
        std::error_code error;
        const auto file =
            std::filesystem::canonical(root / std::filesystem::u8path(relative), error);
        const auto limit = Y::uint32(audio, "maxBytes");
        const auto canonical = core::FilePath::utf8(file);
        if (error || !core::FilePath::contains(root, file) || !limit || limit > 16u * 1024u * 1024u
            || !acquire(canonical, Y::text(audio, "sha256"), limit)) {
            failure("PLAYER-WINDOW2D-AUDIO-FINGERPRINT");
            return false;
        }
        resource::ResourceLoadContext audioContext;
        audioContext.maxDecodedBytes = limit;
        const auto* encoded = sources.find(canonical);
        if (!encoded)
            return false;
        auto cooked =
            resource::readAudioPackage({encoded->bytes.data(), encoded->bytes.size()}, limit);
        if (!cooked.success || cooked.data.playback.loop
            || !resources
                .load<resource::AudioClipResource>(
                    audioContext, audio_, std::move(cooked.data.samples), cooked.data.channels)
                .success)
            return false;
    }
    if (!loadHud())
        return false;
    if (config.contains("collectKey")) {
        collectKey_ = Y::text(config, "collectKey");
        if (collectKey_ != "Space" && collectKey_ != "Enter") {
            failure("PLAYER-WINDOW2D-COLLECT-KEY");
            return false;
        }
    }
    if (config.contains("smoke")) {
        const auto& check = Y::required(config, "smoke");
        Y::onlyKeys(check, {"clicks", "key", "expectSceneName", "frames"});
        if (check.contains("frames")) {
            smokeFrames_ = Y::uint32(check, "frames");
            if (!smokeFrames_ || smokeFrames_ > 120)
                return false;
        }
        smokeScene_ = Y::text(check, "expectSceneName");
        if (check.contains("key")) {
            smokeKey_ = Y::text(check, "key");
            if (smokeScene_.empty() || check.contains("clicks") || collectKey_.empty()
                || (smokeKey_ != "Space" && smokeKey_ != "Enter"))
                return false;
        } else {
            const auto& clicks = Y::sequence(check, "clicks");
            if (smokeScene_.empty() || clicks.empty() || clicks.size() > 16)
                return false;
            for (const auto& click : clicks) {
                Y::onlyKeys(click, {"x", "y"});
                const auto x = Y::number(click, "x"), y = Y::number(click, "y");
                if (!std::isfinite(x) || !std::isfinite(y) || x < 0 || y < 0 || x >= width_
                    || y >= height_)
                    return false;
                smokeClicks_.push_back({static_cast<float>(x), static_cast<float>(y)});
            }
        }
    }
    if (!resources.load<scene2d::SpriteAtlasResource>(context, atlas_, metadata, image, atlasBytes)
            .success
        || !resources.load<scene2d::SpriteResource>({}, sprite, atlas_, slice).success)
        return false;
    if (config.contains("extraSprites")) {
        const auto& sprites = Y::sequence(config, "extraSprites");
        if (sprites.empty() || sprites.size() >= maxSprites_)
            return false;
        for (const auto& entry : sprites) {
            Y::onlyKeys(entry, {"resourceId", "slice"});
            const auto id = Y::text(entry, "resourceId");
            if (!resource::isResourceUuid(id) || resources.find<scene2d::SpriteResource>(id).ready()
                || !resources.load<scene2d::SpriteResource>({}, id, atlas_, Y::text(entry, "slice"))
                    .success) {
                failure("PLAYER-WINDOW2D-SPRITE-BINDING");
                return false;
            }
        }
    }
    if (config.contains("animation")) {
        const auto& clip = Y::required(config, "animation");
        Y::onlyKeys(clip, {"resourceId", "object", "loop", "frames"});
        animation_ = Y::text(clip, "resourceId");
        animatedObject_ = Y::text(clip, "object");
        const auto& sequence = Y::sequence(clip, "frames");
        if (animatedObject_.empty() || !resource::isResourceUuid(animation_)
            || sequence.size() > maxSprites_)
            return false;
        core::pmr::Vector<scene2d::SpriteAnimationFrame> frames;
        for (const auto& frame : sequence) {
            Y::onlyKeys(frame, {"spriteId", "seconds", "eventId"});
            frames.push_back({Y::text(frame, "spriteId"),
                Y::number(frame, "seconds"),
                Y::uint32(frame, "eventId")});
        }
        const auto loaded = resources.load<scene2d::SpriteAnimationResource>(
            {}, animation_, std::move(frames), Y::boolean(clip, "loop"));
        if (!loaded.success) {
            failure(loaded.diagnostics.c_str());
            return false;
        }
    }
    if (config.contains("burst")) {
        const auto& effect = Y::required(config, "burst");
        Y::onlyKeys(effect,
            {"onDeactivated",
                "spriteId",
                "count",
                "lifetimeSeconds",
                "size",
                "spreadX",
                "spreadY",
                "seed"});
        burstCount_ = Y::uint32(effect, "count");
        if (!burstCount_ || burstCount_ > maxSprites_) {
            failure("PLAYER-WINDOW2D-BURST-BUDGET");
            return false;
        }
        burstObject_ = Y::text(effect, "onDeactivated");
        burst_.spriteId = Y::text(effect, "spriteId");
        burst_.lifetimeSeconds = static_cast<float>(Y::number(effect, "lifetimeSeconds"));
        burst_.size = static_cast<float>(Y::number(effect, "size"));
        burst_.velocitySpread = {static_cast<float>(Y::number(effect, "spreadX")),
            static_cast<float>(Y::number(effect, "spreadY"))};
        burst_.seed = Y::uint32(effect, "seed");
        if (burstObject_.empty()
            || !resources.find<scene2d::SpriteResource>(burst_.spriteId).ready()) {
            failure("PLAYER-WINDOW2D-BURST-BINDING");
            return false;
        }
    }
    return true;
}

int Window2D::run(scene::Scene& scene,
    const scene::SceneComponentFactory& factory,
    resource::ResourceManager& resources,
    double fixedStep,
    std::uint32_t objects,
    std::uint32_t components,
    bool smoke,
    const WindowsSession& session,
    examples::RoomCheckpoint* slot) const
{
    using Y = core::YamlContract;
    auto* target = scene.findObjectByName(keyboardTarget_);
    if (!target)
        return failure("PLAYER-WINDOW2D-INPUT-TARGET");
    const auto targetId = target->id();
    const bool resumed = slot && slot->resumed();
    const bool scripted = !scriptState_.is_null();
    if (resumed && scripted != !slot->fields().is_null())
        return failure("PLAYER-SAVE-STATE-CONTRACT");
    core::SharedPtr<reflection::SerializationDescriptor> descriptor;
    scene::ComponentId scriptId{};
    if (scripted) {
        const auto* script = target->getComponent<scene::ScriptBehaviorComponent>();
        const auto* entry = script ? factory.persistence(*script) : nullptr;
        if (!entry || !entry->descriptor || !(descriptor = entry->descriptor(*script))
            || descriptor->fields.empty())
            return failure("PLAYER-ROOM-STATE-SCHEMA");
        scriptId = script->id();
        if (resumed) {
            auto instance = script->scriptInstance();
            reflection::SerializationArchive archive;
            if (!archive.readValue(*descriptor, slot->fields(), instance))
                return failure("PLAYER-SAVE-STATE-CONTRACT");
        }
    }
    const auto snapshot = [&](const char* expectation, Y::Node& fields) {
        const auto* owner = scene.findObject(targetId);
        const auto* script = owner ? owner->findComponent(scriptId) : nullptr;
        reflection::SerializationArchive archive;
        if (!script || !archive.writeValue(*descriptor, script->scriptInstance(), fields))
            return false;
        if (!smoke)
            return true;
        const auto text = Y::serialize(fields);
        std::printf("PLAYER-ROOM-STATE %s\n%s", expectation, text.c_str());
        return text == Y::serialize(Y::required(scriptState_, expectation));
    };
    scene.configureEventCapacity(objects);
    if (!scene.update({0.f, 0, objects, components, 0.f}).ok())
        return failure("PLAYER-WINDOW2D-START");
    scene::Transform accepted;
    core::Vec2 camera{};
    std::uint32_t blocked = 0;
    auto* currentRoom = room_.get();
    const bool dynamicRoom = room_ && room_->destination;
    std::uint32_t moves = resumed ? slot->moves() : 0;
    core::pmr::Vector<scene2d::SpriteDrawItem> roomItems;
    if (room_) {
        const auto* owner = scene.findObject(targetId);
        if (!owner || !owner->getComponent<scene2d::SpriteRendererComponent>())
            return failure("PLAYER-ROOM-ACTOR");
        accepted = owner->world_transform();
        const core::Vec2 start{accepted.translation.x, accepted.translation.y};
        if (dynamicRoom) {
            if (!room_->startPlayer(start, actor_, float(fixedStep)))
                return 1;
            if (resumed) {
                currentRoom = room_->destination.get();
                accepted.translation.x = room_->arrival.x;
                accepted.translation.y = room_->arrival.y;
                if (!scene.setWorldTransform(targetId, accepted).ok())
                    return failure("PLAYER-SAVE-BODY-SYNC");
                std::printf("PLAYER-SAVE-RESUMED checkpoint=Arrival moves=%u x=%g y=%g\n",
                    moves,
                    accepted.translation.x,
                    accepted.translation.y);
            }
        } else if (!room_->contains(start, actor_.radius)
            || !room_->world->overlap(actor_, start, 0, {})
            || !room_->world->queryResults().empty())
            return failure("PLAYER-ROOM-SPAWN");
        camera = {
            room_->area.x + room_->area.width * 0.5f, room_->area.y + room_->area.height * 0.5f};
        camera.y += headerHeight_ * 0.5f / pixelsPerUnit_;
        roomItems.reserve(maxSprites_);
    }
    // Script-created objects are available only after on_start.
    if (!animation_.empty()) {
        auto* owner = scene.findObjectByName(animatedObject_);
        if (!owner || !owner->getComponent<scene2d::SpriteRendererComponent>()
            || owner->getComponent<scene2d::SpriteAnimationComponent>())
            return failure("PLAYER-WINDOW2D-ANIMATION-BINDING");
        auto& animation = owner->addComponent<scene2d::SpriteAnimationComponent>(
            resources, scene2d::kEditorSpriteAnimationEventBudget);
        if (!animation.play_resource(animation_) || !animation.synchronizeSprite(scene))
            return failure("PLAYER-WINDOW2D-ANIMATION-BINDING");
    }
    bool burstPending = burstCount_ != 0;
    if (burstPending) {
        const auto* source = scene.findObjectByName(burstObject_);
        auto* owner = scene.findObject(targetId);
        if (!source || !source->active() || !owner || source == owner || !owner->active()
            || owner->getComponent<scene2d::ParticleEmitter2DComponent>()
            || !owner->addComponent<scene2d::ParticleEmitter2DComponent>(resources, burstCount_)
                .applyEditorAuthoringProperties(reflection::object(burst_)))
            return failure("PLAYER-WINDOW2D-BURST-BINDING");
    }
    const auto eventFor = [&](const char* key) {
        return scene.queueEvent(
            {targetId, "player.key", reflection::object(core::pmr::String(key))});
    };
    input::InputSystem actions({1, 0});
    if (!collectKey_.empty()) {
        input::InputActionMap map("pickup");
        const auto key = collectKey_ == "Space" ? input::InputKey::Space : input::InputKey::Enter;
        if (!map.bindButton("collect", input::InputBinding::key(key)).ok()
            || !actions.registerActionMap(std::move(map)).ok()
            || !actions.bindPlayerActionMap(0, "pickup").ok())
            return failure("PLAYER-WINDOW2D-ACTION-MAP");
    }
    platform::WindowSystem windows;
    if (!windows.initialize().success)
        return failure("PLAYER-WINDOW2D-WINDOW-SYSTEM");
    auto window = windows.createWindow(
        {"ARP Player", static_cast<int>(width_), static_cast<int>(height_), smoke, true});
    if (!window.valid())
        return failure("PLAYER-WINDOW2D-WINDOW");
    const rhi::semantics::UploadStagingMetadataBudget staging{1, stagingBytes_};
    auto rendering = platform::createDefaultRenderSystem(
        windows, window, "ARP Player", rhi::PresentationMode::VSync, nullptr, nullptr, &staging);
    if (!rendering.valid() || rendering.backend() != rhi::Backend::Vulkan)
        return failure("PLAYER-WINDOW2D-CAPABILITY");
    renderer::Scene2DRendererDesc description;
    description.shaderPath = shader_;
    description.maxInstances = maxSprites_ + hudCapacity_;
    description.maxAtlases = hudAtlas_ ? 2 : 1;
    const auto packetCapacity = description.maxInstances;
    description.frameSlots = 2;
    renderer::Scene2DRenderPipeline pipeline(std::move(description));
    auto created = pipeline.create({*rendering.gpuDevice(),
        rendering.colorFormat(),
        rhi::TextureFormat::Unknown,
        {width_, height_}});
    const auto atlas = resources.find<scene2d::SpriteAtlasResource>(atlas_);
    if (!created.success || !atlas.ready())
        return failure("PLAYER-WINDOW2D-PIPELINE");
    if (!pipeline.prepareAtlas(atlas.get()->renderImage()).success
        || (hudAtlas_ && !pipeline.prepareAtlas(hudAtlas_).success))
        return failure("PLAYER-WINDOW2D-ATLAS");
    render_graph::FrameGraph graph(
        *rendering.gpuDevice(), nullptr, render_graph::FrameGraph::BarrierTracing::Disabled);
    graph.reserveBuildStorage(hudAtlas_ ? 3 : 2, 1, 1);
    core::UniquePtr<audio::AudioSystem> sound;
    resource::ResourceHandle<resource::AudioClipResource> clip;
    if (!audio_.empty()) {
        clip = resources.find<resource::AudioClipResource>(audio_);
        if (!clip.ready() || !scene.findObjectByName(cueObject_))
            return failure("PLAYER-WINDOW2D-CUE-BINDING");
        sound = core::makeUnique<audio::AudioSystem>(audio::AudioSystemDesc{1, !smoke});
        if (sound->status() != audio::AudioStatus::Ready)
            return failure("PLAYER-WINDOW2D-AUDIO-DEVICE");
    }
    renderer::Viewport2DMapping mapping;
    scene2d::SceneSpriteExtractor extractor(resources, maxSprites_);
    scene2d::SpriteDrawPlan plan(maxSprites_);
    renderer::SpriteDrawPacket packet(packetCapacity);
    platform::WindowEventBatch events;
    events.windowEvents.reserve(objects);
    events.inputEvents.reserve(objects);
    core::GameClock clock(fixedStep, 4);
    auto previous = std::chrono::steady_clock::now();
    platform::RenderDocCaptureScope capture;
    unsigned captureIndex = smoke ? smokeFrames_ - 1 : 0;
    if (smoke && !hudBindings_.empty()) {
        if (const auto* index = std::getenv("ARP_ROOM_CAPTURE_FRAME")) {
            const core::StringView token(index);
            const auto end = index + token.size();
            const auto parsed = std::from_chars(index, end, captureIndex);
            if (parsed.ec != std::errc{} || parsed.ptr != end || captureIndex >= smokeFrames_)
                return failure("PLAYER-ROOM-CAPTURE-FRAME");
        }
    }
    unsigned frames = 0;
    bool cuePlayed = false;
    while (true) {
        if (slot && !slot->poll()) {
            rendering.waitGpuIdle();
            return 1;
        }
        if (session.stopping()) {
            rendering.waitGpuIdle();
            return 0;
        }
        events.clear();
        windows.pumpEvents(events);
        for (const auto& event : events.windowEvents) {
            if (event.type == platform::WindowEventType::CloseRequested) {
                rendering.waitGpuIdle();
                return 0;
            }
            if (event.type == platform::WindowEventType::Resized && window.pixelWidth() > 0
                && window.pixelHeight() > 0) {
                const rhi::Extent2D extent{static_cast<std::uint32_t>(window.pixelWidth()),
                    static_cast<std::uint32_t>(window.pixelHeight())};
                graph.resetForNextFrame();
                if (!rendering.resize(extent).success || !pipeline.resize(extent).success)
                    return failure("PLAYER-WINDOW2D-RESIZE");
            }
        }
        const bool mapped = mapping.configure(window.pixelWidth(),
            window.pixelHeight(),
            {static_cast<float>(width_), static_cast<float>(height_)},
            false);
        const auto clickAt = [&](core::Vec2 pixel) {
            core::Vec2 world;
            if (!mapping.screenToWorld(pixel, camera, pixelsPerUnit_, world))
                return true;
            return scene.queueEvent({targetId, "player.click.x", reflection::object(world.x)})
                && scene.queueEvent({targetId, "player.click.y", reflection::object(world.y)});
        };
        input::InputFrame keys;
        for (const auto& input : events.inputEvents) {
            if (!collectKey_.empty() && !smoke) {
                using Kind = platform::WindowInputEvent::Kind;
                if (input.kind == Kind::FocusLost) {
                    input::InputEvent lost;
                    lost.kind = input::InputEventKind::FocusLost;
                    keys.add(std::move(lost));
                } else if (input.key == platform::WindowKey::Space
                    || input.key == platform::WindowKey::Enter) {
                    const auto key = input.key == platform::WindowKey::Space
                        ? input::InputKey::Space
                        : input::InputKey::Enter;
                    if (input.kind == Kind::KeyDown)
                        keys.add(input::InputEvent::keyPressed(key));
                    if (input.kind == Kind::KeyUp)
                        keys.add(input::InputEvent::keyReleased(key));
                }
            }
            if (input.kind == platform::WindowInputEvent::Kind::MouseButtonDown
                && input.mouseButton == platform::WindowMouseButton::Left && input.hasPosition
                && mapped && window.width() > 0 && window.height() > 0
                && !clickAt({input.x * window.pixelWidth() / window.width(),
                    input.y * window.pixelHeight() / window.height()}))
                return failure("PLAYER-WINDOW2D-INPUT-BUDGET");
            if (input.kind != platform::WindowInputEvent::Kind::KeyDown)
                continue;
            if (input.key == platform::WindowKey::Escape) {
                rendering.waitGpuIdle();
                return 0;
            }
            if (const auto* key = direction(input.key); key && !eventFor(key))
                return failure("PLAYER-WINDOW2D-INPUT-BUDGET");
        }
        if (smoke && !pipeline.readyForFrame(frames)) {
            std::this_thread::yield();
            continue;
        }
        if (!collectKey_.empty()) {
            if (smoke && frames == 0 && !smokeKey_.empty())
                keys.add(input::InputEvent::keyPressed(
                    smokeKey_ == "Space" ? input::InputKey::Space : input::InputKey::Enter));
            if (!actions.beginFrame(keys).ok())
                return failure("PLAYER-WINDOW2D-ACTION-MAP");
            const auto state = actions.actionState(0);
            if (!state.ok()
                || (state.pressed("collect")
                    && !scene.queueEvent({targetId, "player.collect", reflection::object(true)})))
                return failure("PLAYER-WINDOW2D-INPUT-BUDGET");
        }
        const auto now = std::chrono::steady_clock::now();
        core::FixedStepFrame timing;
        if (!clock.advance(
                smoke ? fixedStep : std::chrono::duration<double>(now - previous).count(), timing))
            return failure("PLAYER-WINDOW2D-CLOCK");
        previous = now;
        if (smoke && room_) {
            const unsigned offset = hudBindings_.empty() ? 0 : 1;
            if (!resumed && frames >= offset && !eventFor(steps_[frames - offset].c_str()))
                return failure("PLAYER-WINDOW2D-INPUT-BUDGET");
        } else if (smoke && frames == 0) {
            if (smokeClicks_.empty() && smokeKey_.empty() && !eventFor("right"))
                return failure("PLAYER-WINDOW2D-INPUT-BUDGET");
            for (const auto click : smokeClicks_)
                if (!mapped
                    || !clickAt({mapping.origin().x + click.x * mapping.scale(),
                        mapping.origin().y + click.y * mapping.scale()}))
                    return failure("PLAYER-WINDOW2D-INPUT-BUDGET");
        }
        const auto delta = static_cast<float>(timing.stepSeconds);
        for (std::uint32_t step = 0; step < timing.steps; ++step) {
            const scene::SceneUpdateOptions tick{
                delta, clock.ticks() - timing.steps + step + 1, objects, components, delta};
            for (const auto action : {&scene::Scene::dispatchEvents,
                     &scene::Scene::fixedUpdate,
                     &scene::Scene::update}) {
                if (burstPending && action == &scene::Scene::fixedUpdate) {
                    const auto* source = scene.findObjectByName(burstObject_);
                    auto* owner = scene.findObject(targetId);
                    auto* emitter = owner
                        ? owner->getComponent<scene2d::ParticleEmitter2DComponent>()
                        : nullptr;
                    if (!source || !emitter)
                        return failure("PLAYER-WINDOW2D-BURST-BINDING");
                    if (!source->active()) {
                        const auto position = source->world_transform().translation;
                        if (!emitter->burst({position.x, position.y}, burstCount_))
                            return failure("PLAYER-WINDOW2D-BURST");
                        burstPending = false;
                    }
                }
                const auto result = (scene.*action)(tick);
                if (!result.ok()) {
                    std::fprintf(
                        stderr, "PLAYER-WINDOW2D-TICK %s\n", result.diagnostic().message.c_str());
                    return 1;
                }
                if (dynamicRoom && action == &scene::Scene::dispatchEvents) {
                    const auto* owner = scene.findObject(targetId);
                    if (!owner)
                        return failure("PLAYER-ROOM-ACTOR");
                    const auto pose = owner->world_transform();
                    const core::Vec2 from{accepted.translation.x, accepted.translation.y};
                    const core::Vec2 to{pose.translation.x, pose.translation.y};
                    core::Vec2 deltaPosition{to.x - from.x, to.y - from.y};
                    if (!std::isfinite(to.x) || !std::isfinite(to.y))
                        return failure("PLAYER-ROOM-POSITION");
                    if (!currentRoom->contains(to, actor_.radius)) {
                        deltaPosition = {};
                        ++blocked;
                    } else if (deltaPosition.x != 0 || deltaPosition.y != 0) {
                        if (!currentRoom->world->shapeCast(
                                actor_, from, 0, deltaPosition, currentRoom->walls))
                            return failure("PLAYER-ROOM-SWEEP");
                        if (!currentRoom->world->queryResults().empty()) {
                            deltaPosition = {};
                            ++blocked;
                        }
                    }
                    bool entered = false;
                    core::Vec2 position;
                    if (!currentRoom->advancePlayer(deltaPosition, position, entered))
                        return failure("PLAYER-ROOM-DYNAMIC-STEP");
                    const bool moved = position.x != from.x || position.y != from.y;
                    if (moved) {
                        if (moves == UINT32_MAX)
                            return failure("PLAYER-ROOM-MOVE-OVERFLOW");
                        ++moves;
                    }
                    const bool transferred = entered && currentRoom->destination;
                    if (transferred) {
                        position = currentRoom->arrival;
                        currentRoom = currentRoom->destination.get();
                        std::printf("PLAYER-ROOM-PORTAL event=SensorBegin arrival=%g,%g\n",
                            position.x,
                            position.y);
                    }
                    accepted.translation.x = position.x;
                    accepted.translation.y = position.y;
                    if (!scene.setWorldTransform(targetId, accepted).ok())
                        return failure("PLAYER-ROOM-BODY-SYNC");
                    if (entered && !transferred && moved) {
                        const auto& id = currentRoom->objectiveId;
                        if (!scene.queueEvent({targetId, "room.objective", reflection::object(id)})
                            || !scene.dispatchEvents(tick).ok())
                            return failure("PLAYER-ROOM-OBJECTIVE-EVENT");
                        std::printf("PLAYER-ROOM-OBJECTIVE event=SensorBegin id=%s x=%g y=%g\n",
                            id.c_str(),
                            position.x,
                            position.y);
                    }
                    if (transferred) {
                        Y::Node fields;
                        if (scripted) {
                            if (!scene.queueEvent({targetId,
                                    "room.arrived",
                                    reflection::object(core::pmr::String("Arrival"))})
                                || !scene.dispatchEvents(tick).ok())
                                return failure("PLAYER-ROOM-STATE-EVENT");
                            if (!snapshot("expectArrival", fields))
                                return failure("PLAYER-ROOM-STATE-ARRIVAL");
                        }
                        if (slot && !slot->save(moves, fields))
                            return failure("PLAYER-SAVE-REQUEST");
                    }
                } else if (room_ && !dynamicRoom) {
                    const auto* owner = scene.findObject(targetId);
                    if (!owner)
                        return failure("PLAYER-ROOM-ACTOR");
                    const auto pose = owner->world_transform();
                    const core::Vec2 from{accepted.translation.x, accepted.translation.y};
                    const core::Vec2 to{pose.translation.x, pose.translation.y};
                    if (from.x == to.x && from.y == to.y)
                        continue;
                    if (!std::isfinite(to.x) || !std::isfinite(to.y))
                        return failure("PLAYER-ROOM-POSITION");
                    // Check the entire scripted displacement, not just the destination cell.
                    const bool outside = !room_->contains(to, actor_.radius);
                    bool reject = outside;
                    if (!reject) {
                        if (!room_->world->shapeCast(
                                actor_, from, 0, {to.x - from.x, to.y - from.y}, {}))
                            return failure("PLAYER-ROOM-SWEEP");
                        reject = !room_->world->queryResults().empty();
                    }
                    if (smoke) {
                        std::printf("PLAYER-ROOM-STEP from=%g,%g to=%g,%g blocked=%u\n",
                            from.x,
                            from.y,
                            to.x,
                            to.y,
                            unsigned(reject));
                        if (reject && !outside) {
                            const auto& hit = room_->world->queryResults().front();
                            std::printf("PLAYER-ROOM-HIT point=%g,%g fraction=%g\n",
                                hit.point.x,
                                hit.point.y,
                                hit.fraction);
                        }
                    }
                    if (reject) {
                        if (!scene.setWorldTransform(targetId, accepted).ok())
                            return failure("PLAYER-ROOM-RESTORE");
                        ++blocked;
                    } else {
                        accepted = pose;
                    }
                }
            }
        }
        if (sound && !cuePlayed) {
            const auto* object = scene.findObjectByName(cueObject_);
            if (object && !object->active()) {
                if (!sound->play(clip.get()->view()).valid())
                    return failure("PLAYER-WINDOW2D-AUDIO-PLAY");
                cuePlayed = true;
                if (smoke) {
                    float sample[2]{};
                    sound->render(sample, 1);
                    if (!sound->renderedFrames())
                        return failure("PLAYER-WINDOW2D-AUDIO-PLAY");
                }
            }
        }
        if (window.pixelWidth() <= 0 || window.pixelHeight() <= 0
            || !pipeline.readyForFrame(frames)) {
            std::this_thread::yield();
            continue;
        }
        if (!mapped || !extractor.extract(scene, scene.extractTraversalSnapshot({objects})))
            return failure("PLAYER-WINDOW2D-DRAW-INPUT");
        if (room_) {
            const auto& tiles = currentRoom->runtime->items();
            if (tiles.size() + extractor.items().size() > maxSprites_)
                return failure("PLAYER-ROOM-DRAW-BUDGET");
            roomItems.assign(tiles.begin(), tiles.end());
            roomItems.insert(roomItems.end(), extractor.items().begin(), extractor.items().end());
        }
        if (!plan.build(resources, room_ ? roomItems : extractor.items())
            || !plan.copyRenderPacket(packet))
            return failure("PLAYER-WINDOW2D-DRAW-INPUT");
        const auto sceneSprites = packet.instances.size();
        if (!hudBindings_.empty()) {
            const auto* owner = scene.findObject(targetId);
            const auto* script = owner ? owner->findComponent(scriptId) : nullptr;
            if (!script)
                return failure("PLAYER-ROOM-HUD-OWNER");
            const auto instance = script->scriptInstance();
            for (const auto& binding : hudBindings_) {
                const auto value = descriptor->get(instance, binding.field);
                if (binding.boolean ? !value.is<bool>() : !value.is<int>())
                    return failure("PLAYER-ROOM-HUD-FIELD");
                const int index = binding.boolean ? int(value.cast<bool>()) : value.cast<int>();
                if (index < 0 || static_cast<std::size_t>(index) >= binding.variants.size())
                    return failure("PLAYER-ROOM-HUD-RANGE");
                const auto& glyphs = binding.variants[index];
                packet.instances.insert(packet.instances.end(), glyphs.begin(), glyphs.end());
                if (smoke)
                    std::printf(
                        "PLAYER-ROOM-HUD frame=%u %s=%d\n", frames, binding.field.c_str(), index);
            }
            packet.batches.push_back({hudAtlas_,
                static_cast<std::uint32_t>(sceneSprites),
                static_cast<std::uint32_t>(packet.instances.size() - sceneSprites)});
        } else if (hudAtlas_) {
            const auto* object = scene.findObjectByName(hudObject_);
            if (!object)
                return failure("PLAYER-WINDOW2D-HUD-OBJECT");
            const auto& glyphs = object->active() ? activeGlyphs_ : inactiveGlyphs_;
            packet.batches.push_back({hudAtlas_,
                static_cast<std::uint32_t>(sceneSprites),
                static_cast<std::uint32_t>(glyphs.size())});
            packet.instances.insert(packet.instances.end(), glyphs.begin(), glyphs.end());
            if (smoke && frames + 1 == smokeFrames_)
                std::printf("PLAYER-WINDOW2D-HUD hud=%s glyphs=%zu\n",
                    object->active() ? "active" : "inactive",
                    glyphs.size());
        }
        const auto frame = rendering.swapchain()->acquireNextFrame();
        if (!frame.success)
            return failure("PLAYER-WINDOW2D-ACQUIRE");
        auto image = rendering.swapchain()->acquiredImage(frame);
        if (!image.success || !image.texture)
            return failure("PLAYER-WINDOW2D-SURFACE");
        const bool captureFrame = frames == captureIndex;
        if (captureFrame)
            if (const auto* path = std::getenv("ARP_RENDERDOC_CAPTURE_PATH"))
                capture.begin(core::pmr::String(path));
        const auto drawn = pipeline.renderGraphFrame(
            graph, std::move(image), packet, mapping, camera, pixelsPerUnit_, frames);
        if (!drawn.success) {
            std::fprintf(stderr, "PLAYER-WINDOW2D-GRAPH %s\n", drawn.diagnostics.c_str());
            return 1;
        }
        if (!rendering.swapchain()->present(frame, {graph.submissionCompletion()}).success)
            return failure("PLAYER-WINDOW2D-PRESENT");
        if (frames++ == 0) {
            if (!session.ready())
                return failure("PLAYER-WINDOW2D-SESSION-READY");
            std::printf("PLAYER-WINDOW2D-READY sprites=%zu\n", sceneSprites);
        }
        if (captureFrame && smoke && frames < smokeFrames_) {
            rendering.waitGpuIdle();
            capture.end();
        }
        if (smoke ? frames == smokeFrames_ : captureFrame) {
            if (smoke) {
                rendering.waitGpuIdle();
                capture.end();
                if (room_) {
                    std::printf("PLAYER-ROOM x=%g y=%g blocked=%u cells=%zu sprites=%zu\n",
                        accepted.translation.x,
                        accepted.translation.y,
                        blocked,
                        currentRoom->runtime->items().size(),
                        sceneSprites);
                    if (dynamicRoom && currentRoom != room_->destination.get())
                        return failure("PLAYER-ROOM-PORTAL-NOT-ENTERED");
                    if (dynamicRoom)
                        std::printf("PLAYER-ROOM-PROGRESS moves=%u\n", moves);
                    if (scripted) {
                        Y::Node fields;
                        if (!snapshot(resumed ? "expectArrival" : "expectFinish", fields))
                            return failure(
                                resumed ? "PLAYER-ROOM-STATE-RESUME" : "PLAYER-ROOM-STATE-FINISH");
                    }
                    const auto expected = resumed ? room_->arrival : expectedPosition_;
                    if (accepted.translation.x != expected.x || accepted.translation.y != expected.y
                        || blocked != (resumed ? 0u : expectedBlocked_)
                        || sceneSprites <= currentRoom->runtime->items().size())
                        return failure("PLAYER-ROOM-EXPECTATION");
                    return 0;
                }
                if (!smokeClicks_.empty() || !smokeKey_.empty()) {
                    const auto* animated = scene.findObjectByName(animatedObject_);
                    const auto* sprite = animated
                        ? animated->getComponent<scene2d::SpriteRendererComponent>()
                        : nullptr;
                    const auto* owner = scene.findObject(targetId);
                    const auto* emitter = owner
                        ? owner->getComponent<scene2d::ParticleEmitter2DComponent>()
                        : nullptr;
                    std::printf(
                        "PLAYER-WINDOW2D-FRAME frame=%u sprites=%zu particles=%zu sprite=%s\n",
                        frames,
                        sceneSprites,
                        emitter ? emitter->particles().size() : std::size_t{0},
                        sprite ? sprite->desc().spriteResourceId.c_str() : "none");
                    if (!sceneSprites || scene.name() != smokeScene_ || burstPending
                        || (sound && !cuePlayed))
                        return failure("PLAYER-WINDOW2D-SMOKE-EXPECTATION");
                    std::printf("PLAYER-WINDOW2D-SMOKE scene=%s audio=%s\n",
                        scene.name().c_str(),
                        cuePlayed ? "played" : "disabled");
                    return 0;
                }
                const auto* moved = scene.findObject(targetId);
                if (!sceneSprites || !moved || moved->local_transform().translation.x <= 0)
                    return failure("PLAYER-WINDOW2D-SMOKE-INPUT-OR-SPRITE");
                return 0;
            }
            capture.end();
        }
    }
}

} // namespace arp::player
