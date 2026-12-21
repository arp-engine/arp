#include "3d/terrain/terrain_streamer.h"
#include "core/math.h"
#include "pbr_stage.h"
#include "resource/mesh_asset_resources.h"
#include "resource/terrain_asset_resource.h"

#include <charconv>
#include <limits>

namespace {
using namespace arp;
using namespace project;

bool number(const wchar_t* arg, float& output)
{
    const auto text = core::FilePath::utf8(arg);
    auto end = text.data() + text.size();
    auto result = std::from_chars(text.data(), end, output);
    return result.ec == std::errc{} && result.ptr == end && std::isfinite(output);
}

// One complete LOD0 tile, with a single explicit external material. No discarded layers.
int loadTile(resource::ResourceManager& resources,
    const std::filesystem::path& package,
    std::string_view id,
    std::uint32_t maxVertices,
    std::uint32_t maxIndices,
    assets::MeshAsset& tile)
{
    const auto loaded = resource::InternalAssetPackageReader().load(package, resources);
    if (!loaded.success)
        return fail("ARP-PBR-TERRAIN-PACKAGE", loaded.diagnostics.c_str());
    const auto handle = resources.find<resource::TerrainAssetResource>(id);
    if (!handle.ready())
        return fail("ARP-PBR-TERRAIN-ID");
    const auto& terrain = *handle.get();
    if (terrain.tileCountX() != 1 || terrain.tileCountZ() != 1 || terrain.hasSurfaceWeights()
        || terrain.hasVegetation())
        return fail("ARP-PBR-TERRAIN-PROFILE");
    const std::uint64_t edge = terrain.samplesPerEdge();
    if (edge < 2 || edge * edge > maxVertices || (edge - 1) * (edge - 1) > maxIndices / 6)
        return fail("ARP-PBR-TERRAIN-BUDGET");
    const auto surface = terrain.snapshotSurface();
    if (!surface)
        return fail("ARP-PBR-TERRAIN-SURFACE");
    terrain::TerrainStreamerDesc desc;
    desc.worldBounds = terrain.bounds();
    desc.chunkSize = terrain.tileWorldSize();
    desc.samplesPerChunk = terrain.samplesPerEdge();
    desc.baseHeight = 0;
    desc.heightSampler = [surface](float x, float z) {
        const auto query = surface->sample(x, z);
        return query.ready() ? query.sample.height : std::numeric_limits<float>::quiet_NaN();
    };
    terrain::TerrainStreamer builder;
    if (!builder.initialize(desc))
        return fail("ARP-PBR-TERRAIN-GRID");
    tile = builder.generateChunkMesh({0, 0}, 0, 0, 0);
    if (tile.vertices.size() != edge * edge || tile.indices.size() != 6 * (edge - 1) * (edge - 1))
        return fail("ARP-PBR-TERRAIN-GRID");
    return 0;
}

} // namespace

