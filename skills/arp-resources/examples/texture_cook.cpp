#include "core/io/filesystem_path.h"
#include "resource/cooked_resource.h"
#include "resource/prefab_asset_resources.h"

#include <cstdio>
#include <string_view>

int wmain(int argc, wchar_t** argv)
try {
    using namespace arp;
    using namespace resource;
    const bool material = argc >= 9 && std::wstring_view(argv[argc - 3]) == L"--material";
    const int end = material ? argc - 3 : argc;
    if (end < 6 || (end - 6) % 4 != 0) {
        std::fputs(
            "usage: arp_texture_cook input.png output uuid srgb|linear alpha|opaque [input.png uuid srgb|linear alpha|opaque ...] [--material materialUuid baseColorUuid]\n",
            stderr);
        return 2;
    }
    core::pmr::Vector<ResourceCookInput> inputs;
    for (int i = 3; i < end; i += 4) {
        const auto id = core::FilePath::utf8(argv[i]);
        const std::wstring_view color(argv[i + 1]), alpha(argv[i + 2]);
        if (!isResourceUuid(id) || (color != L"srgb" && color != L"linear")
            || (alpha != L"alpha" && alpha != L"opaque")) {
            std::fputs("ARP-TEXTURE-METADATA\n", stderr);
            return 2;
        }
        const auto path = std::filesystem::absolute(argv[i == 3 ? 1 : i - 1]);
        auto texture = core::makeUnique<TextureResource>();
        texture->configureMetadata(
            {id, TextureResource::resourceTypeName(), {}, "Contract Complete", {}});
        texture->sourcePath = core::FilePath::utf8(path.filename());
        texture->name = core::FilePath::utf8(path.stem());
        texture->usage = "BaseColor";
        texture->srgb = color == L"srgb";
        texture->alpha = alpha == L"alpha";
        auto& input = inputs.emplace_back();
        input.sourceRoot = path.parent_path();
        input.resource = std::move(texture);
    }
    if (material) {
        const auto id = core::FilePath::utf8(argv[end + 1]);
        const auto baseColor = core::FilePath::utf8(argv[end + 2]);
        if (!isResourceUuid(id) || !isResourceUuid(baseColor) || id == baseColor) {
            std::fputs("ARP-MATERIAL-IDENTITY\n", stderr);
            return 2;
        }
        auto descriptor = core::makeUnique<MaterialResource>();
        descriptor->configureMetadata(
            {id, MaterialResource::resourceTypeName(), {}, "Contract Complete", {}});
        descriptor->baseColorTextureId = baseColor;
        descriptor->textureBindingCount = 1;
        auto& input = inputs.emplace_back();
        for (const auto& binding : descriptor->dependencies())
            input.dependencies.push_back({binding, TextureResource::resourceTypeName()});
        input.resource = std::move(descriptor);
    }
    const auto cooked = ResourceCookService().cook({inputs.data(), inputs.size()},
        std::filesystem::absolute(argv[2]),
        makePrefabCookedResourceCodecs());
    if (!cooked.success) {
        std::fprintf(stderr, "ARP-TEXTURE-COOK %s\n", cooked.diagnostics.c_str());
        return 1;
    }
    if (material)
        std::printf(
            "{\"count\":%zu,\"type\":\"MaterialResource\",\"resourceId\":\"%s\",\"baseColorTextureId\":\"%s\"}\n",
            inputs.size(),
            core::FilePath::utf8(argv[end + 1]).c_str(),
            core::FilePath::utf8(argv[end + 2]).c_str());
    else if (inputs.size() == 1)
        std::printf("{\"resourceId\":\"%s\",\"type\":\"TextureResource\"}\n",
            core::FilePath::utf8(argv[3]).c_str());
    else
        std::printf("{\"count\":%zu,\"type\":\"TextureResource\"}\n", inputs.size());
    return 0;
} catch (const std::exception& error) {
    std::fprintf(stderr, "ARP-TEXTURE-COOK %s\n", error.what());
    return 1;
}
