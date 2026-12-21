#include "character_limits.h"
#include "core/encoding/json_document.h"
#include "core/io/file_io.h"
#include "scene_materials.h"

#include <charconv>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>

namespace {
using namespace arp;
using namespace resource;
constexpr std::size_t importBudget = 128u * 1024 * 1024;

int inspectScene(ResourceManager& manager,
    const auto& resource,
    ResourceGeneration generation,
    const assets::MeshAsset* data,
    const auto& imported,
    const auto& table,
    std::size_t images,
    const std::filesystem::path& shaderRoot,
    bool decode,
    bool pbr)
{
    constexpr bool animated =
        std::is_same_v<std::remove_cvref_t<decltype(resource)>, AnimatedMeshSourceResource>;
    const char* shaderName = animated ? "scene_pbr_skinned" : "scene_pbr";

    if (decode) {
        const auto textures = admitGlbTextures(
            manager, resource, generation, pbr ? project::imageBudget : importBudget);
        if (!textures.success) {
            std::fprintf(stderr,
                "%s %s\n",
                gltfTextureAdmissionDiagnosticCode(textures.diagnostic),
                textures.detail.c_str());
            return 1;
        }
    }
    project::Materials materials{&core::defaultCpuMemoryResource()};
    if (pbr && !project::prepareMaterials(manager, resource, shaderRoot / shaderName, materials))
        return 1;
    std::printf("{\"vertices\":%zu,\"indices\":%zu,\"sections\":%zu,\"materials\":[",
        data->vertices.size(),
        data->indices.size(),
        data->submeshes.size());
    bool first = true;
    for (const auto& material : imported) {
        std::printf("%s{\"metallic\":%.9g,\"roughness\":%.9g,\"baseColorTexture\":",
            first ? "" : ",",
            material.metallicFactor,
            material.roughnessFactor);
        if (material.baseColorTexture == assets::invalidImportedTextureIndex)
            std::printf("null");
        else
            std::printf("%u", material.baseColorTexture);
        if (pbr) {
            using Allocator = core::json::CoreJsonAllocator;
            using Buffer = rapidjson::GenericStringBuffer<rapidjson::UTF8<>, Allocator>;
            Buffer name(&core::json::jsonAllocator());
            rapidjson::Writer<Buffer, rapidjson::UTF8<>, rapidjson::UTF8<>, Allocator> writer(
                name, &core::json::jsonAllocator());
            writer.String(
                material.name.data(), static_cast<rapidjson::SizeType>(material.name.size()));
            const auto& base = material.baseColorFactor;
            const auto& glow = material.emissiveFactor;
            std::printf(",\"name\":%s,\"baseColorFactor\":[%.9g,%.9g,%.9g,%.9g],"
                        "\"emissiveFactor\":[%.9g,%.9g,%.9g]",
                name.GetString(),
                base[0],
                base[1],
                base[2],
                base[3],
                glow[0],
                glow[1],
                glow[2]);
            std::printf(",\"slots\":{");
            const char* separator = "";
            for (auto [name, index] : project::pbrSlots(material)) {
                std::printf("%s\"%s\":%u", separator, name, index);
                separator = ",";
            }
            std::printf("}");
        }
        std::printf("}");
        first = false;
    }
    std::printf("],\"textures\":[");
    for (std::size_t i = 0; i < table.size(); ++i) {
        std::printf("%s{\"resourceId\":\"%s\",\"sourceImage\":%u",
            i ? "," : "",
            resource.textureResourceIds()[i].c_str(),
            table[i].sourceImage);
        if (decode) {
            const auto texture = manager.find<TextureResource>(resource.textureResourceIds()[i]);
            if (const auto* value = texture.get()) {
                std::printf(",\"rgbaBytes\":%zu,\"width\":%u,\"height\":%u,\"srgb\":%s",
                    value->decodedRgba8.size(),
                    value->decodedWidth,
                    value->decodedHeight,
                    value->decodedSrgb ? "true" : "false");
            } else {
                std::printf(",\"unused\":true");
            }
        }
        std::printf("}");
    }
    std::printf("],\"images\":%zu", images);
    if (pbr) {
        std::printf(",\"materialContract\":\"%s\",\"sectionMaterials\":[", shaderName);
        for (std::size_t i = 0; i < data->submeshes.size(); ++i)
            std::printf("%s%u", i ? "," : "", data->submeshes[i].materialSlot);
        std::printf("]");
    }
    std::puts("}");
    return 0;
}

} // namespace

