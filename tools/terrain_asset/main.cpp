#include "core/io/filesystem_path.h"
#include "resource/internal_asset_package.h"
#include "resource/terrain_asset_build_service.h"
#include "resource/vegetation_catalog_build_service.h"
#include "resource/vegetation_catalog_resource.h"

#include <cmath>
#include <cstdio>
#include <iomanip>
#include <iostream>
#include <limits>
#include <locale>
#include <sstream>
#include <string_view>

namespace {
using namespace arp;

class TerrainAssetQuery final {
public:
    static int inspect(const std::filesystem::path& package, std::string_view requested)
    {
        const auto inventory = resource::InternalAssetPackageReader().read(package);
        if (!inventory.success)
            return fail(inventory.diagnostics.c_str());
        std::string_view selected;
        for (const auto& entry : inventory.package.entries) {
            if (entry.resourceType != resource::TerrainAssetResource::resourceTypeName()
                || (!requested.empty() && entry.resourceId != requested))
                continue;
            if (!selected.empty())
                return fail("ARP-TERRAIN-ID-AMBIGUOUS: specify a terrain UUID");
            selected = entry.resourceId;
        }
        if (selected.empty())
            return fail("ARP-TERRAIN-ID-NOT-FOUND");
        resource::ResourceManager manager;
        if (!load(package, selected, manager))
            return 1;
        const auto terrain = manager.find<resource::TerrainAssetResource>(selected);
        if (!terrain.ready())
            return fail("ARP-TERRAIN-RESOURCE-NOT-READY");
        std::cout << "{\"type\":\"arp.terrain-binding/1\",\"id\":\"" << selected << "\"}\n";
        return 0;
    }

    static int sample(const std::filesystem::path& package,
        std::string_view id,
        std::string_view xText,
        std::string_view zText)
    {
        float x = 0.0f, z = 0.0f;
        if (!coordinate(xText, x) || !coordinate(zText, z))
            return fail("ARP-TERRAIN-SAMPLE-COORDINATE: expected finite decimal X and Z", 2);
        resource::ResourceManager manager;
        if (!load(package, id, manager))
            return 1;
        const auto terrainAsset = manager.find<resource::TerrainAssetResource>(id);
        if (!terrainAsset.ready())
            return fail("ARP-TERRAIN-RESOURCE-NOT-READY");
        const auto sample = terrainAsset.get()->sample(x, z);
        switch (sample.status) {
        case terrain::TerrainSurfaceQueryStatus::OutOfBounds:
            return fail("ARP-TERRAIN-SAMPLE-OUT-OF-BOUNDS");
        case terrain::TerrainSurfaceQueryStatus::TileUnavailable:
            return fail("ARP-TERRAIN-SAMPLE-TILE-UNAVAILABLE");
        case terrain::TerrainSurfaceQueryStatus::InvalidData:
            return fail("ARP-TERRAIN-SAMPLE-INVALID-DATA");
        case terrain::TerrainSurfaceQueryStatus::Ready:
            break;
        }
        std::cout.imbue(std::locale::classic());
        std::cout << std::setprecision(std::numeric_limits<float>::max_digits10)
                  << "{\"height\":" << sample.sample.height
                  << ",\"hasSurfaceWeights\":" << std::boolalpha << sample.sample.hasSurfaceWeights
                  << ",\"hasVegetation\":" << terrainAsset.get()->hasVegetation() << "}\n";
        return 0;
    }

    static int catalog(
        const std::filesystem::path& package, std::string_view id, std::string_view templateName)
    {
        resource::ResourceManager manager;
        if (!load(package, id, manager))
            return 1;
        const auto catalog = manager.find<resource::VegetationCatalogResource>(id);
        if (!catalog.ready() || !catalog.get()->data)
            return fail("ARP-VEGETATION-CATALOG-NOT-READY");
        const auto* geometry = catalog.get()->data->findTemplate(templateName);
        if (!geometry)
            return fail("ARP-VEGETATION-TEMPLATE-NOT-FOUND");
        std::cout << "{\"vertexCount\":" << geometry->vertices.size()
                  << ",\"indexCount\":" << geometry->indices.size() << "}\n";
        return 0;
    }

private:
    static int fail(const char* diagnostic, int code = 1)
    {
        std::fprintf(stderr, "%s\n", diagnostic);
        return code;
    }

