#include "core/io/atomic_file_service.h"
#include "core/io/filesystem_path.h"
#include "core/io/staged_directory.h"
#include "levelpack.h"

#include <charconv>
#include <cmath>
#include <string_view>

int wmain(int argc, wchar_t** argv)
{
    using namespace arp;
    if (argc != 2 && (argc != 4 || std::wstring_view(argv[2]) != L"--roughness")) {
        std::fputs("ARP-PACK-ARGS expected NEW_DIRECTORY [--roughness VALUE]\n", stderr);
        return 2;
    }
    resource::MaterialResource finish;
    finish.materialContractVersion = resource::kPbrMetallicRoughnessContractVersion;
    finish.surfaceModel = resource::kPbrMetallicRoughnessContract;
    finish.roughnessFactor = 0.25f;
    if (argc == 4) {
        const auto input = core::FilePath::utf8(argv[3]);
        const auto end = input.data() + input.size();
        const auto parsed = std::from_chars(input.data(), end, finish.roughnessFactor);
        if (parsed.ec != std::errc{} || parsed.ptr != end || !std::isfinite(finish.roughnessFactor)
            || finish.roughnessFactor < 0 || finish.roughnessFactor > 1) {
            std::fputs("ARP-PACK-ROUGHNESS expected a finite value in [0,1]\n", stderr);
            return 2;
        }
    }
    LevelPackage schema;
    if (!schema.initialize()) {
        std::fprintf(stderr, "ARP-PACK-SCHEMA %s\n", schema.diagnostic.c_str());
        return 1;
    }
    scene::Scene room("Gallery", scene::SceneId::fromValue(1), scene::SceneExecutionMode::Passive);
    auto& pedestal = room.createObject("Pedestal").addComponent<scene3d::MeshComponent>();
    pedestal.set_material_resource_id(schema.materialId);
    core::pmr::String text;
    resource::InternalAssetPackageEntry entry;
    if (!scene::SceneDocumentResource::encode(
            room, *schema.factory, "arp.scene-asset", schema.sceneId, text, schema.diagnostic)
        || !scene::buildSceneAssetPackageEntry(schema.sceneId,
            text,
            *schema.factory,
            schema.limits.maxFileBytes,
            16,
            entry,
            schema.diagnostic)) {
        std::fprintf(stderr, "ARP-PACK-SCENE %s\n", schema.diagnostic.c_str());
        return 1;
    }
    resource::AssetResourcePackageBuildDesc material;
    material.resourceId = schema.materialId;
    material.status = "Contract Complete";
    auto built = finish.buildPackageEntry(material);
    if (!built.success) {
        std::fprintf(stderr, "ARP-PACK-MATERIAL %s\n", built.diagnostics.c_str());
        return 1;
    }
    resource::InternalAssetPackageDesc package;
    package.name = "Gallery";
    package.status = "Contract Complete";
    package.closurePath = "closure.yaml";
    package.entries.push_back(std::move(entry));
    package.entries.push_back(std::move(built.entry));

    core::io::StagedDirectory staging;
    if (!staging.begin(std::filesystem::absolute(argv[1]))) {
        std::fprintf(stderr, "ARP-PACK-OUTPUT %s\n", staging.diagnostic().c_str());
        return 1;
    }
    const auto saved =
        core::io::replaceFileAtomically(core::FilePath::utf8(staging.path() / "scene.yaml"),
            core::pmr::Vector<std::uint8_t>(text.begin(), text.end()));
    if (!saved.success) {
        std::fprintf(stderr, "ARP-PACK-WRITE %s\n", saved.diagnostic.c_str());
        return 1;
    }
    const auto indexed = resource::AssetPackageClosureService(schema.codecs)
                             .prepareIndex(package, staging.path(), schema.limits);
    if (!indexed.success) {
        std::fprintf(stderr, "ARP-PACK-INDEX %s\n", indexed.diagnostics.c_str());
        return 1;
    }
    if (!staging.publish()) {
        std::fprintf(stderr, "ARP-PACK-OUTPUT %s\n", staging.diagnostic().c_str());
        return 1;
    }
    std::puts("ARP-PACK-PUBLISHED");
    return 0;
}