int wmain(int argc, wchar_t** argv)
{
    using namespace arp;
    using namespace resource;
    const bool pbr = argc == 3 && std::wstring_view(argv[1]) == L"--pbr";
    const bool decode = pbr || (argc == 3 && std::wstring_view(argv[1]) == L"--textures");
    const bool scene = decode || (argc == 3 && std::wstring_view(argv[1]) == L"--scene");
    const bool rig = argc == 4 && std::wstring_view(argv[1]) == L"--pbr-rig";
    if (argc != 2 && !scene && !rig)
        return 2;
    constexpr auto id = "dd543b6c-a07c-4ade-a271-8a4f1750f53f";
    ResourceManager manager;
    const auto shaderRoot = std::filesystem::absolute(argv[0]).parent_path() / "shaders";
    if (rig) {
        const auto index = core::FilePath::utf8(argv[2]);
        std::uint32_t selected = 0;
        const auto parsed = std::from_chars(index.data(), index.data() + index.size(), selected);
        if (parsed.ec != std::errc{} || parsed.ptr != index.data() + index.size()) {
            std::fputs("ARP-RIG-ARGS --pbr-rig sceneIndex model.glb\n", stderr);
            return 2;
        }
        const auto limits = project_assets::characterLimits(selected);
        ResourceLoadContext context;
        context.maxDecodedBytes = limits.maxDecodedBytes;
        const auto load = manager.load<AnimatedMeshSourceResource>(
            context, id, core::FilePath::utf8(std::filesystem::absolute(argv[3])), limits);
        const auto handle = manager.find<AnimatedMeshSourceResource>(id);
        if (!load.success || !handle.ready() || !handle.get()->asset()) {
            std::fprintf(stderr, "ARP-RIG-IMPORT %s\n", load.diagnostics.c_str());
            return 1;
        }
        const auto& asset = *handle.get()->asset();
        return inspectScene(manager,
            *handle.get(),
            handle.generation(),
            &asset.mesh,
            asset.materials,
            asset.textures,
            asset.images.size(),
            shaderRoot,
            true,
            true);
    }
    MeshGlbSourceDesc desc;
    desc.path = "model.glb";
    desc.limits = {16u * 1024 * 1024, 200000, 600000, 128, !scene, 64, 100000};
    desc.maxImportBytes = importBudget;
    auto input =
        core::readBinaryFile(std::filesystem::path(argv[argc - 1]), desc.limits.maxSourceBytes);
    ResourceSourceBuffer source;
    source.path = desc.path;
    source.pathScope = core::io::FilePathScope::HostFilesystem;
    source.bytes = std::move(input.bytes);
    ResourceSourceSet sources;
    if (!input.success || !sources.add(std::move(source))) {
        std::fputs("ARP-MESH-SOURCE\n", stderr);
        return 1;
    }
    ResourceLoadContext context;
    context.sources = &sources;
    context.requirePreloadedSources = true;
    context.maxDecodedBytes = desc.maxImportBytes;
    const assets::StaticMeshSceneSourceImportLimits limits{desc.limits,
        desc.maxImportBytes,
        64u * 1024 * 1024,
        4096,
        64,
        assets::StaticMeshVertexColorPolicy::RejectColor0};
    auto mesh = scene ? core::makeUnique<MeshAssetResource>(id, desc.path, limits)
                      : core::makeUnique<MeshAssetResource>(id, desc);
    mesh->setRetainSourceIdentity(!scene);
    const auto result = manager.loadResource(std::move(mesh), context);
    const auto handle = manager.find<MeshAssetResource>(id);
    if (!result.success || !handle.ready() || !handle.get()->mesh()) {
        std::fprintf(stderr, "ARP-MESH-REJECTED %s\n", result.diagnostics.c_str());
        return 1;
    }
    const auto* data = handle.get()->mesh();
    if (scene) {
        const auto& resource = *handle.get();
        return inspectScene(manager,
            resource,
            handle.generation(),
            data,
            resource.materials(),
            resource.textures(),
            resource.images().size(),
            shaderRoot,
            decode,
            pbr);
    }
    std::printf("{\"vertices\":%zu,\"indices\":%zu,\"identities\":%zu}\n",
        data->vertices.size(),
        data->indices.size(),
        handle.get()->sourceIdentities().size());
    return 0;
}