    static bool coordinate(std::string_view text, float& output)
    {
        std::istringstream input{std::string(text)};
        input.imbue(std::locale::classic());
        return (input >> std::noskipws >> output) && input.eof() && std::isfinite(output);
    }

    static bool load(const std::filesystem::path& package,
        std::string_view id,
        resource::ResourceManager& manager)
    {
        if (!resource::isResourceUuid(id)) {
            fail("ARP-ASSET-RESOURCE-ID: expected a resource UUID");
            return false;
        }
        const auto loaded = resource::InternalAssetPackageReader().load(package, manager);
        if (!loaded.success)
            fail(loaded.diagnostics.c_str());
        return loaded.success;
    }
};
} // namespace

#if defined(_WIN32) && defined(__MINGW32__)
int wmain(int argc, wchar_t** argv)
#else
int main(int argc, char** argv)
#endif
{
    const auto argument = [&](int index) {
        return core::FilePath::utf8(argv[index]);
    };
    const auto operation = argc > 1 ? argument(1) : core::pmr::String{};
    resource::TerrainAssetIoResult result;
    if ((argc == 3 || argc == 4) && operation == "inspect-terrain") {
        const auto id = argc == 4 ? argument(3) : core::pmr::String{};
        if (argc == 4 && !resource::isResourceUuid(id)) {
            std::fputs("ARP-ASSET-RESOURCE-ID: expected a resource UUID\n", stderr);
            return 2;
        }
        return TerrainAssetQuery::inspect(argv[2], id);
    }
    if (argc == 6 && operation == "sample")
        return TerrainAssetQuery::sample(argv[2], argument(3), argument(4), argument(5));
    if (argc == 5 && operation == "inspect-catalog")
        return TerrainAssetQuery::catalog(argv[2], argument(3), argument(4));
    if (argc == 4 && operation == "build") {
        result = resource::TerrainAssetBuildService().build(argv[2], argv[3]);
    } else if (argc == 4 && operation == "cook-catalog") {
        const auto cooked = resource::VegetationCatalogBuildService().build(argv[2], argv[3]);
        result = {cooked.success, cooked.diagnostics};
    } else if (argc == 4 && operation == "package") {
        result = resource::TerrainAssetBuildService().packageClosed(argv[2], argv[3]);
    } else if (argc >= 5 && operation == "migrate-v1") {
        resource::ResourceManager dependencies;
        for (int i = 5; i < argc; ++i) {
            const auto loaded = resource::InternalAssetPackageReader().load(argv[i], dependencies);
            if (!loaded.success) {
                std::fprintf(stderr, "%s\n", loaded.diagnostics.c_str());
                return 1;
            }
        }
        resource::ResourceReference reference;
        reference.id = argument(4);
        reference.type = "TerrainAssetResource";
        reference.status = "Contract Complete";
        result =
            resource::TerrainAssetWriter().migrateV1(dependencies, reference, argv[2], argv[3]);
    } else {
        std::fprintf(stderr,
            "Usage: arp_terrain_asset_tool build <authoring.yaml> <output-package>\n"
            "       arp_terrain_asset_tool cook-catalog <catalog-authoring.yaml> <output-package>\n"
            "       arp_terrain_asset_tool sample <package> <terrain-uuid> <x> <z>\n"
            "       arp_terrain_asset_tool inspect-terrain <package> [terrain-uuid]\n"
            "       arp_terrain_asset_tool inspect-catalog <package> <catalog-uuid> <template-name>\n"
            "       arp_terrain_asset_tool package <prepared-closed-package> <output-package>\n"
            "       arp_terrain_asset_tool migrate-v1 <manifest> <output-directory> <resource-id> [dependency-package ...]\n");
        return 2;
    }
    if (!result.diagnostics.empty())
        std::fprintf(stderr, "%s\n", result.diagnostics.c_str());
    return result.success ? 0 : 1;
}
