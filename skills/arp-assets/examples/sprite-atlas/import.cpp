#include "2d/sprite_resources.h"
#include "core/encoding/yaml_contract.h"
#include "core/io/file_io.h"
#include "core/io/filesystem_path.h"
#include "core/io/staged_directory.h"

#include <chrono>
#include <cstdio>
#include <fstream>
#include <string_view>

int wmain(int argc, wchar_t** argv)
try {
    using namespace arp;
    using Y = core::YamlContract;
    const wchar_t* previous = nullptr;
    if (argc >= 3 && std::wstring_view(argv[1]) == L"--retain") {
        previous = argv[2];
        argc -= 2;
        argv += 2;
    }
    if (argc < 4)
        return 2;
    constexpr std::size_t atlasBudget = 16 * 1024 * 1024;
    resource::ResourceSourceSet sources;
    for (int i = 1; i <= 2; ++i) {
        auto data = core::readBinaryFile(std::filesystem::path(argv[i]), atlasBudget);
        resource::ResourceSourceBuffer input;
        input.pathScope = core::io::FilePathScope::HostFilesystem;
        input.path = i == 1 ? "atlas.yaml" : "atlas.png";
        input.bytes = std::move(data.bytes);
        if (!data.success || !sources.add(std::move(input))) {
            std::fputs("ARP-ATLAS-SOURCE\n", stderr);
            return 1;
        }
    }
    const auto& bytes = sources.find("atlas.yaml")->bytes;
    const auto declaration =
        Y::parseSingleDocument({reinterpret_cast<const char*>(bytes.data()), bytes.size()});
    const auto id = Y::text(declaration, "resourceId");
    resource::ResourceManager manager;
    resource::ResourceLoadContext context;
    context.requirePreloadedSources = true;
    context.sources = &sources;
    context.maxDecodedBytes = atlasBudget;
    const auto loaded = manager.load<scene2d::SpriteAtlasResource>(
        context, id, "atlas.yaml", "atlas.png", atlasBudget);
    const auto atlas = manager.find<scene2d::SpriteAtlasResource>(id);
    if (!loaded.success || !atlas.ready() || !resource::isResourceUuid(id)) {
        std::fprintf(stderr, "ARP-ATLAS-REJECTED %s\n", loaded.diagnostics.c_str());
        return 1;
    }
    const auto& slices = Y::sequence(declaration, "slices");
    for (const auto& slice : slices)
        if (!atlas.get()->slice(Y::text(slice, "name"))) {
            std::fputs("ARP-ATLAS-SLICE\n", stderr);
            return 1;
        }
    if (previous) {
        const auto baseline = core::readBinaryFile(std::filesystem::path(previous), atlasBudget);
        if (!baseline.success) {
            std::fputs("ARP-ATLAS-BASELINE\n", stderr);
            return 1;
        }
        const auto old = Y::parseSingleDocument(
            {reinterpret_cast<const char*>(baseline.bytes.data()), baseline.bytes.size()});
        if (Y::text(old, "type") != "arp.sprite-atlas" || Y::uint32(old, "contractVersion") != 1
            || Y::sequence(old, "slices").size() == 0) {
            std::fputs("ARP-ATLAS-BASELINE\n", stderr);
            return 1;
        }
        if (Y::text(old, "resourceId") != id) {
            std::fputs("ARP-ATLAS-ID-CHANGED\n", stderr);
            return 1;
        }
        for (const auto& slice : Y::sequence(old, "slices")) {
            const auto name = Y::text(slice, "name");
            if (!atlas.get()->slice(name)) {
                std::fprintf(stderr, "ARP-ATLAS-SLICE-MISSING %s\n", name.c_str());
                return 1;
            }
        }
    }
    for (int i = 4; i < argc; ++i) {
        if (std::wstring_view(argv[i]).find_first_of(L"/\\") != std::wstring_view::npos) {
            std::fputs("ARP-ATLAS-SLICE-NAME\n", stderr);
            return 1;
        }
        const auto name = core::FilePath::utf8(argv[i]);
        if (!atlas.get()->slice(name)) {
            std::fprintf(stderr, "ARP-ATLAS-SLICE-MISSING %s\n", name.c_str());
            return 1;
        }
    }
    // Publish the exact buffers admitted by ResourceManager, not a second filesystem read.
    core::io::StagedDirectory output;
    if (!output.begin(std::filesystem::absolute(argv[3]))) {
        std::fprintf(stderr, "ARP-ATLAS-OUTPUT %s\n", output.diagnostic().c_str());
        return 1;
    }
    for (const char* name : {"atlas.yaml", "atlas.png"}) {
        const auto& buffer = sources.find(name)->bytes;
        std::ofstream stream(output.path() / name, std::ios::binary);
        stream.write(reinterpret_cast<const char*>(buffer.data()), buffer.size());
        stream.close();
        if (!stream) {
            std::fputs("ARP-ATLAS-WRITE\n", stderr);
            return 1;
        }
    }
    if (!output.publish(std::chrono::milliseconds(500))) {
        std::fprintf(stderr, "ARP-ATLAS-OUTPUT %s\n", output.diagnostic().c_str());
        return 1;
    }
    std::printf("{\"resourceId\":\"%s\",\"slices\":%zu,\"decodedBytes\":%zu}\n",
        id.c_str(),
        slices.size(),
        atlas.get()->processedByteCount());
    return 0;
} catch (const std::exception& error) {
    std::fprintf(stderr, "ARP-ATLAS-REJECTED %s\n", error.what());
    return 1;
}
