#include "resource/gltf_material_resources.h"

#include "assets/image_decoder.h"
#include "core/io/filesystem_path.h"

#include <cmath>
#include <utility>

namespace arp::resource {

namespace {

using Diagnostic = GltfMaterialMappingDiagnostic;

bool unsupportedExtensionSemantics(const assets::ImportedMaterialAsset& material)
{
    return material.hasUnsupportedMaterialExtensions
        || material.clearcoatTexture != assets::invalidImportedTextureIndex
        || material.clearcoatRoughnessTexture != assets::invalidImportedTextureIndex
        || material.clearcoatNormalTexture != assets::invalidImportedTextureIndex
        || material.specularTexture != assets::invalidImportedTextureIndex
        || material.specularColorTexture != assets::invalidImportedTextureIndex
        || material.sheenColorTexture != assets::invalidImportedTextureIndex
        || material.sheenRoughnessTexture != assets::invalidImportedTextureIndex
        || material.transmissionTexture != assets::invalidImportedTextureIndex
        || material.thicknessTexture != assets::invalidImportedTextureIndex
        || material.iridescenceTexture != assets::invalidImportedTextureIndex
        || material.iridescenceThicknessTexture != assets::invalidImportedTextureIndex
        || material.occlusionStrength != 1.0f || material.clearcoatFactor != 0.0f
        || material.clearcoatRoughnessFactor != 0.0f || material.specularFactor != 1.0f
        || material.specularColorFactor[0] != 1.0f || material.specularColorFactor[1] != 1.0f
        || material.specularColorFactor[2] != 1.0f || material.sheenColorFactor[0] != 0.0f
        || material.sheenColorFactor[1] != 0.0f || material.sheenColorFactor[2] != 0.0f
        || material.sheenRoughnessFactor != 0.0f || material.transmissionFactor != 0.0f
        || material.thicknessFactor != 0.0f || material.attenuationColor[0] != 1.0f
        || material.attenuationColor[1] != 1.0f || material.attenuationColor[2] != 1.0f
        || material.attenuationDistance != 0.0f || material.ior != 1.5f
        || material.iridescenceFactor != 0.0f || material.iridescenceIor != 1.3f
        || material.authoredLeafSurface || material.leafTranslucency != 0.0f
        || material.leafDielectricF0 != 0.04f || material.leafTranslucentSaturation != 1.0f;
}

bool mapTextureReference(const std::uint32_t textureIndex,
    const std::uint32_t coordinateSet,
    const core::pmr::Vector<assets::ImportedTextureAsset>& textures,
    const core::pmr::Vector<core::pmr::String>& textureResourceIds,
    std::string_view& out,
    Diagnostic& diagnostic)
{
    if (textureIndex == assets::invalidImportedTextureIndex) {
        if (coordinateSet != 0u) {
            diagnostic = Diagnostic::UnsupportedTextureCoordinateSet;
            return false;
        }
        return true;
    }
    if (textureIndex >= textures.size()) {
        diagnostic = Diagnostic::InvalidTextureReference;
        return false;
    }
    if (coordinateSet != 0u) {
        diagnostic = Diagnostic::UnsupportedTextureCoordinateSet;
        return false;
    }
    if (textures[textureIndex].sampler != assets::invalidImportedTextureIndex) {
        diagnostic = Diagnostic::UnsupportedTextureSampler;
        return false;
    }
    const auto& resourceId = textureResourceIds[textureIndex];
    if (resourceId.empty()) {
        diagnostic = Diagnostic::InvalidTextureResourceId;
        return false;
    }
    const std::string_view id(resourceId.data(), resourceId.size());
    if (!isResourceUuid(id)) {
        diagnostic = Diagnostic::InvalidTextureResourceId;
        return false;
    }
    out = id;
    return true;
}

void assignString(core::pmr::String& destination, const std::string_view source)
{
    destination.assign(source.begin(), source.end());
}

} // namespace

GltfMaterialMappingResult mapGltfPbrMaterial(const assets::ImportedMaterialAsset& imported,
    const core::pmr::Vector<assets::ImportedTextureAsset>& textures,
    const core::pmr::Vector<core::pmr::String>& textureResourceIds,
    const std::string_view sourceResourceId,
    const std::string_view shaderPackageId,
    const ShaderPackageResource& shader)
{
    GltfMaterialMappingResult result;
    if (sourceResourceId.empty() || shaderPackageId.empty() || !isResourceUuid(sourceResourceId)
        || !isResourceUuid(shaderPackageId)) {
        result.diagnostic = Diagnostic::MissingIdentity;
        return result;
    }
    if (shader.materialInterfaceContract != kPbrMetallicRoughnessContract
        || shader.materialInterfaceVersion != kPbrMetallicRoughnessContractVersion) {
        result.diagnostic = Diagnostic::InvalidShaderInterface;
        return result;
    }
    if (textureResourceIds.size() != textures.size()) {
        result.diagnostic = Diagnostic::TextureTableSizeMismatch;
        return result;
    }
    if (!imported.hasCompleteMaterialImportMetadata) {
        result.diagnostic = Diagnostic::MaterialMetadataIncomplete;
        return result;
    }
    if (unsupportedExtensionSemantics(imported)) {
        result.diagnostic = Diagnostic::UnsupportedMaterialSemantics;
        return result;
    }

    std::string_view mappedTextures[5]{};
    const std::uint32_t textureIndices[5] = {
        imported.baseColorTexture,
        imported.normalTexture,
        imported.metallicRoughnessTexture,
        imported.occlusionTexture,
        imported.emissiveTexture,
    };
    const std::uint32_t coordinateSets[5] = {
        imported.baseColorTextureCoordinateSet,
        imported.normalTextureCoordinateSet,
        imported.metallicRoughnessTextureCoordinateSet,
        imported.occlusionTextureCoordinateSet,
        imported.emissiveTextureCoordinateSet,
    };
    for (std::size_t index = 0; index < 5u; ++index) {
        if (!mapTextureReference(textureIndices[index],
                coordinateSets[index],
                textures,
                textureResourceIds,
                mappedTextures[index],
                result.diagnostic)) {
            return result;
        }
    }

    MaterialResource material;
    for (const auto id : mappedTextures)
        if (!id.empty())
            ++material.textureBindingCount;
    material.materialContractVersion = kPbrMetallicRoughnessContractVersion;
    material.surfaceModel = kPbrMetallicRoughnessContract;
    material.sourceResourceId.assign(sourceResourceId.begin(), sourceResourceId.end());
    material.shaderPackageId.assign(shaderPackageId.begin(), shaderPackageId.end());
    material.name.assign(imported.name.begin(), imported.name.end());
    material.baseColorR = imported.baseColorFactor[0];
    material.baseColorG = imported.baseColorFactor[1];
    material.baseColorB = imported.baseColorFactor[2];
    material.baseColorA = imported.baseColorFactor[3];
    material.emissiveR = imported.emissiveFactor[0];
    material.emissiveG = imported.emissiveFactor[1];
    material.emissiveB = imported.emissiveFactor[2];
    material.metallicFactor = imported.metallicFactor;
    material.roughnessFactor = imported.roughnessFactor;
    switch (imported.alphaMode) {
    case assets::ImportedAlphaMode::Opaque:
        material.alphaMode = "OPAQUE";
        break;
    case assets::ImportedAlphaMode::Mask:
        material.alphaMode = "MASK";
        break;
    case assets::ImportedAlphaMode::Blend:
        material.alphaMode = "BLEND";
        break;
    default:
        result.diagnostic = Diagnostic::UnsupportedMaterialSemantics;
        return result;
    }
    material.alphaCutoff = imported.alphaCutoff;
    material.doubleSided = imported.doubleSided;
    assignString(material.baseColorTextureId, mappedTextures[0]);
    assignString(material.normalTextureId, mappedTextures[1]);
    assignString(material.metallicRoughnessTextureId, mappedTextures[2]);
    assignString(material.occlusionTextureId, mappedTextures[3]);
    assignString(material.emissiveTextureId, mappedTextures[4]);

    const auto validation = validateMaterialContract(material, shader);
    if (!validation.valid()) {
        result.diagnostic =
            validation.diagnostic == MaterialContractDiagnostic::ShaderInterfaceMismatch
            ? Diagnostic::InvalidShaderInterface
            : Diagnostic::InvalidMaterialParameters;
        return result;
    }
    result.material = std::move(material);
    result.success = true;
    return result;
}

const char* gltfMaterialMappingDiagnosticCode(const Diagnostic diagnostic) noexcept
{
    switch (diagnostic) {
    case Diagnostic::None:
        return "ARP-EDITOR-GLTF-MATERIAL-OK";
    case Diagnostic::MissingIdentity:
        return "ARP-EDITOR-GLTF-MATERIAL-IDENTITY-MISSING";
    case Diagnostic::InvalidShaderInterface:
        return "ARP-EDITOR-GLTF-MATERIAL-SHADER-INTERFACE";
    case Diagnostic::TextureTableSizeMismatch:
        return "ARP-EDITOR-GLTF-MATERIAL-TEXTURE-TABLE-MISMATCH";
    case Diagnostic::InvalidTextureReference:
        return "ARP-EDITOR-GLTF-MATERIAL-TEXTURE-REFERENCE";
    case Diagnostic::InvalidTextureResourceId:
        return "ARP-EDITOR-GLTF-MATERIAL-TEXTURE-ID";
    case Diagnostic::UnsupportedTextureSampler:
        return "ARP-EDITOR-GLTF-MATERIAL-SAMPLER-UNSUPPORTED";
    case Diagnostic::UnsupportedTextureCoordinateSet:
        return "ARP-EDITOR-GLTF-MATERIAL-TEXCOORD-UNSUPPORTED";
    case Diagnostic::MaterialMetadataIncomplete:
        return "ARP-EDITOR-GLTF-MATERIAL-METADATA-INCOMPLETE";
    case Diagnostic::UnsupportedMaterialSemantics:
        return "ARP-EDITOR-GLTF-MATERIAL-SEMANTICS-UNSUPPORTED";
    case Diagnostic::InvalidMaterialParameters:
        return "ARP-EDITOR-GLTF-MATERIAL-PARAMETER-INVALID";
    }
    return "ARP-EDITOR-GLTF-MATERIAL-UNKNOWN";
}

namespace {

GltfTextureSourceResult reject(const GltfTextureSourceDiagnostic diagnostic, const char* detail)
{
    GltfTextureSourceResult result;
    result.diagnostic = diagnostic;
    result.detail = detail;
    return result;
}

bool supportedMime(const core::pmr::String& mime)
{
    return mime == "image/png" || mime == "image/jpeg" || mime == "image/webp"
        || mime == "image/vnd.adobe.photoshop";
}

enum class AlphaSource { DeclaredResource, EncodedImage };

GltfTextureSourceResult decodeSource(TextureResource& textureResource,
    const std::size_t textureTableIndex,
    const core::pmr::Vector<assets::ImportedTextureAsset>& textureTable,
    const core::pmr::Vector<assets::ImportedImageAsset>& imageTable,
    const core::pmr::Vector<core::pmr::String>& textureResourceIds,
    const std::size_t maxDecodedBytes,
    AlphaSource alphaSource)
{
    const auto& stableId = textureResource.reference().id;
    if (!isResourceUuid(stableId)) {
        return reject(GltfTextureSourceDiagnostic::MissingStableIdentity,
            "TextureResource must have a stable UUID before image binding");
    }
    if (textureTable.size() != textureResourceIds.size()) {
        return reject(GltfTextureSourceDiagnostic::TextureTableSizeMismatch,
            "glTF texture table and stable TextureResource ID table differ in size");
    }
    if (textureTableIndex >= textureTable.size()) {
        return reject(GltfTextureSourceDiagnostic::TextureIndexOutOfRange,
            "glTF texture-table index is out of range");
    }
    if (textureResourceIds[textureTableIndex] != stableId) {
        return reject(GltfTextureSourceDiagnostic::InvalidTextureBinding,
            "glTF texture-table entry does not identify this TextureResource");
    }
    const auto imageIndex = textureTable[textureTableIndex].sourceImage;
    if (imageIndex == assets::invalidImportedImageIndex || imageIndex >= imageTable.size()) {
        return reject(GltfTextureSourceDiagnostic::InvalidImageBinding,
            "glTF texture source image is missing or out of range");
    }
    if (maxDecodedBytes == 0u) {
        return reject(GltfTextureSourceDiagnostic::DecodedByteBudgetMissing,
            "a non-zero decoded image byte budget is required");
    }
    if (textureResource.usage != "color" && textureResource.usage != "normal"
        && textureResource.usage != "data") {
        return reject(GltfTextureSourceDiagnostic::UnsupportedUsage,
            "TextureResource usage must be color, normal, or data");
    }
    const bool expectedSrgb = textureResource.usage == "color";
    if (textureResource.srgb != expectedSrgb) {
        return reject(GltfTextureSourceDiagnostic::ColorSpaceMismatch,
            "TextureResource usage and sRGB metadata are inconsistent");
    }

    const auto& image = imageTable[imageIndex];
    if (image.mimeType.empty()) {
        return reject(GltfTextureSourceDiagnostic::MissingMimeType,
            "embedded image MIME type is required for deterministic decode");
    }
    if (!supportedMime(image.mimeType)) {
        return reject(GltfTextureSourceDiagnostic::UnsupportedMimeType,
            "embedded image MIME type is not supported by the shared decoder");
    }
    if (image.alphaIsTransparency
        && (!std::isfinite(image.alphaTransparencyReference)
            || image.alphaTransparencyReference < 0.0f
            || image.alphaTransparencyReference > 1.0f)) {
        return reject(GltfTextureSourceDiagnostic::InvalidAlphaMetadata,
            "alpha transparency reference must be in the interval [0,1]");
    }

    auto decoded = assets::decodeImageToRgba8(
        core::ArrayView<const std::uint8_t>(image.encodedBytes.data(), image.encodedBytes.size()),
        image.mimeType,
        textureResource.srgb,
        maxDecodedBytes);
    if (!decoded.success) {
        return reject(GltfTextureSourceDiagnostic::ImageDecodeFailed, decoded.diagnostics.c_str());
    }
    if (image.alphaIsTransparency && !decoded.image.alpha) {
        return reject(GltfTextureSourceDiagnostic::InvalidAlphaMetadata,
            "image declares alpha transparency but the encoded image has no alpha channel");
    }
    if (alphaSource == AlphaSource::DeclaredResource
        && textureResource.alpha != decoded.image.alpha) {
        return reject(GltfTextureSourceDiagnostic::AlphaMetadataMismatch,
            "TextureResource alpha metadata does not match decoded source channels");
    }

    textureResource.alpha = decoded.image.alpha;
    textureResource.decodedWidth = decoded.image.width;
    textureResource.decodedHeight = decoded.image.height;
    textureResource.decodedHasAlpha = decoded.image.alpha;
    textureResource.decodedSrgb = decoded.image.srgb;
    textureResource.decodedRgba8 = std::move(decoded.image.rgba8);
    GltfTextureSourceResult result;
    result.success = true;
    return result;
}

} // namespace

GltfTextureSourceResult decodeGltfTextureSource(TextureResource& texture,
    std::size_t index,
    const core::pmr::Vector<assets::ImportedTextureAsset>& textures,
    const core::pmr::Vector<assets::ImportedImageAsset>& images,
    const core::pmr::Vector<core::pmr::String>& ids,
    std::size_t maxDecodedBytes)
{
    return decodeSource(
        texture, index, textures, images, ids, maxDecodedBytes, AlphaSource::DeclaredResource);
}

const char* gltfTextureSourceDiagnosticCode(const GltfTextureSourceDiagnostic diagnostic) noexcept
{
    switch (diagnostic) {
    case GltfTextureSourceDiagnostic::None:
        return "ARP-EDITOR-VIEWPORT-TEXTURE-SOURCE-OK";
    case GltfTextureSourceDiagnostic::MissingStableIdentity:
        return "ARP-EDITOR-VIEWPORT-TEXTURE-ID-MISSING";
    case GltfTextureSourceDiagnostic::TextureTableSizeMismatch:
        return "ARP-EDITOR-VIEWPORT-TEXTURE-TABLE-MISMATCH";
    case GltfTextureSourceDiagnostic::TextureIndexOutOfRange:
        return "ARP-EDITOR-VIEWPORT-TEXTURE-INDEX-INVALID";
    case GltfTextureSourceDiagnostic::InvalidTextureBinding:
        return "ARP-EDITOR-VIEWPORT-TEXTURE-BINDING-MISMATCH";
    case GltfTextureSourceDiagnostic::InvalidImageBinding:
        return "ARP-EDITOR-VIEWPORT-IMAGE-BINDING-INVALID";
    case GltfTextureSourceDiagnostic::MissingMimeType:
        return "ARP-EDITOR-VIEWPORT-IMAGE-MIME-MISSING";
    case GltfTextureSourceDiagnostic::UnsupportedMimeType:
        return "ARP-EDITOR-VIEWPORT-IMAGE-MIME-UNSUPPORTED";
    case GltfTextureSourceDiagnostic::UnsupportedUsage:
        return "ARP-EDITOR-VIEWPORT-TEXTURE-USAGE-UNSUPPORTED";
    case GltfTextureSourceDiagnostic::ColorSpaceMismatch:
        return "ARP-EDITOR-VIEWPORT-TEXTURE-COLORSPACE-MISMATCH";
    case GltfTextureSourceDiagnostic::AlphaMetadataMismatch:
        return "ARP-EDITOR-VIEWPORT-TEXTURE-ALPHA-MISMATCH";
    case GltfTextureSourceDiagnostic::InvalidAlphaMetadata:
        return "ARP-EDITOR-VIEWPORT-TEXTURE-ALPHA-METADATA-INVALID";
    case GltfTextureSourceDiagnostic::DecodedByteBudgetMissing:
        return "ARP-EDITOR-VIEWPORT-IMAGE-BUDGET-MISSING";
    case GltfTextureSourceDiagnostic::ImageDecodeFailed:
        return "ARP-EDITOR-VIEWPORT-IMAGE-DECODE-FAILED";
    }
    return "ARP-EDITOR-VIEWPORT-TEXTURE-SOURCE-UNKNOWN";
}

namespace {
using D = GltfTextureAdmissionDiagnostic;
constexpr std::uint8_t unused = 0u, srgb = 1u, linear = 2u;

GltfTextureAdmissionResult reject(D d, const char* text)
{
    GltfTextureAdmissionResult r;
    r.diagnostic = d;
    r.detail = text;
    return r;
}

bool mark(std::uint32_t index,
    std::uint8_t space,
    std::size_t count,
    core::pmr::Vector<std::uint8_t>& uses,
    D& error)
{
    if (index == assets::invalidImportedTextureIndex)
        return true;
    if (index >= count) {
        error = D::InvalidTextureReference;
        return false;
    }
    if (uses[index] && uses[index] != space) {
        error = D::ConflictingColorSpace;
        return false;
    }
    uses[index] = space;
    return true;
}

bool same(const TextureResource& a, const TextureResource& b)
{
    return a.sourceResourceId == b.sourceResourceId && a.sourceGeneration == b.sourceGeneration
        && a.sourcePath == b.sourcePath && a.usage == b.usage && a.srgb == b.srgb
        && a.alpha == b.alpha && a.decodedWidth == b.decodedWidth
        && a.decodedHeight == b.decodedHeight && a.decodedRgba8 == b.decodedRgba8;
}

GltfTextureAdmissionResult admitTextureTables(ResourceManager& resources,
    const ResourceBase& mesh,
    std::string_view path,
    const core::pmr::Vector<assets::ImportedMaterialAsset>& materials,
    const core::pmr::Vector<assets::ImportedTextureAsset>& textures,
    const core::pmr::Vector<assets::ImportedImageAsset>& images,
    const core::pmr::Vector<core::pmr::String>& ids,
    ResourceGeneration generation,
    std::size_t maxDecodedBytes)
{
    if (!generation || resources.generationOf(mesh.reference().id) != generation
        || resources.find<ResourceBase>(mesh.reference().id).get() != &mesh)
        return reject(D::SourceNotReady, "source mesh generation is not ready");
    if (ids.size() != textures.size())
        return reject(D::InvalidTextureIdentity, "texture ID table size mismatch");
    if (!maxDecodedBytes)
        return reject(D::DecodedByteBudgetExceeded, "decoded byte budget is required");
    core::pmr::Vector<std::uint8_t> uses(&core::defaultCpuMemoryResource());
    uses.resize(textures.size(), unused);
    for (const auto& m : materials) {
        if (!m.hasCompleteMaterialImportMetadata)
            return reject(
                D::MissingMaterialMetadata, "complete core material metadata is required");
        if (m.hasUnsupportedMaterialExtensions)
            return reject(
                D::UnsupportedMaterialSemantics, "material extension usage is unsupported");
        D error = D::None;
        if (!mark(m.baseColorTexture, srgb, uses.size(), uses, error)
            || !mark(m.emissiveTexture, srgb, uses.size(), uses, error)
            || !mark(m.normalTexture, linear, uses.size(), uses, error)
            || !mark(m.metallicRoughnessTexture, linear, uses.size(), uses, error)
            || !mark(m.occlusionTexture, linear, uses.size(), uses, error))
            return reject(error, "invalid texture reference or conflicting color space");
    }
    core::pmr::Vector<core::UniquePtr<ResourceBase>> batch(&core::defaultCpuMemoryResource());
    std::size_t bytes = 0u, reused = 0u;
    for (std::size_t i = 0u; i < uses.size(); ++i) {
        if (uses[i] == unused)
            continue;
        const auto& id = ids[i];
        if (!isResourceUuid(id))
            return reject(D::InvalidTextureIdentity, "texture stable UUID is invalid");
        const auto imageIndex = textures[i].sourceImage;
        if (imageIndex == assets::invalidImportedImageIndex || imageIndex >= images.size())
            return reject(D::InvalidImageBinding, "texture source image is invalid");

        auto texture = core::makeUnique<TextureResource>();
        ResourceReference ref;
        ref.id = id;
        ref.type = TextureResource::resourceTypeName();
        ref.status = "Contract Complete";
        ref.displayName = textures[i].name;
        texture->configureMetadata(std::move(ref));
        texture->name = textures[i].name;
        texture->sourceResourceId = mesh.reference().id;
        texture->sourcePath = path;
        texture->sourceGeneration = generation;
        texture->usage = uses[i] == srgb ? "color" : "data";
        texture->srgb = uses[i] == srgb;

        const auto remaining = maxDecodedBytes - bytes;
        if (!remaining)
            return reject(
                D::DecodedByteBudgetExceeded, "decoded texture batch exceeds byte budget");
        const auto decoded =
            decodeSource(*texture, i, textures, images, ids, remaining, AlphaSource::EncodedImage);
        if (!decoded.success)
            return reject(D::DecodeFailed, decoded.detail.c_str());
        if (texture->decodedRgba8.size() > remaining)
            return reject(
                D::DecodedByteBudgetExceeded, "decoded texture batch exceeds byte budget");
        bytes += texture->decodedRgba8.size();

        auto existing = resources.find<TextureResource>(id);
        if (existing.get()) {
            if (!same(*existing.get(), *texture))
                return reject(
                    D::ExistingResourceConflict, "existing texture has different source or pixels");
            ++reused;
        } else if (resources.stateOf(id) != ResourceState::Unloaded) {
            return reject(D::ExistingResourceConflict, "texture ID exists but is not reusable");
        } else {
            batch.emplace_back(std::move(texture));
        }
    }
    GltfTextureAdmissionResult result;
    result.reusedCount = reused;
    const auto loaded = resources.loadResourcesAtomically(std::move(batch));
    if (!loaded.success) {
        result.diagnostic = D::ResourceManagerAdmissionFailed;
        result.detail = loaded.diagnostics;
        return result;
    }
    result.admittedCount = loaded.loadedCount;
    result.success = true;
    return result;
}
} // namespace

GltfTextureAdmissionResult admitGlbTextures(ResourceManager& resources,
    const MeshAssetResource& mesh,
    ResourceGeneration generation,
    std::size_t maxDecodedBytes)
{
    return admitTextureTables(resources,
        mesh,
        core::FilePath::utf8(mesh.sourcePath()),
        mesh.materials(),
        mesh.textures(),
        mesh.images(),
        mesh.textureResourceIds(),
        generation,
        maxDecodedBytes);
}

GltfTextureAdmissionResult admitGlbTextures(ResourceManager& resources,
    const AnimatedMeshSourceResource& mesh,
    ResourceGeneration generation,
    std::size_t maxDecodedBytes)
{
    const auto* asset = mesh.asset();
    if (!asset)
        return reject(D::SourceNotReady, "source rig is not ready");
    return admitTextureTables(resources,
        mesh,
        mesh.sourcePath(),
        asset->materials,
        asset->textures,
        asset->images,
        mesh.textureResourceIds(),
        generation,
        maxDecodedBytes);
}

const char* gltfTextureAdmissionDiagnosticCode(D diagnostic) noexcept
{
    switch (diagnostic) {
    case D::None:
        return "ARP-EDITOR-VIEWPORT-TEXTURE-ADMISSION-OK";
    case D::SourceNotReady:
        return "ARP-EDITOR-VIEWPORT-TEXTURE-SOURCE-GENERATION-MISMATCH";
    case D::MissingMaterialMetadata:
        return "ARP-EDITOR-VIEWPORT-TEXTURE-MATERIAL-METADATA-INCOMPLETE";
    case D::UnsupportedMaterialSemantics:
        return "ARP-EDITOR-VIEWPORT-TEXTURE-MATERIAL-UNSUPPORTED";
    case D::InvalidTextureReference:
        return "ARP-EDITOR-VIEWPORT-TEXTURE-REFERENCE-INVALID";
    case D::ConflictingColorSpace:
        return "ARP-EDITOR-VIEWPORT-TEXTURE-COLORSPACE-CONFLICT";
    case D::InvalidTextureIdentity:
        return "ARP-EDITOR-VIEWPORT-TEXTURE-ID-INVALID";
    case D::InvalidImageBinding:
        return "ARP-EDITOR-VIEWPORT-TEXTURE-IMAGE-INVALID";
    case D::DecodeFailed:
        return "ARP-EDITOR-VIEWPORT-TEXTURE-DECODE-FAILED";
    case D::DecodedByteBudgetExceeded:
        return "ARP-EDITOR-VIEWPORT-TEXTURE-BUDGET-EXCEEDED";
    case D::ExistingResourceConflict:
        return "ARP-EDITOR-VIEWPORT-TEXTURE-EXISTING-CONFLICT";
    case D::ResourceManagerAdmissionFailed:
        return "ARP-EDITOR-VIEWPORT-TEXTURE-ADMISSION-FAILED";
    }
    return "ARP-EDITOR-VIEWPORT-TEXTURE-ADMISSION-UNKNOWN";
}

} // namespace arp::resource