int wmain(int argc, wchar_t** argv)
try {
    using namespace arp;
    renderer::BasicForwardLighting sun{1, 1, 1, {0, 0, -1}, .75f, {1, 1, 1}, {.25f, .25f, .25f}};
    const auto root = std::filesystem::absolute(argv[0]).parent_path();
    auto modelPath = root / "assets" / "model.glb";
    std::optional<std::filesystem::path> terrainPackage;
    core::pmr::String terrainId{&core::defaultCpuMemoryResource()};
    core::pmr::String capturePath{&core::defaultCpuMemoryResource()};
    bool show = false, unloadBeforePublish = false;
    core::pmr::String clip{&core::defaultCpuMemoryResource()};
    core::pmr::String joint{&core::defaultCpuMemoryResource()};
    animation::Vec3 offset{}, modelPoint{};
    core::Vec3 worldPoint{};
    std::optional<core::Mat4> placement;
    std::optional<float> time;
    const bool check = argc > 1 && std::wstring_view(argv[1]) == L"--check-model";
    if (check && argc != 2
        && (argc != 4
            || (std::wstring_view(argv[2]) != L"--clip"
                && std::wstring_view(argv[2]) != L"--terrain-id")))
        return fail("ARP-PBR-ARGUMENT");
    for (int i = check ? 2 : 1; i < argc; ++i) {
        const std::wstring_view arg = argv[i];
        if (arg == L"--model" && i + 1 < argc)
            modelPath = std::filesystem::absolute(argv[++i]);
        else if (arg == L"--terrain" && i + 1 < argc && !terrainPackage)
            terrainPackage = std::filesystem::absolute(argv[++i]);
        else if (arg == L"--terrain-id" && i + 1 < argc && terrainId.empty()) {
            terrainId = core::FilePath::utf8(argv[++i]);
            if (!resource::isResourceUuid(terrainId))
                return fail("ARP-PBR-TERRAIN-ID");
        } else if (arg == L"--clip" && i + 1 < argc) {
            clip = core::FilePath::utf8(argv[++i]);
            if (clip.empty())
                return fail("ARP-PBR-CLIP");
        } else if (arg == L"--place") {
            core::Vec3 origin{};
            float yaw, size;
            if (placement || i + 5 >= argc || !number(argv[++i], origin.x)
                || !number(argv[++i], origin.y) || !number(argv[++i], origin.z)
                || !number(argv[++i], yaw) || !number(argv[++i], size) || size <= 0)
                return fail("ARP-PBR-PLACEMENT");
            const auto rotation = core::Mat4::rotation(core::Quat::fromYawPitchRoll(yaw, 0, 0));
            placement = core::multiply(core::Mat4::translation(origin),
                core::multiply(rotation, core::Mat4::scale({size, size, size})));
        } else if (arg == L"--joint-point") {
            if (!joint.empty() || i + 4 >= argc)
                return fail("ARP-PBR-JOINT-POINT");
            joint = core::FilePath::utf8(argv[++i]);
            if (joint.empty() || !number(argv[++i], offset.x) || !number(argv[++i], offset.y)
                || !number(argv[++i], offset.z))
                return fail("ARP-PBR-JOINT-POINT");
        } else if (arg == L"--time" && i + 1 < argc) {
            if (!number(argv[++i], time.emplace()) || *time < 0)
                return fail("ARP-PBR-TIME");
        } else if (arg == L"--capture" && i + 1 < argc)
            capturePath = core::FilePath::utf8(std::filesystem::absolute(argv[++i]));
        else if (arg == L"--show")
            show = true;
        else if (arg == L"--unload-before-publish")
            unloadBeforePublish = true;
        else if (arg == L"--intensity" && i + 1 < argc) {
            if (!number(argv[++i], sun.intensity) || sun.intensity < 0)
                return fail("ARP-PBR-INTENSITY");
        } else
            return fail("ARP-PBR-ARGUMENT");
    }

    const bool animated = !clip.empty();
    const bool landscape = !terrainId.empty();
    if (terrainPackage && !landscape)
        return fail("ARP-PBR-TERRAIN-ID");
    if (landscape && animated)
        return fail("ARP-PBR-TERRAIN-PROFILE");
    if (placement && !animated)
        return fail("ARP-PBR-PLACEMENT-CLIP");
    if (time && !animated)
        return fail("ARP-PBR-CLIP");
    if (!joint.empty() && !time)
        return fail("ARP-PBR-JOINT-TIME");

    resource::ResourceManager resources;
    resource::ResourceLoadContext context;
    context.maxDecodedBytes = 128u * 1024 * 1024;
    const assets::MeshAsset* source = nullptr;
    const resource::AnimatedMeshSourceResource* rig = nullptr;
    project::Materials materials{&core::defaultCpuMemoryResource()};
    std::size_t textureCount = 0;
    auto prepare = [&](const auto& handle, const char* module) {
        const auto admission =
            resource::admitGlbTextures(resources, *handle.get(), handle.generation(), imageBudget);
        if (!admission.success)
            return fail(resource::gltfTextureAdmissionDiagnosticCode(admission.diagnostic),
                admission.detail.c_str());
        textureCount = admission.admittedCount;
        return project::prepareMaterials(
                   resources, *handle.get(), root / "shaders" / module, materials)
            ? 0
            : 1;
    };
    if (animated) {
        const auto limits = project_assets::characterLimits(0);
        auto result = resources.load<resource::AnimatedMeshSourceResource>(
            context, meshId, core::FilePath::utf8(modelPath), limits);
        const auto mesh = resources.find<resource::AnimatedMeshSourceResource>(meshId);
        if (!result.success || !mesh.ready() || !mesh.get()->asset())
            return fail("ARP-PBR-RIG", result.diagnostics.c_str());
        rig = mesh.get();
        source = &rig->asset()->mesh;
        if (prepare(mesh, "scene_pbr_skinned"))
            return 1;
    } else {
        assets::StaticMeshSceneSourceImportLimits limits{
            {imageBudget, maxVertices, maxIndices, maxSections, false, 64, 100000},
            context.maxDecodedBytes,
            64u * 1024 * 1024,
            4096,
            64,
            assets::StaticMeshVertexColorPolicy::RejectColor0};
        auto model = core::makeUnique<resource::MeshAssetResource>(
            meshId, core::FilePath::utf8(modelPath), limits);
        model->setRetainSourceIdentity(false);
        const auto load = resources.loadResource(std::move(model), context);
        const auto mesh = resources.find<resource::MeshAssetResource>(meshId);
        if (!load.success || !mesh.ready() || !mesh.get()->mesh())
            return fail("ARP-PBR-MESH", load.diagnostics.c_str());
        source = mesh.get()->mesh();
        if (prepare(mesh, "scene_pbr"))
            return 1;
    }
    assets::MeshAsset tile;
    if (landscape) {
        if (materials.size() != 1)
            return fail("ARP-PBR-TERRAIN-MATERIAL");
        if (loadTile(resources,
                terrainPackage.value_or(root / "assets" / "terrain.arpkg"),
                terrainId,
                maxVertices,
                maxIndices,
                tile))
            return 1;
        source = &tile;
        sun.direction = {-.5f, -1, -.5f};
    }
    renderer::SurfaceResourceVersions frozen;
    if (auto* issue = freezeSurface(*source, materials, frozen, landscape))
        return fail(issue);
    renderer::RenderDrawPacket packet(1);
    renderer::RenderProxy proxy;
    proxy.properties.id = {0, 1};
    proxy.properties.worldTransform = placement.value_or(core::Mat4::identity());
    Character character;
    if (rig) {
        if (auto* issue = character.bind(*rig, clip, frozen, proxy))
            return fail(issue);
        if (time) {
            if (auto* issue = character.sample(proxy, *time, false))
                return fail(issue);
            if (!joint.empty()) {
                if (auto* issue = character.jointPoint(joint, offset, modelPoint))
                    return fail(issue);
                worldPoint = core::transformPoint(
                    proxy.properties.worldTransform, {modelPoint.x, modelPoint.y, modelPoint.z});
                if (!std::isfinite(worldPoint.x) || !std::isfinite(worldPoint.y)
                    || !std::isfinite(worldPoint.z))
                    return fail("ARP-PBR-WORLD-POINT");
            }
        }
    } else if (landscape)
        proxy.payload = renderer::TerrainProxy{
            {{0, 1, 1}, frozen.mesh}, {{1, 1, 1}, frozen.material}, {1, 1, 1, 1}};
    else
        proxy.payload = renderer::MeshProxy{
            {{0, 1, 1}, frozen.mesh}, {{1, 1, 1}, frozen.material}, {1, 1, 1, 1}};
    packet.proxies.push_back(std::move(proxy));
    if (check) {
        std::puts(landscape ? "ARP-MODEL-READY terrain"
                : animated  ? "ARP-MODEL-READY skinned"
                            : "ARP-MODEL-READY static");
        return 0;
    }
    project::PbrStage stage;
    stage.root = root;
    stage.animated = animated;
    stage.show = show;
    stage.unloadBeforePublish = unloadBeforePublish;
    stage.sun = sun;
    stage.capturePath = capturePath;
    stage.eye = animated ? core::Vec3{1.45f, 2.15f, 4.55f} : core::Vec3{3.375f, .5f, 3.5f};
    stage.target = animated ? core::Vec3{0, 1.45f, 0} : core::Vec3{stage.eye.x, stage.eye.y, 0};
    if (landscape) {
        stage.eye = {4.5f, 5.85f, 8.0f};
        stage.target = {0, .45f, 0};
    }
    const int status = stage.run(
        resources, packet, [&](auto, const auto&, auto& draws, unsigned frame, auto started) {
            if (animated && !time) {
                const float seconds = show
                    ? std::chrono::duration<float>(std::chrono::steady_clock::now() - started)
                          .count()
                    : float(frame) * .25f;
                if (auto* issue = character.sample(draws.proxies[0], seconds, true))
                    throw std::runtime_error(issue);
            }
            return true;
        });
    if (status || !stage.frame)
        return status;
    const auto frame = stage.frame;
    if (landscape) {
        std::printf(
            "{\"pass\":\"ScenePbr.Terrain\",\"frames\":%u,\"vertices\":%zu,\"indices\":%zu,\"textures\":%zu}\n",
            frame,
            tile.vertices.size(),
            tile.indices.size(),
            textureCount);
        return 0;
    }
    std::printf("{\"pass\":\"%s\",\"frames\":%u,\"sections\":%zu,\"textures\":%zu,\"intensity\":%g",
        animated ? "ScenePbr.Skinned" : "ScenePbr.Static",
        frame,
        stage.sections,
        textureCount,
        sun.intensity);
    if (!joint.empty())
        std::printf(
            ",\"time\":%.9g,\"modelPoint\":[%.9g,%.9g,%.9g],\"worldPoint\":[%.9g,%.9g,%.9g]",
            *time,
            modelPoint.x,
            modelPoint.y,
            modelPoint.z,
            worldPoint.x,
            worldPoint.y,
            worldPoint.z);
    std::puts("}");
    return 0;
} catch (const std::exception& error) {
    return fail("ARP-PBR-EXCEPTION", error.what());
}
