#include "3d/camera_parameters.h"
#include "core/io/filesystem_path.h"
#include "resource/gltf_material_resources.h"
#include "resource/mesh_asset_resources.h"
#include "scene/scene.h"

#include <cstdio>
#include <string_view>

int wmain(int argc, wchar_t** argv)
{
    const bool scene = argc == 2 && std::wstring_view(argv[1]) == L"--scene";
    if (argc != 1 && !scene)
        return 2;
    using namespace arp;
    resource::MeshGlbSourceDesc source;
    source.path = core::FilePath::utf8(
        std::filesystem::absolute(argv[0]).parent_path() / "assets" / "plant.glb");
    source.limits = {.maxSourceBytes = 16u * 1024 * 1024,
        .maxVertices = 200000,
        .maxIndices = 600000,
        .maxPrimitives = 128,
        .strictGeometryOnly = !scene,
        .maxJsonDepth = 64,
        .maxJsonValues = 100000};
    source.maxImportBytes = 128u * 1024 * 1024;
    constexpr auto meshId = "dd543b6c-a07c-4ade-a271-8a4f1750f53f";
    resource::ResourceManager resources;
    resource::ResourceLoadContext context;
    context.maxDecodedBytes = source.maxImportBytes;
    const assets::StaticMeshSceneSourceImportLimits limits{source.limits,
        source.maxImportBytes,
        64u * 1024 * 1024,
        4096,
        64,
        assets::StaticMeshVertexColorPolicy::RejectColor0};
    auto mesh = scene ? core::makeUnique<resource::MeshAssetResource>(meshId, source.path, limits)
                      : core::makeUnique<resource::MeshAssetResource>(meshId, source);
    mesh->setRetainSourceIdentity(!scene);
    const auto load = resources.loadResource(std::move(mesh), context);
    const auto model = resources.find<resource::MeshAssetResource>(meshId);
    if (!load.success || !model.ready() || !model.get()->mesh()) {
        std::fprintf(stderr, "ARP-GAME-MESH %s\n", load.diagnostics.c_str());
        return 1;
    }
    if (scene) {
        const auto generation = resources.generationOf(meshId);
        const auto batch = resource::admitGlbTextures(
            resources, *model.get(), generation, context.maxDecodedBytes);
        if (!batch.success) {
            std::fprintf(stderr,
                "%s %s\n",
                resource::gltfTextureAdmissionDiagnosticCode(batch.diagnostic),
                batch.detail.c_str());
            return 1;
        }
        for (const auto& material : model.get()->materials()) {
            if (material.baseColorTexture == assets::invalidImportedTextureIndex)
                continue;
            const auto& id = model.get()->textureResourceIds()[material.baseColorTexture];
            const auto texture = resources.find<resource::TextureResource>(id);
            if (!texture.ready() || texture.get()->sourceGeneration != generation
                || !texture.get()->decodedSrgb || texture.get()->decodedRgba8.empty()) {
                std::fputs("ARP-GAME-BASE-COLOR\n", stderr);
                return 1;
            }
            std::printf("ARP-GAME-BASE-COLOR id=%s srgb=1 rgbaBytes=%zu\n",
                id.c_str(),
                texture.get()->decodedRgba8.size());
        }
    }
    arp::scene::Scene world("MyGame");
    auto& cameraObject = world.createObject("Camera");
    arp::core::Camera camera;
    camera.setPerspective(60, 16.f / 9, 0.1f, 100.f);
    camera.position = {0, 2, 5};
    arp::scene::Transform pose;
    pose.translation = camera.position;
    if (!world.setWorldTransform(cameraObject.id(), pose).ok()
        || !world.update({1.f / 60, 1, 16, 32}).ok()
        || cameraObject.world_transform().translation.z != camera.position.z)
        return 1;
    std::printf("ARP-GAME-READY scene3d z=5 vertices=%zu materials=%zu textures=%zu images=%zu\n",
        model.get()->mesh()->vertices.size(),
        model.get()->materials().size(),
        model.get()->textures().size(),
        model.get()->images().size());
    return 0;
}
