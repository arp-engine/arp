#include "ui/ui_atlas_metadata_resource.h"

#include "reflection/reflection.h"
#include "resource/resource_source_io.h"
#include "ui/detail/ui_resource_fingerprint.h"
#include "ui/detail/ui_resource_yaml.h"

#include <utility>

namespace arp::ui {
namespace {
using namespace detail::resource_yaml;

bool parseAtlasYaml(const YamlNode& root,
    const arp::core::pmr::String& expectedAtlasResourceId,
    UiAtlasMetadataResourceData& out,
    arp::core::pmr::String& diagnostics)
{
    if (!requireRootContract(
            root, "ui.atlas", kUiAtlasResourceContract, "UI atlas metadata", diagnostics)) {
        return false;
    }
    const auto* status = findMappingValue(root, "status");
    if (status == nullptr || !status->is_string() || !validResourceStatus(yamlString(*status))) {
        diagnostics = resourceText(
            "UI atlas metadata requires Contract Complete or Prototype Complete status.");
        return false;
    }
    const auto* atlasId = findMappingValue(root, "atlasId");
    const auto* resourceId = findMappingValue(root, "resourceId");
    const auto* baseImageAtlas = findMappingValue(root, "baseImageAtlas");
    if (atlasId == nullptr || !atlasId->is_string() || resourceId == nullptr
        || !resourceId->is_string() || baseImageAtlas == nullptr || !baseImageAtlas->is_mapping()) {
        diagnostics =
            resourceText("UI atlas metadata requires atlasId, resourceId, and baseImageAtlas.");
        return false;
    }
    const auto atlasResourceId = yamlString(*resourceId);
    if (!expectedAtlasResourceId.empty() && atlasResourceId != expectedAtlasResourceId) {
        diagnostics =
            resourceText("UI atlas metadata resourceId does not match expected atlas reference.");
        return false;
    }
    const auto* sourcePath = findMappingValue(*baseImageAtlas, "sourcePath");
    const auto* width = findMappingValue(*baseImageAtlas, "width");
    const auto* height = findMappingValue(*baseImageAtlas, "height");
    const auto* colorSpace = findMappingValue(*baseImageAtlas, "colorSpace");
    if (sourcePath == nullptr || !sourcePath->is_string() || width == nullptr || height == nullptr
        || colorSpace == nullptr || !colorSpace->is_string() || !yamlNumber(*width, out.width)
        || !yamlNumber(*height, out.height) || out.width <= 0.0f || out.height <= 0.0f) {
        diagnostics =
            resourceText("UI atlas metadata requires sourcePath, colorSpace, width, and height.");
        return false;
    }
    const auto colorSpaceValue = yamlString(*colorSpace);
    if (colorSpaceValue != "srgb" && colorSpaceValue != "linear") {
        diagnostics = resourceText("UI atlas metadata colorSpace must be srgb or linear.");
        return false;
    }
    out.atlasId = yamlString(*atlasId);
    out.resourceId = atlasResourceId;
    out.sourcePath = std::filesystem::u8path(yamlString(*sourcePath));
    out.srgb = colorSpaceValue == "srgb";

    const auto* fontFaces = findMappingValue(root, "fontFaces");
    if (fontFaces == nullptr || !fontFaces->is_sequence()
        || fontFaces->get_value_ref<const YamlNode::sequence_type&>().empty()) {
        diagnostics = resourceText("UI atlas metadata requires fontFaces.");
        return false;
    }
    for (const auto& faceNode : fontFaces->get_value_ref<const YamlNode::sequence_type&>()) {
        const auto* tokenId = findMappingValue(faceNode, "tokenId");
        const auto* family = findMappingValue(faceNode, "family");
        const auto* faceSourcePath = findMappingValue(faceNode, "sourcePath");
        const auto* weight = findMappingValue(faceNode, "weight");
        const auto* lineHeightPx = findMappingValue(faceNode, "lineHeightPx");
        const auto* fallbackChain = findMappingValue(faceNode, "fallbackChain");
        const auto* supportedScripts = findMappingValue(faceNode, "supportedScripts");
        const auto* charset = findMappingValue(faceNode, "charset");
        UiFontFaceDesc face;
        if (tokenId == nullptr || !tokenId->is_string() || family == nullptr || !family->is_string()
            || faceSourcePath == nullptr || !faceSourcePath->is_string() || weight == nullptr
            || lineHeightPx == nullptr || fallbackChain == nullptr || supportedScripts == nullptr
            || charset == nullptr || !charset->is_string() || !yamlUnsigned(*weight, face.weight)
            || !yamlUnsigned(*lineHeightPx, face.lineHeightPx)) {
            diagnostics = resourceText(
                "UI atlas metadata fontFaces entries require tokenId, family, sourcePath, fallbackChain, supportedScripts, charset, weight, and lineHeightPx.");
            return false;
        }
        face.tokenId = yamlString(*tokenId);
        face.family = yamlString(*family);
        face.sourcePath = std::filesystem::u8path(yamlString(*faceSourcePath));
        if (!yamlStringSequence(*fallbackChain, face.fallbackChain) || face.fallbackChain.empty()) {
            diagnostics = resourceText(
                "UI atlas metadata fontFaces fallbackChain must be a non-empty string sequence.");
            return false;
        }
        if (!yamlStringSequence(*supportedScripts, face.supportedScripts)
            || face.supportedScripts.empty()) {
            diagnostics = resourceText(
                "UI atlas metadata fontFaces supportedScripts must be a non-empty string sequence.");
            return false;
        }
        face.charset = yamlString(*charset);
        if (face.charset.empty()) {
            diagnostics = resourceText("UI atlas metadata fontFaces charset must be non-empty.");
            return false;
        }
        const auto* sizeRangePx = findMappingValue(faceNode, "sizeRangePx");
        if (sizeRangePx != nullptr && sizeRangePx->is_mapping()) {
            const auto* minSize = findMappingValue(*sizeRangePx, "min");
            if (minSize != nullptr) {
                if (!yamlUnsigned(*minSize, face.sizePx)) {
                    diagnostics = resourceText(
                        "UI atlas metadata fontFaces sizeRangePx.min must be positive.");
                    return false;
                }
            }
        }
        // Optional renderMode: "alpha" (default, full-coverage AlphaMask at
        // sizePx) or "sdf" (explicit scalable Signed Distance Field text).
        const auto* renderMode = findMappingValue(faceNode, "renderMode");
        if (renderMode != nullptr) {
            if (!renderMode->is_string()) {
                diagnostics =
                    resourceText("UI atlas metadata fontFaces renderMode must be a string.");
                return false;
            }
            face.renderMode = yamlString(*renderMode);
            if (face.renderMode != "alpha" && face.renderMode != "sdf") {
                diagnostics =
                    resourceText("UI atlas metadata fontFaces renderMode must be alpha or sdf.");
                return false;
            }
        }
        out.fontFaces.push_back(std::move(face));
    }

    const auto* glyphPolicy = findMappingValue(root, "glyphPolicy");
    const auto* pagePolicy = findMappingValue(root, "pagePolicy");
    if (glyphPolicy == nullptr || !glyphPolicy->is_mapping() || pagePolicy == nullptr
        || !pagePolicy->is_mapping()) {
        diagnostics = resourceText("UI atlas metadata requires glyphPolicy and pagePolicy.");
        return false;
    }
    const auto* glyphPolicyMode = findMappingValue(*glyphPolicy, "mode");
    const auto* pagePolicyMode = findMappingValue(*pagePolicy, "mode");
    if (glyphPolicyMode == nullptr || !glyphPolicyMode->is_string() || pagePolicyMode == nullptr
        || !pagePolicyMode->is_string()) {
        diagnostics = resourceText("UI atlas metadata glyphPolicy and pagePolicy require mode.");
        return false;
    }
    out.glyphPolicy = yamlString(*glyphPolicyMode);
    out.pagePolicy = yamlString(*pagePolicyMode);

    const auto* slices = findMappingValue(root, "slices");
    if (slices == nullptr || !slices->is_sequence()
        || slices->get_value_ref<const YamlNode::sequence_type&>().empty()) {
        diagnostics = resourceText("UI atlas metadata requires slices.");
        return false;
    }
    for (const auto& sliceNode : slices->get_value_ref<const YamlNode::sequence_type&>()) {
        const auto* sliceId = findMappingValue(sliceNode, "sliceId");
        const auto* rect = findMappingValue(sliceNode, "rect");
        UiAtlasSliceMetadata slice;
        if (sliceId == nullptr || !sliceId->is_string() || rect == nullptr || !rect->is_mapping()) {
            diagnostics = resourceText("UI atlas metadata slice requires sliceId and rect.");
            return false;
        }
        const auto* x = findMappingValue(*rect, "x");
        const auto* y = findMappingValue(*rect, "y");
        const auto* rectWidth = findMappingValue(*rect, "width");
        const auto* rectHeight = findMappingValue(*rect, "height");
        if (x == nullptr || y == nullptr || rectWidth == nullptr || rectHeight == nullptr
            || !yamlNumber(*x, slice.x) || !yamlNumber(*y, slice.y)
            || !yamlNumber(*rectWidth, slice.width) || !yamlNumber(*rectHeight, slice.height)
            || slice.width <= 0.0f || slice.height <= 0.0f) {
            diagnostics = resourceText(
                "UI atlas metadata slice rect requires finite positive width and height.");
            return false;
        }
        slice.sliceId = yamlString(*sliceId);
        out.slices.push_back(std::move(slice));
    }
    return true;
}

arp::core::pmr::String atlasPayloadYaml(const arp::core::pmr::String& resourceType,
    const UiAtlasMetadataResourceLoadDesc& desc,
    const UiAtlasMetadataResourceData& data)
{
    arp::core::pmr::String yaml(&arp::core::defaultCpuMemoryResource());
    yaml += "type: ";
    yaml += resourceType;
    yaml += "\nfields:\n";
    yaml += "  contractVersion: ";
    yaml += kUiAtlasResourceContract;
    yaml += "\n  atlasId: ";
    yaml += data.atlasId;
    yaml += "\n  atlasMetadataSource: ";
    yaml += pathToText(desc.atlasMetadataPath);
    yaml += "\n  atlasResourceId: ";
    yaml += data.resourceId;
    yaml += "\n  sourcePath: ";
    yaml += pathToText(data.sourcePath);
    yaml += "\n  width: ";
    appendUnsigned(yaml, static_cast<std::uint64_t>(data.width));
    yaml += "\n  height: ";
    appendUnsigned(yaml, static_cast<std::uint64_t>(data.height));
    yaml += "\n  sliceCount: ";
    appendUnsigned(yaml, data.slices.size());
    yaml += "\n  fontFaceCount: ";
    appendUnsigned(yaml, data.fontFaces.size());
    yaml += "\n  glyphPolicy: ";
    yaml += data.glyphPolicy;
    yaml += "\n  pagePolicy: ";
    yaml += data.pagePolicy;
    yaml += "\n";
    return yaml;
}

arp::core::pmr::String atlasEnvelopeYaml(const UiAtlasMetadataResourceLoadDesc& desc,
    const arp::core::pmr::String& resourceType,
    const arp::core::pmr::String& payloadYaml,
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
    yaml += "displayName: UI Atlas Metadata Resource\n";
    yaml += "status: ";
    yaml += desc.status;
    yaml += "\ncontentHash: ";
    appendUnsigned(yaml, contentHash);
    yaml += "\ndependencies: []\n";
    yaml += "payload:\n";
    appendIndentedBlock(yaml, payloadYaml, "  ");
    return yaml;
}

void registerUiAtlasMetadataResourceReflection()
{
    static bool registered = false;
    if (registered) {
        return;
    }
    (void)arp::reflection::registration::class_<UiAtlasMetadataResource>{
        kUiAtlasMetadataResourceType,
    };
    arp::reflection::class_of<UiAtlasMetadataResource>()->set_name(kUiAtlasMetadataResourceType);
    registered = true;
}

} // namespace

void UiAtlasMetadataResource::appendContentFingerprint(core::StableHash64& hasher) const noexcept
{
    detail::UiResourceFingerprint hash(hasher);
    hash.resource(*this, kUiAtlasResourceContract);
    hash.number(data != nullptr);
    if (!data)
        return;
    hash.text(data->atlasId);
    hash.text(data->resourceId);
    hash.path(data->sourcePath);
    hash.scalar(data->width);
    hash.scalar(data->height);
    hash.number(data->srgb);
    hash.text(data->glyphPolicy);
    hash.text(data->pagePolicy);
    hash.number(data->slices.size());
    for (const auto& slice : data->slices) {
        hash.text(slice.sliceId);
        hash.scalar(slice.x);
        hash.scalar(slice.y);
        hash.scalar(slice.width);
        hash.scalar(slice.height);
    }
    hash.number(data->fontFaces.size());
    for (const auto& font : data->fontFaces)
        hash.font(font);
}

arp::resource::ResourceLoadResult UiAtlasMetadataResource::load(
    arp::resource::ResourceManager& resourceManager,
    const arp::resource::ResourceLoadContext& context)
{
    arp::resource::ResourceLoadResult result;
    const auto& desc = loadDesc;
    if (!arp::resource::isResourceUuid(desc.resourceId)) {
        result.diagnostics = resourceText("UI atlas metadata resource requires UUID resourceId.");
        return result;
    }
    if (!validResourceStatus(desc.status)) {
        result.diagnostics = resourceText("invalid UI atlas metadata resource status");
        return result;
    }

    arp::core::pmr::Vector<arp::resource::ResourceFileReadIntent> intents;
    if (!collectFileReadIntents(resourceManager, intents, result.diagnostics))
        return result;
    auto source = arp::resource::readResourceText(
        intents.front().path, context, desc.maxMetadataBytes, &desc.origin);
    if (!source.success) {
        result.diagnostics = std::move(source.diagnostics);
        return result;
    }
    YamlNode atlasRoot;
    if (!parseYamlText(source.text, "UI atlas metadata", atlasRoot, result.diagnostics)) {
        return result;
    }

    data = arp::core::makeShared<UiAtlasMetadataResourceData>();
    if (!parseAtlasYaml(atlasRoot, desc.expectedAtlasResourceId, *data, result.diagnostics)) {
        return result;
    }

    return resourceManager.admitResourceMetadata(*this, context.policy);
}

bool UiAtlasMetadataResource::collectFileReadIntents(arp::resource::ResourceManager&,
    arp::core::pmr::Vector<arp::resource::ResourceFileReadIntent>& intents,
    arp::core::pmr::String& diagnostics) const
{
    if (!arp::resource::appendResourceReadIntent(pathToText(loadDesc.atlasMetadataPath),
            loadDesc.maxMetadataBytes,
            intents,
            diagnostics,
            loadDesc.origin))
        return false;
    intents.back().role = resourceText("ui.atlas.metadata.yaml");
    return true;
}

UiAtlasMetadataResourceLoadResult loadUiAtlasMetadataResource(
    arp::resource::ResourceManager& resourceManager, const UiAtlasMetadataResourceLoadDesc& desc)
{
    UiAtlasMetadataResourceLoadResult result;
    result.resource =
        resourceManager.load<UiAtlasMetadataResource>(arp::resource::ResourceLoadContext{}, desc);
    if (!result.resource.success) {
        result.diagnostics = result.resource.diagnostics;
        return result;
    }
    result.success = true;
    return result;
}

} // namespace arp::ui
