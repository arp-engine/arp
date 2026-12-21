#include "2d/sprite_resources.h"

#include "core/encoding/yaml_contract.h"
#include "core/io/file_io.h"
#include "renderer/ui/ui_text_layout.h"
#include "resource/prefab_asset_resources.h"
#include "resource/resource_source_io.h"

#include <algorithm>

namespace arp::scene2d {
namespace {
resource::ResourceReference makeReference(core::pmr::String id, const char* type)
{
    return {std::move(id), core::pmr::String(type), {}, "Contract Complete", {}};
}

resource::ResourceLoadResult outcome(
    const resource::ResourceBase& resource, const char* diagnostic = nullptr)
{
    resource::ResourceLoadResult r;
    r.resourceId = resource.reference().id;
    r.resourceType = resource.reference().type;
    r.success = diagnostic == nullptr;
    r.state = r.success ? resource::ResourceState::Ready : resource::ResourceState::Failed;
    if (diagnostic)
        r.diagnostics = diagnostic;
    return r;
}

float number(const core::YamlContract::Node& n, const char* key)
{
    const auto& v = core::YamlContract::required(n, key);
    if (!v.is_integer() && !v.is_float_number())
        core::YamlContract::fail();
    const auto result = v.get_value<float>();
    if (!std::isfinite(result))
        core::YamlContract::fail();
    return result;
}
} // namespace

bool SpriteParticleEffectResource::validProperties(
    const ParticleEmitter2DEditorProperties& properties) noexcept
{
    if (properties.spriteId.size() > 512u || !std::isfinite(properties.lifetimeSeconds)
        || properties.lifetimeSeconds <= 0.0f || !std::isfinite(properties.size)
        || properties.size <= 0.0f || !std::isfinite(properties.velocitySpread.x)
        || !std::isfinite(properties.velocitySpread.y) || properties.velocitySpread.x < 0.0f
        || properties.velocitySpread.y < 0.0f || !std::isfinite(properties.color.x)
        || !std::isfinite(properties.color.y) || !std::isfinite(properties.color.z)
        || !std::isfinite(properties.color.w) || properties.color.w < 0.0f
        || properties.color.w > 1.0f)
        return false;
    return true;
}

SpriteParticleEffectResource::SpriteParticleEffectResource(core::pmr::String id,
    core::pmr::String spriteId,
    core::pmr::String path,
    std::size_t maxBytes,
    resource::ResourceFileOrigin origin)
    : ResourceBase(makeReference(std::move(id), "SpriteParticleEffectResource")),
      path_(std::move(path)), maxBytes_(maxBytes), origin_(origin)
{
    properties_.spriteId = std::move(spriteId);
    addDependency({properties_.spriteId, "particle-sprite"});
}

bool SpriteParticleEffectResource::collectFileReadIntents(resource::ResourceManager&,
    core::pmr::Vector<resource::ResourceFileReadIntent>& intents,
    core::pmr::String& diagnostic) const
{
    if (!resource::appendResourceReadIntent(path_, maxBytes_, intents, diagnostic, origin_))
        return false;
    intents.back().role = "sprite-particle-effect";
    return true;
}

resource::ResourceLoadResult SpriteParticleEffectResource::load(
    resource::ResourceManager& manager, const resource::ResourceLoadContext& context)
{
    if (!maxBytes_ || !resource::isResourceUuid(reference().id)
        || !resource::isResourceUuid(properties_.spriteId)
        || !manager.find<SpriteResource>(properties_.spriteId).ready())
        return outcome(*this, "ARP-2D-EFFECT-BINDING");
    const auto valid = resource::validateResourceReadIntent(path_, maxBytes_, origin_);
    if (valid.diagnostic)
        return outcome(*this, valid.diagnostic);
    auto source = resource::readResourceText(path_, context, maxBytes_, &origin_);
    if (!source.success)
        return outcome(*this, source.diagnostics.c_str());
    try {
        using Y = core::YamlContract;
        const auto node = Y::parseSingleDocument(source.text);
        Y::onlyKeys(node,
            {"type",
                "contractVersion",
                "resourceId",
                "spriteId",
                "lifetimeSeconds",
                "size",
                "velocitySpread",
                "color",
                "seed",
                "layer",
                "order"});
        if (Y::text(node, "type") != "arp.sprite-particle-effect"
            || Y::uint32(node, "contractVersion") != 1
            || Y::text(node, "resourceId") != reference().id
            || Y::text(node, "spriteId") != properties_.spriteId)
            return outcome(*this, "ARP-2D-EFFECT-CONTRACT");
        auto& p = properties_;
        p.lifetimeSeconds = number(node, "lifetimeSeconds");
        p.size = number(node, "size");
        const auto spread = Y::floatArray<2>(node, "velocitySpread");
        const auto color = Y::floatArray<4>(node, "color");
        p.velocitySpread = {spread[0], spread[1]};
        p.color = {color[0], color[1], color[2], color[3]};
        p.seed = Y::uint32(node, "seed");
        p.layer = Y::int32(node, "layer");
        p.order = Y::int32(node, "order");
        if (!validProperties(p))
            return outcome(*this, "ARP-2D-EFFECT-PROPERTIES");
    } catch (...) {
        return outcome(*this, "ARP-2D-EFFECT-YAML");
    }
    return manager.admitResourceMetadata(*this, context.policy);
}

SpriteAtlasResource::SpriteAtlasResource(core::pmr::String id,
    core::pmr::String metadataPath,
    core::pmr::String pngPath,
    std::size_t maxBytes,
    resource::ResourceFileOrigin origin)
    : ResourceBase(makeReference(std::move(id), "SpriteAtlasResource")),
      metadataPath_(std::move(metadataPath)), pngPath_(std::move(pngPath)), maxBytes_(maxBytes),
      sourceOrigin_(origin)
{}

bool SpriteAtlasResource::collectFileReadIntents(resource::ResourceManager&,
    core::pmr::Vector<resource::ResourceFileReadIntent>& intents,
    core::pmr::String& diagnostic) const
{
    if (!maxBytes_ || metadataPath_.empty() || pngPath_.empty()) {
        diagnostic = "ARP-2D-SOURCE-CONFIG";
        return false;
    }
    for (const auto* p : {&metadataPath_, &pngPath_}) {
        if (!resource::appendResourceReadIntent(*p, maxBytes_, intents, diagnostic, sourceOrigin_))
            return false;
        intents.back().role = "sprite-atlas";
    }
    return true;
}

resource::ResourceLoadResult SpriteAtlasResource::load(
    resource::ResourceManager& manager, const resource::ResourceLoadContext& c)
{
    if (!maxBytes_ || !resource::isResourceUuid(reference().id))
        return outcome(*this, "ARP-2D-RESOURCE-CONFIG");
    for (const auto* path : {&metadataPath_, &pngPath_}) {
        const auto valid = resource::validateResourceReadIntent(*path, maxBytes_, sourceOrigin_);
        if (valid.diagnostic)
            return outcome(*this, valid.diagnostic);
    }
    auto metadata = resource::readResourceText(metadataPath_, c, maxBytes_, &sourceOrigin_);
    if (!metadata.success)
        return outcome(*this, metadata.diagnostics.c_str());
    try {
        using Y = core::YamlContract;
        auto n = Y::Node::deserialize(metadata.text);
        if (Y::text(n, "type") != "arp.sprite-atlas" || Y::uint32(n, "contractVersion") != 1
            || Y::text(n, "resourceId") != reference().id || Y::text(n, "filter") != "nearest"
            || Y::text(n, "alpha") != "straight")
            return outcome(*this, "ARP-2D-ATLAS-CONTRACT");
        const auto width = Y::uint32(n, "width"), height = Y::uint32(n, "height");
        const auto decodedBudget =
            c.maxDecodedBytes ? std::min(maxBytes_, c.maxDecodedBytes) : maxBytes_;
        if (!width || !height || std::uint64_t(width) * height > decodedBudget / 4)
            return outcome(*this, "ARP-2D-ATLAS-BUDGET");
        const auto& sequence = Y::sequence(n, "slices");
        if (sequence.empty() || sequence.size() > std::uint64_t(width) * height)
            return outcome(*this, "ARP-2D-ATLAS-SLICES");
        core::pmr::Vector<SpriteSlice> slices{&core::defaultCpuMemoryResource()};
        for (const auto& node : sequence) {
            SpriteSlice s;
            s.name = Y::text(node, "name");
            s.x = Y::uint32(node, "x");
            s.y = Y::uint32(node, "y");
            s.width = Y::uint32(node, "width");
            s.height = Y::uint32(node, "height");
            s.pivot = {number(node, "pivotX"), number(node, "pivotY")};
            s.pixelsPerUnit = number(node, "pixelsPerUnit");
            if (s.name.empty() || !s.width || !s.height || s.x > width || s.y > height
                || s.width > width - s.x || s.height > height - s.y || s.pixelsPerUnit <= 0
                || s.pivot.x < 0 || s.pivot.x > 1 || s.pivot.y < 0 || s.pivot.y > 1
                || std::any_of(slices.begin(), slices.end(), [&](const auto& v) {
                       return v.name == s.name;
                   }))
                return outcome(*this, "ARP-2D-ATLAS-SLICE-INVALID");
            slices.push_back(std::move(s));
        }
        auto encoded = resource::readResourceSource(pngPath_, c, maxBytes_, false, &sourceOrigin_);
        if (!encoded.success)
            return outcome(*this, encoded.diagnostics.c_str());
        auto decoded = assets::decodeImageToRgba8(
            core::ArrayView<const std::uint8_t>(encoded.bytes.data(), encoded.bytes.size()),
            "image/png",
            Y::boolean(n, "srgb"),
            decodedBudget);
        if (!decoded.success)
            return outcome(*this, decoded.diagnostics.c_str());
        if (decoded.image.width != width || decoded.image.height != height)
            return outcome(*this, "ARP-2D-ATLAS-EXTENT-MISMATCH");
        slices_ = std::move(slices);
        image_ =
            core::makeShared<renderer::SpriteAtlasImage>(reference().id, std::move(decoded.image));
        return manager.admitResourceMetadata(*this, c.policy);
    } catch (...) {
        return outcome(*this, "ARP-2D-ATLAS-YAML-INVALID");
    }
}

const SpriteSlice* SpriteAtlasResource::slice(std::string_view name) const
{
    for (const auto& s : slices_)
        if (std::string_view(s.name) == name)
            return &s;
    return nullptr;
}

SpriteResource::SpriteResource(
    core::pmr::String id, core::pmr::String atlasId, core::pmr::String name)
    : ResourceBase(makeReference(std::move(id), "SpriteResource")), atlasId_(std::move(atlasId)),
      sliceName_(std::move(name))
{
    addDependency({atlasId_, "sprite-atlas"});
}

SpriteFontResource::SpriteFontResource()
    : ResourceBase(
          makeReference(core::pmr::String(&core::defaultCpuMemoryResource()), resourceTypeName()))
{}

SpriteFontResource::SpriteFontResource(core::pmr::String id, SpriteFontResourceDesc desc)
    : ResourceBase(makeReference(std::move(id), resourceTypeName())), desc_(std::move(desc))
{}

resource::ResourceLoadResult SpriteFontResource::load(
    resource::ResourceManager& manager, const resource::ResourceLoadContext& context)
{
    if (!resource::isResourceUuid(reference().id) || desc_.maxTextBytes == 0u
        || desc_.maxTextBytes > 512u || desc_.glyphs.empty())
        return outcome(*this, "ARP-2D-SPRITE-FONT-CONFIG");

    core::pmr::Vector<SpriteFontGlyph> resolved{&core::defaultCpuMemoryResource()};
    resolved.reserve(desc_.glyphs.size());
    for (std::size_t glyphIndex = 0; glyphIndex < desc_.glyphs.size(); ++glyphIndex) {
        const auto& glyph = desc_.glyphs[glyphIndex];
        if (glyph.codepoint < 32u || (glyph.codepoint >= 127u && glyph.codepoint < 160u)
            || !renderer::ui::TextShapingService::supportsHanLabelCodepoint(glyph.codepoint)
            || !std::isfinite(glyph.pivotOffset.x) || !std::isfinite(glyph.pivotOffset.y)
            || !resource::isResourceUuid(glyph.spriteResourceId) || !std::isfinite(glyph.advance)
            || glyph.advance <= 0.0f
            || std::any_of(
                desc_.glyphs.begin(),
                desc_.glyphs.begin() + glyphIndex,
                [&](const auto& previous) {
                    return glyph.codepoint == previous.codepoint;
                }))
            return outcome(*this, "ARP-2D-SPRITE-FONT-GLYPH");

        auto sprite = manager.find<SpriteResource>(glyph.spriteResourceId);
        if (!sprite.ready())
            return outcome(*this, "ARP-2D-SPRITE-FONT-SPRITE-NOT-READY");
        addDependency({glyph.spriteResourceId, "sprite-font-glyph"});
        resolved.push_back({glyph.codepoint, sprite, glyph.advance, glyph.pivotOffset});
    }

    resolvedGlyphs_ = std::move(resolved);
    return manager.admitResourceMetadata(*this, context.policy);
}

namespace {
core::UniquePtr<resource::ResourceBase> createSpriteFontResource(const reflection::object& payload)
{
    auto* typed = payload.cast<SpriteFontResourceDesc*>();
    return typed ? core::makeUnique<SpriteFontResource>(
                       core::pmr::String(&core::defaultCpuMemoryResource()), *typed)
                 : nullptr;
}
} // namespace

void registerSpriteFontResourceType()
{
    auto& factory = resource::prefabResourceFactory();
    if (!factory.supports(SpriteFontResource::resourceTypeName()))
        (void)factory.registerType(
            SpriteFontResource::resourceTypeName(), &createSpriteFontResource);
}

resource::ResourceLoadResult SpriteResource::load(
    resource::ResourceManager& manager, const resource::ResourceLoadContext& c)
{
    auto atlas = manager.find<SpriteAtlasResource>(atlasId_);
    if (!atlas.ready() || !atlas.get()->slice(sliceName_))
        return outcome(*this, "ARP-2D-SPRITE-ATLAS-NOT-READY");
    atlas_ = atlas;
    slice_ = atlas.get()->slice(sliceName_);
    return manager.admitResourceMetadata(*this, c.policy);
}

SpriteAnimationResource::SpriteAnimationResource(
    core::pmr::String id, core::pmr::Vector<SpriteAnimationFrame> frames, bool loop)
    : ResourceBase(makeReference(std::move(id), "SpriteAnimationResource")),
      frames_(std::move(frames)), loop_(loop)
{
    for (const auto& f : frames_)
        addDependency({f.spriteId, "animation-frame"});
}

resource::ResourceLoadResult SpriteAnimationResource::load(
    resource::ResourceManager& manager, const resource::ResourceLoadContext& c)
{
    if (frames_.empty())
        return outcome(*this, "ARP-2D-ANIMATION-EMPTY");
    for (auto& f : frames_) {
        f.sprite = manager.find<SpriteResource>(f.spriteId);
        if (!std::isfinite(f.seconds) || f.seconds <= 0 || !f.sprite.ready())
            return outcome(*this, "ARP-2D-ANIMATION-FRAME-INVALID");
    }
    return manager.admitResourceMetadata(*this, c.policy);
}
} // namespace arp::scene2d
