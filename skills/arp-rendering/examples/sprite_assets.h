#pragma once

#include "2d/sprite_resources.h"
#include "2d/sprite_text_component.h"
#include "core/io/filesystem_path.h"
#include "core/text/utf8.h"
#include "scene/scene.h"
#include "sprite_binding.h"
#include "ui/ui_bitmap_font_resource.h"

#include <algorithm>
#include <cstdio>
#include <optional>

namespace project {
// Bind one cooked UI font to a scene repertoire. Both host templates use the
// same Resource identities, glyph metrics and world-space placement.
class SceneFont final {
public:
    static constexpr auto fontAtlasId = "36236de0-5cd5-42b1-a6e1-9f25554dbcc5";
    static constexpr auto signId = "f9eb3333-f9ec-4bf4-b28d-919e60a1c06e";
    static constexpr unsigned budget = 128;

    int load(arp::resource::ResourceManager& resources,
        const std::filesystem::path& assets,
        const arp::core::pmr::String& text)
    {
        using namespace arp;
        const auto failure = [](const char* id, const char* details = "") {
            std::fprintf(stderr, "%s %s\n", id, details);
            return 1;
        };
        constexpr auto fontId = "5cb8fc7c-4ea2-4c37-b702-3dd4722a8fee";
        if (text.empty() || text.size() > budget)
            return failure("ARP-SIGN-TEXT");
        resource::ResourceLoadContext context;
        context.maxDecodedBytes = 16u * 1024 * 1024;
        const auto atlas = resources.load<scene2d::SpriteAtlasResource>(context,
            fontAtlasId,
            core::FilePath::utf8(assets / "font.atlas.yaml"),
            core::FilePath::utf8(assets / "font.png"),
            context.maxDecodedBytes);
        if (!atlas.success)
            return failure("ARP-SIGN-ATLAS", atlas.diagnostics.c_str());
        const auto loaded = resources.load<ui::UiBitmapFontResource>(context,
            fontId,
            core::FilePath::utf8(assets / "font.yaml"),
            fontAtlasId,
            128u * 1024,
            95u);
        const auto font = resources.find<ui::UiBitmapFontResource>(fontId);
        if (!loaded.success || !font.ready() || font.get()->fontToken() != "ui.menu")
            return failure("ARP-SIGN-FONT", loaded.diagnostics.c_str());
        scene2d::SpriteFontResourceDesc desc;
        desc.maxTextBytes = budget;
        const auto decoded = core::decodeUtf8(text);
        if (!decoded.success)
            return failure("ARP-SIGN-TEXT");
        for (const auto code : decoded.codepoints) {
            if (std::any_of(desc.glyphs.begin(), desc.glyphs.end(), [code](const auto& g) {
                    return g.codepoint == code;
                }))
                continue;
            const auto* glyph = font.get()->glyph(code);
            if (!glyph) {
                std::fprintf(
                    stderr, "ARP-SIGN-GLYPH-MISSING U+%04X\n", static_cast<unsigned>(code));
                return 1;
            }
            char id[40];
            std::snprintf(id, sizeof(id), "ed4c3e26-2119-460e-b5bb-%012u", code);
            if (!resources.load<scene2d::SpriteResource>({}, id, fontAtlasId, glyph->sliceName)
                    .success
                || !font.get()->appendSpriteGlyph(
                    code, resources.find<scene2d::SpriteResource>(id), desc))
                return failure("ARP-SIGN-GLYPH-BINDING");
        }
        const auto sign = resources.load<scene2d::SpriteFontResource>({}, signId, std::move(desc));
        if (!sign.success)
            return failure("ARP-SIGN-METRICS", sign.diagnostics.c_str());
        sizePx_ = font.get()->sizePx();
        return 0;
    }

    static bool bind(
        arp::scene2d::SpriteTextComponent& label, const arp::core::pmr::String& text, int layer)
    {
        using namespace arp;
        scene2d::SpriteTextEditorProperties properties;
        properties.fontResourceId = signId;
        properties.text = text;
        properties.layer = layer;
        return label.applyEditorAuthoringProperties(reflection::object(std::move(properties)));
    }

