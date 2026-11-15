#include "ui/ui_theme_resource.h"

#include "reflection/reflection.h"
#include "resource/resource_source_io.h"
#include "ui/detail/ui_content_fingerprint.h"
#include "ui/detail/ui_resource_yaml.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <exception>
#include <fkYAML/node.hpp>
#include <system_error>
#include <utility>

namespace arp::ui {

namespace {

using namespace detail::resource_yaml;

bool fontTokenExists(
    const arp::core::pmr::Vector<UiFontFaceDesc>& fonts, const arp::core::pmr::String& tokenId)
{
    return std::find_if(fonts.begin(), fonts.end(), [&](const UiFontFaceDesc& font) {
        return font.tokenId == tokenId;
    }) != fonts.end();
}

std::filesystem::path resolveAtlasMetadataPath(const UiThemeResourceLoadDesc& desc,
    const YamlNode& themeRoot,
    arp::core::pmr::String& expectedAtlasResourceId,
    arp::core::pmr::String& diagnostics)
{
    const auto* atlasReferences = findMappingValue(themeRoot, "atlasReferences");
    if (atlasReferences == nullptr || !atlasReferences->is_sequence()
        || atlasReferences->get_value_ref<const YamlNode::sequence_type&>().empty()) {
        diagnostics = resourceText("UI theme requires at least one atlasReferences entry.");
        return {};
    }
    const auto& first = atlasReferences->get_value_ref<const YamlNode::sequence_type&>().front();
    const auto* resourceId = findMappingValue(first, "resourceId");
    const auto* metadataPath = findMappingValue(first, "metadataPath");
    if (resourceId == nullptr || !resourceId->is_string() || metadataPath == nullptr
        || !metadataPath->is_string()) {
        diagnostics =
            resourceText("UI theme atlasReferences entry requires resourceId and metadataPath.");
        return {};
    }
    expectedAtlasResourceId = yamlString(*resourceId);

    if (desc.atlasMetadataPath.empty())
        diagnostics = "UI-THEME-ATLAS-PATH-REQUIRED";
    return desc.atlasMetadataPath;
}

bool parseThemeYaml(const UiThemeResourceLoadDesc& desc,
    const YamlNode& root,
    UiThemeResourceData& out,
    std::filesystem::path& atlasMetadataPath,
    arp::core::pmr::String& expectedAtlasResourceId,
    arp::core::pmr::String& diagnostics)
{
    if (!requireRootContract(root, "ui.theme", kUiThemeResourceContract, "UI theme", diagnostics)) {
        return false;
    }
    const auto* status = findMappingValue(root, "status");
    if (status == nullptr || !status->is_string() || !validResourceStatus(yamlString(*status))) {
        diagnostics =
            resourceText("UI theme requires Contract Complete or Prototype Complete status.");
        return false;
    }
    const auto* themeId = findMappingValue(root, "themeId");
    const auto* colorTokens = findMappingValue(root, "colorTokens");
    const auto* fontTokens = findMappingValue(root, "fontTokens");
    const auto* styleBindings = findMappingValue(root, "styleBindings");
    if (themeId == nullptr || !themeId->is_string() || colorTokens == nullptr
        || !colorTokens->is_sequence() || fontTokens == nullptr || !fontTokens->is_sequence()
        || styleBindings == nullptr || !styleBindings->is_sequence()) {
        diagnostics =
            resourceText("UI theme requires themeId, fontTokens, colorTokens, and styleBindings.");
        return false;
    }

    out.theme = UiTheme(yamlString(*themeId));

    for (const auto& fontToken : fontTokens->get_value_ref<const YamlNode::sequence_type&>()) {
        const auto* tokenId = findMappingValue(fontToken, "tokenId");
        const auto* family = findMappingValue(fontToken, "family");
        const auto* sourcePath = findMappingValue(fontToken, "sourcePath");
        const auto* sizePx = findMappingValue(fontToken, "sizePx");
        const auto* weight = findMappingValue(fontToken, "weight");
        const auto* lineHeightPx = findMappingValue(fontToken, "lineHeightPx");
        UiFontFaceDesc font;
        if (tokenId == nullptr || !tokenId->is_string() || family == nullptr || !family->is_string()
            || sourcePath == nullptr || !sourcePath->is_string() || sizePx == nullptr
            || weight == nullptr || lineHeightPx == nullptr || !yamlUnsigned(*sizePx, font.sizePx)
            || !yamlUnsigned(*weight, font.weight)
            || !yamlUnsigned(*lineHeightPx, font.lineHeightPx)) {
            diagnostics = resourceText(
                "UI theme font token requires tokenId, family, sourcePath, sizePx, weight, and lineHeightPx.");
            return false;
        }
        font.tokenId = yamlString(*tokenId);
        font.family = yamlString(*family);
        font.sourcePath = std::filesystem::u8path(yamlString(*sourcePath));
        out.theme.addToken({font.tokenId, UiThemeTokenValue::fromText(font.family)});
        out.fonts.push_back(std::move(font));
    }

    arp::core::pmr::UnorderedMap<arp::core::pmr::String, UiControlColorValue> colors{
        &arp::core::defaultCpuMemoryResource()};
    for (const auto& token : colorTokens->get_value_ref<const YamlNode::sequence_type&>()) {
        const auto* tokenId = findMappingValue(token, "tokenId");
        const auto* rgba = findMappingValue(token, "rgba");
        if (tokenId == nullptr || !tokenId->is_string() || rgba == nullptr
            || !rgba->is_sequence()) {
            diagnostics = resourceText("UI theme color token requires tokenId and rgba.");
            return false;
        }
        const auto& values = rgba->get_value_ref<const YamlNode::sequence_type&>();
        if (values.size() != 4u) {
            diagnostics = resourceText("UI theme color token requires four rgba values.");
            return false;
        }
        UiControlColorValue color;
        if (!yamlNumber(values[0], color.r) || !yamlNumber(values[1], color.g)
            || !yamlNumber(values[2], color.b) || !yamlNumber(values[3], color.a)) {
            diagnostics = resourceText("UI theme color token rgba values must be finite numbers.");
            return false;
        }
        const auto colorTokenId = yamlString(*tokenId);
        colors[colorTokenId] = color;
        out.theme.addToken(
            {colorTokenId, UiThemeTokenValue::fromColor(color.r, color.g, color.b, color.a)});
    }

    for (const auto& binding : styleBindings->get_value_ref<const YamlNode::sequence_type&>()) {
        const auto* styleId = findMappingValue(binding, "styleId");
        const auto* baseToken = findMappingValue(binding, "baseToken");
        const auto* fontToken = findMappingValue(binding, "fontToken");
        if (styleId == nullptr || !styleId->is_string() || baseToken == nullptr
            || !baseToken->is_string() || fontToken == nullptr || !fontToken->is_string()) {
            diagnostics =
                resourceText("UI theme style binding requires styleId, baseToken, and fontToken.");
            return false;
        }
        const auto baseTokenId = yamlString(*baseToken);
        const auto colorFound = colors.find(baseTokenId);
        if (colorFound == colors.end()) {
            diagnostics = resourceText("UI theme style binding references missing color token: ");
            diagnostics += baseTokenId;
            return false;
        }
        const auto fontTokenId = yamlString(*fontToken);
        if (!fontTokenExists(out.fonts, fontTokenId)) {
            diagnostics = resourceText("UI theme style binding references missing font token: ");
            diagnostics += fontTokenId;
            return false;
        }
        const auto styleTokenId = yamlString(*styleId);
        out.styleColors[styleTokenId] = colorFound->second;
        out.styleFonts[styleTokenId] = fontTokenId;
        out.theme.addToken({
            styleTokenId,
            UiThemeTokenValue::fromColor(colorFound->second.r,
                colorFound->second.g,
                colorFound->second.b,
                colorFound->second.a),
        });
    }

    atlasMetadataPath = resolveAtlasMetadataPath(desc, root, expectedAtlasResourceId, diagnostics);
    return !atlasMetadataPath.empty();
}

arp::core::pmr::String themePayloadYaml(const arp::core::pmr::String& resourceType,
    const UiThemeResourceLoadDesc& desc,
    const std::filesystem::path& atlasMetadataPath,
    const UiThemeResourceData& data)
{
    arp::core::pmr::String yaml(&arp::core::defaultCpuMemoryResource());
    yaml += "type: ";
    yaml += resourceType;
    yaml += "\nfields:\n";
    yaml += "  contractVersion: ";
    yaml += kUiThemeResourceContract;
    yaml += "\n  themeId: ";
    yaml += data.theme.themeId();
    yaml += "\n  themeSource: ";
    yaml += pathToText(desc.themePath);
    yaml += "\n  atlasMetadataSource: ";
    yaml += pathToText(atlasMetadataPath);
    yaml += "\n  atlasResourceId: ";
    yaml += data.atlasResourceId;
    yaml += "\n  atlasWidth: ";
    appendUnsigned(yaml, static_cast<std::uint64_t>(data.atlasWidth));
    yaml += "\n  atlasHeight: ";
    appendUnsigned(yaml, static_cast<std::uint64_t>(data.atlasHeight));
    yaml += "\n  fontTokenCount: ";
    appendUnsigned(yaml, data.fonts.size());
    yaml += "\n  styleBindingCount: ";
    appendUnsigned(yaml, data.styleColors.size());
    yaml += "\n";
    return yaml;
}

arp::core::pmr::String themeEnvelopeYaml(const UiThemeResourceLoadDesc& desc,
    const arp::core::pmr::String& resourceType,
    const arp::core::pmr::String& payloadYaml,
    const arp::core::pmr::String& atlasManagerResourceId,
    std::uint32_t contentHash)
{
    arp::core::pmr::String yaml(&arp::core::defaultCpuMemoryResource());
    yaml += "format: ArpRuntimeResource\n";
    yaml += "version: 1\n";
    yaml += "resourceId: ";
    yaml += desc.resourceId;
    yaml += "\nresourceType: ";
    yaml += resourceType;
    yaml += "\n";
    if (!desc.alias.empty()) {
        yaml += "alias: ";
        yaml += desc.alias;
        yaml += "\n";
    }
    yaml += "displayName: UI Theme Resource\n";
    yaml += "status: ";
    yaml += desc.status;
    yaml += "\ncontentHash: ";
    appendUnsigned(yaml, contentHash);
    yaml += "\ndependencies:\n";
    yaml += "  - id: ";
    yaml += atlasManagerResourceId;
    yaml += "\n    usage: ";
    yaml += contracts::kUsageAtlasMetadata;
    yaml += "\n";
    yaml += "payload:\n";
    appendIndentedBlock(yaml, payloadYaml, "  ");
    return yaml;
}

void registerUiThemeResourceReflection()
{
    static bool registered = false;
    if (registered) {
        return;
    }
    (void)arp::reflection::registration::class_<UiThemeResource>{kUiThemeResourceType};
    arp::reflection::class_of<UiThemeResource>()->set_name(kUiThemeResourceType);
    registered = true;
}

} // namespace

void UiThemeResource::appendContentFingerprint(core::StableHash64& hasher) const noexcept
{
    detail::UiContentFingerprint hash(hasher);
    hash.resource(*this, kUiThemeResourceContract);
    hash.number(data != nullptr);
    if (!data)
        return;
    data->theme.appendContentFingerprint(hasher);
    hash.number(data->fonts.size());
    for (const auto& font : data->fonts)
        hash.font(font);
    hash.dictionary(data->styleColors, [&](const auto& color) {
        hash.color(color);
    });
    hash.dictionary(data->styleFonts, [&](const auto& font) {
        hash.text(font);
    });
    hash.text(data->atlasResourceId);
    hash.text(data->atlasMetadataAlias);
    hash.path(data->atlasSourcePath);
    hash.scalar(data->atlasWidth);
    hash.scalar(data->atlasHeight);
    hash.number(data->atlasSrgb);
}

arp::resource::ResourceLoadResult UiThemeResource::load(
    arp::resource::ResourceManager& resourceManager,
    const arp::resource::ResourceLoadContext& context)
{
    arp::resource::ResourceLoadResult result;
    const auto& desc = loadDesc;
    if (!arp::resource::isResourceUuid(desc.resourceId)) {
        result.diagnostics = resourceText("UI theme resource requires UUID resourceId.");
        return result;
    }
    if (!validResourceStatus(desc.status)) {
        result.diagnostics = resourceText("invalid UI theme resource status");
        return result;
    }

    arp::core::pmr::Vector<arp::resource::ResourceFileReadIntent> intents;
    if (!collectFileReadIntents(resourceManager, intents, result.diagnostics))
        return result;
    auto source = arp::resource::readResourceText(
        intents.front().path, context, desc.maxThemeBytes, &desc.origin);
    if (!source.success) {
        result.diagnostics = std::move(source.diagnostics);
        return result;
    }
    YamlNode themeRoot;
    if (!parseYamlText(source.text, "UI theme", themeRoot, result.diagnostics)) {
        return result;
    }

    data = arp::core::makeShared<UiThemeResourceData>();
    std::filesystem::path atlasMetadataPath;
    arp::core::pmr::String expectedAtlasResourceId(&arp::core::defaultCpuMemoryResource());
    if (!parseThemeYaml(desc,
            themeRoot,
            *data,
            atlasMetadataPath,
            expectedAtlasResourceId,
            result.diagnostics)) {
        return result;
    }

    if (desc.atlasMetadataAlias.empty()) {
        result.diagnostics = resourceText("UI theme requires explicit atlasMetadataAlias.");
        return result;
    }
    const auto atlasHandle =
        resourceManager.findByAlias<UiAtlasMetadataResource>(desc.atlasMetadataAlias);
    if (!atlasHandle.ready() || atlasHandle.get() == nullptr || !atlasHandle.get()->data) {
        result.diagnostics = atlasHandle.diagnostics().empty()
            ? resourceText("UI theme atlas metadata resource is not ready.")
            : atlasHandle.diagnostics();
        return result;
    }
    const auto& atlas = *atlasHandle.get()->data;
    const auto& atlasDesc = atlasHandle.get()->loadDesc;
    if (atlasMetadataPath != atlasDesc.atlasMetadataPath
        || desc.atlasMetadataOrigin.pathScope != atlasDesc.origin.pathScope
        || !(desc.atlasMetadataOrigin.mount == atlasDesc.origin.mount)) {
        result.diagnostics = "UI-THEME-ATLAS-LOCATION-MISMATCH";
        return result;
    }
    if (atlas.resourceId != expectedAtlasResourceId) {
        result.diagnostics =
            resourceText("UI theme atlas resourceId does not match admitted atlas metadata.");
        return result;
    }
    data->atlasResourceId = atlas.resourceId;
    data->atlasMetadataAlias = desc.atlasMetadataAlias;
    data->atlasSourcePath = atlas.sourcePath;
    data->atlasWidth = atlas.width;
    data->atlasHeight = atlas.height;
    data->atlasSrgb = atlas.srgb;

    addDependency(arp::resource::ResourceDependency{
        atlasHandle.id(),
        resourceText(contracts::kUsageAtlasMetadata.data()),
    });
    return resourceManager.admitResourceMetadata(*this, context.policy);
}

bool UiThemeResource::collectFileReadIntents(arp::resource::ResourceManager&,
    arp::core::pmr::Vector<arp::resource::ResourceFileReadIntent>& intents,
    arp::core::pmr::String& diagnostics) const
{
    if (loadDesc.themePath.empty() || loadDesc.atlasMetadataPath.empty()) {
        diagnostics = resourceText("UI theme resource requires theme and atlas metadata paths.");
        return false;
    }
    if (!arp::resource::appendResourceReadIntent(pathToText(loadDesc.themePath),
            loadDesc.maxThemeBytes,
            intents,
            diagnostics,
            loadDesc.origin))
        return false;
    intents.back().role = resourceText("ui.theme.yaml");
    return true;
}

UiThemeResourceLoadResult loadUiThemeResource(
    arp::resource::ResourceManager& resourceManager, const UiThemeResourceLoadDesc& desc)
{
    UiThemeResourceLoadResult result;
    result.resource =
        resourceManager.load<UiThemeResource>(arp::resource::ResourceLoadContext{}, desc);
    if (!result.resource.success) {
        result.diagnostics = result.resource.diagnostics;
        return result;
    }
    result.success = true;
    return result;
}

} // namespace arp::ui
