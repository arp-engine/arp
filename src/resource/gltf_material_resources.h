#pragma once

#include "resource/mesh_asset_resources.h"
#include "resource/prefab_asset_resources.h"

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace arp::resource {

enum class GltfMaterialMappingDiagnostic : std::uint8_t {
    None,
    MissingIdentity,
    InvalidShaderInterface,
    TextureTableSizeMismatch,
    InvalidTextureReference,
    InvalidTextureResourceId,
    UnsupportedTextureSampler,
    UnsupportedTextureCoordinateSet,
    MaterialMetadataIncomplete,
    UnsupportedMaterialSemantics,
    InvalidMaterialParameters,
};

struct GltfMaterialMappingResult {
    bool success = false;
    GltfMaterialMappingDiagnostic diagnostic = GltfMaterialMappingDiagnostic::None;
    MaterialResource material;
};

// The resource ID vector is index-aligned with the imported glTF texture table.
ARP_API GltfMaterialMappingResult mapGltfPbrMaterial(const assets::ImportedMaterialAsset& imported,
    const core::pmr::Vector<assets::ImportedTextureAsset>& textures,
    const core::pmr::Vector<core::pmr::String>& textureResourceIds,
    std::string_view sourceResourceId,
    std::string_view shaderPackageId,
    const ShaderPackageResource& shader);

ARP_API const char* gltfMaterialMappingDiagnosticCode(
    GltfMaterialMappingDiagnostic diagnostic) noexcept;

enum class GltfTextureSourceDiagnostic {
    None,
    MissingStableIdentity,
    TextureTableSizeMismatch,
    TextureIndexOutOfRange,
    InvalidTextureBinding,
    InvalidImageBinding,
    MissingMimeType,
    UnsupportedMimeType,
    UnsupportedUsage,
    ColorSpaceMismatch,
    AlphaMetadataMismatch,
    InvalidAlphaMetadata,
    DecodedByteBudgetMissing,
    ImageDecodeFailed,
};

struct GltfTextureSourceResult {
    bool success = false;
    GltfTextureSourceDiagnostic diagnostic = GltfTextureSourceDiagnostic::None;
    core::pmr::String detail{&core::defaultCpuMemoryResource()};
};

// Resolve the authored table relations and attach bounded CPU pixels atomically.
ARP_API GltfTextureSourceResult decodeGltfTextureSource(TextureResource& textureResource,
    std::size_t textureTableIndex,
    const core::pmr::Vector<assets::ImportedTextureAsset>& textureTable,
    const core::pmr::Vector<assets::ImportedImageAsset>& imageTable,
    const core::pmr::Vector<core::pmr::String>& textureResourceIds,
    std::size_t maxDecodedBytes);

ARP_API const char* gltfTextureSourceDiagnosticCode(
    GltfTextureSourceDiagnostic diagnostic) noexcept;

enum class GltfTextureAdmissionDiagnostic : std::uint8_t {
    None,
    SourceNotReady,
    MissingMaterialMetadata,
    UnsupportedMaterialSemantics,
    InvalidTextureReference,
    ConflictingColorSpace,
    InvalidTextureIdentity,
    InvalidImageBinding,
    DecodeFailed,
    DecodedByteBudgetExceeded,
    ExistingResourceConflict,
    ResourceManagerAdmissionFailed
};

struct GltfTextureAdmissionResult {
    bool success = false;
    bool partiallyCommitted = false;
    std::size_t admittedCount = 0u;
    std::size_t reusedCount = 0u;
    GltfTextureAdmissionDiagnostic diagnostic = GltfTextureAdmissionDiagnostic::None;
    core::pmr::String detail{&core::defaultCpuMemoryResource()};
};

// Cold path only. The manager must own this exact ready mesh and generation.
// Budget covers all referenced RGBA8 textures (including reuse) before atomic publication.
ARP_API GltfTextureAdmissionResult admitGlbTextures(ResourceManager& resources,
    const MeshAssetResource& mesh,
    ResourceGeneration sourceGeneration,
    std::size_t maxDecodedBytes);
ARP_API GltfTextureAdmissionResult admitGlbTextures(ResourceManager& resources,
    const AnimatedMeshSourceResource& mesh,
    ResourceGeneration sourceGeneration,
    std::size_t maxDecodedBytes);
ARP_API const char* gltfTextureAdmissionDiagnosticCode(
    GltfTextureAdmissionDiagnostic diagnostic) noexcept;

} // namespace arp::resource