    void center(arp::scene::GameObject& owner,
        const arp::scene2d::SpriteTextComponent& label,
        float pixelsPerUnit) const
    {
        const float scale = float(sizePx_) / pixelsPerUnit;
        auto transform = owner.local_transform();
        transform.scale = {scale, scale, 1};
        transform.translation = {-label.layout().width() * scale / 2, scale / 2, 0};
        owner.set_local_transform(transform);
    }

private:
    unsigned sizePx_ = 0;
};

// Both native and scripted scenes consume the same atlas bindings. Repeated
// frames reuse their SpriteResource, but retain individual timing and events.
class SpriteAssets final {
public:
    static constexpr auto particleId = "00000000-0000-4000-8000-000000000003";
    static constexpr auto clipId = "00000000-0000-4000-8000-000000000004";
    static constexpr auto effectId = "00000000-0000-4000-8000-000000000005";

    explicit SpriteAssets(arp::resource::ResourceManager& resources) : resources_(resources) {}

    static int checkPackage(const std::filesystem::path& assets)
    {
        arp::resource::ResourceManager resources;
        SpriteAssets bindings(resources);
        if (!bindings.load(assets, true, true) || !bindings.loadClip(true))
            return 1;
        std::puts("ARP-SPRITE-PACKAGE-READY");
        return 0;
    }

    bool load(const std::filesystem::path& assets, bool animate, bool particles)
    {
        using namespace arp;
        resource::ResourceLoadContext context;
        context.maxDecodedBytes = 16u * 1024 * 1024;
        const auto loaded = resources_.load<scene2d::SpriteAtlasResource>(context,
            atlasId,
            core::FilePath::utf8(assets / "atlas.yaml"),
            core::FilePath::utf8(assets / "atlas.png"),
            context.maxDecodedBytes);
        const auto atlas = resources_.find<scene2d::SpriteAtlasResource>(atlasId);
        if (!loaded.success || !atlas.ready())
            return fail("ARP-SPRITE-ATLAS", loaded.diagnostics.c_str());
        const auto sprite = [&](const char* id, const char* slice) {
            auto current = resources_.find<scene2d::SpriteResource>(id);
            if (current.ready()) {
                return current.get()->slice() == atlas.get()->slice(slice)
                    || fail("ARP-SPRITE-SLICE-ID", slice);
            }
            return resources_.load<scene2d::SpriteResource>({}, id, atlasId, slice).success
                || fail("ARP-SPRITE-SLICE", slice);
        };
        for (const auto& frame : spriteFrames) {
            if (!sprite(frame.id, frame.slice))
                return false;
            if (!animate)
                break;
        }
        if (!particles)
            return true;
        if (!sprite(particleId, particleSlice))
            return false;
        const auto effect = resources_.load<scene2d::SpriteParticleEffectResource>(
            {}, effectId, particleId, core::FilePath::utf8(assets / "spark.yaml"), 4096u);
        return effect.success || fail("ARP-SPRITE-EFFECT", effect.diagnostics.c_str());
    }

    bool loadClip(bool loop, std::optional<double> seconds = {})
    {
        using namespace arp;
        core::pmr::Vector<scene2d::SpriteAnimationFrame> sequence;
        for (const auto& frame : spriteFrames)
            sequence.push_back({frame.id, seconds.value_or(frame.seconds), frame.event});
        const auto clip = resources_.load<scene2d::SpriteAnimationResource>(
            {}, clipId, std::move(sequence), loop);
        return clip.success || fail("ARP-SPRITE-CLIP", clip.diagnostics.c_str());
    }

private:
    static bool fail(const char* id, const char* detail)
    {
        std::fprintf(stderr, "%s %s\n", id, detail);
        return false;
    }

    arp::resource::ResourceManager& resources_;
};
} // namespace project
