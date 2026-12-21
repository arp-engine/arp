#pragma once
#include "core/io/filesystem_path.h"
#include "renderer/pipeline/scene_pbr_producer.h"
#include "resource/gltf_material_resources.h"
#include "shader/generated_shader_artifact_set.h"

#include <array>
#include <cstdio>
#include <utility>

namespace project {
inline constexpr std::uint64_t imageBudget = 16u * 1024 * 1024;
inline constexpr auto shaderId = "25c3b948-fbf6-4838-8c86-6acb75b11c55";
using Materials =
    arp::core::pmr::Vector<arp::core::SharedPtr<const arp::resource::MaterialResource>>;

inline auto pbrSlots(const arp::assets::ImportedMaterialAsset& material)
{
    return std::array{std::pair{"baseColor", material.baseColorTexture},
        std::pair{"normal", material.normalTexture},
        std::pair{"metallicRoughness", material.metallicRoughnessTexture},
        std::pair{"occlusion", material.occlusionTexture},
        std::pair{"emissive", material.emissiveTexture}};
}

inline bool bindMaterials(
    arp::resource::ResourceManager& manager, const auto& mesh, Materials& materials)
{
    using namespace arp;
    using namespace resource;
    constexpr bool animated =
        std::is_same_v<std::remove_cvref_t<decltype(mesh)>, AnimatedMeshSourceResource>;
    const auto& imported = [&]() -> const auto& {
        if constexpr (animated)
            return mesh.asset()->materials;
        else
            return mesh.materials();
    }();
    const auto& textures = [&]() -> const auto& {
        if constexpr (animated)
            return mesh.asset()->textures;
        else
            return mesh.textures();
    }();
    if (imported.empty()) {
        std::fputs("ARP-PBR-MATERIAL-MISSING\n", stderr);
        return false;
    }
    const auto package = manager.find<ShaderPackageResource>(shaderId);
    if (!package.ready())
        return false;
    for (std::size_t index = 0; index < imported.size(); ++index) {
        const auto& source = imported[index];
        auto mapped = mapGltfPbrMaterial(source,
            textures,
            mesh.textureResourceIds(),
            mesh.reference().id,
            shaderId,
            *package.get());
        if (!mapped.success) {
            std::fprintf(stderr,
                "%s material=%zu\n",
                gltfMaterialMappingDiagnosticCode(mapped.diagnostic),
                index);
            return false;
        }
        renderer::ScenePbrMaterialConstants constants;
        if (const auto* error = renderer::ScenePbrGeometry::material(
                mapped.material, *package.get(), shaderId, constants)) {
            std::fprintf(stderr, "%s material=%zu", error, index);
            if (std::string_view(error) == "SCENE-PBR-TEXTURE-COUNT") {
                const char* prefix = " missing=";
                for (const auto& [name, texture] : pbrSlots(source)) {
                    if (texture == assets::invalidImportedTextureIndex) {
                        std::fprintf(stderr, "%s%s", prefix, name);
                        prefix = ",";
                    }
                }
            }
            std::fputc('\n', stderr);
            return false;
        }
        materials.emplace_back(core::makeShared<MaterialResource>(std::move(mapped.material)));
    }
    return true;
}

inline bool prepareMaterials(arp::resource::ResourceManager& manager,
    const auto& mesh,
    std::filesystem::path path,
    Materials& materials)
{
    using namespace arp;
    using namespace resource;
    constexpr bool animated =
        std::is_same_v<std::remove_cvref_t<decltype(mesh)>, AnimatedMeshSourceResource>;
    const shader::GeneratedShaderArtifactSetBudget budget{
        4 * 1024 * 1024, 16 * 1024 * 1024, 16 * 1024 * 1024, 64, 8};
    core::pmr::String diagnostic{&core::defaultCpuMemoryResource()};
    const auto artifacts =
        shader::GeneratedShaderArtifactSet::load(path.replace_extension(".artifact-set.yaml"),
            budget,
            core::makeShared<core::CpuMemoryQuota>(budget.maxCpuMetadataBytes),
            diagnostic);
    if (!artifacts) {
        std::fprintf(stderr, "ARP-PBR-SHADER %s\n", diagnostic.c_str());
        return false;
    }
    const auto file = [&](shader::ShaderArtifactRole role) {
        return core::FilePath::utf8(path.parent_path() / artifacts->filename(role).c_str());
    };
    auto shader = core::makeUnique<ShaderPackageResource>();
    shader->name = animated ? "scene_pbr_skinned" : "scene_pbr";
    shader->materialInterfaceContract = kPbrMetallicRoughnessContract;
    shader->materialInterfaceVersion = kPbrMetallicRoughnessContractVersion;
    shader->slangPath = file(shader::ShaderArtifactRole::Source);
    shader->spirvPath = file(shader::ShaderArtifactRole::Spirv);
    shader->mslPath = file(shader::ShaderArtifactRole::Metal);
    shader->reflectionPath = file(shader::ShaderArtifactRole::Reflection);
    shader->configureMetadata({shaderId, shader->resourceTypeName(), {}, "Contract Complete", {}},
        shader->dependencies());
    const auto loaded = manager.loadResource(std::move(shader));
    const auto package = manager.find<ShaderPackageResource>(shaderId);
    if (!loaded.success || !package.ready()) {
        std::fprintf(stderr, "ARP-PBR-SHADER %s\n", loaded.diagnostics.c_str());
        return false;
    }
    return bindMaterials(manager, mesh, materials);
}
} // namespace project
