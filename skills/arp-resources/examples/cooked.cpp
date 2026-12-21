#include "2d/scene_2d_streaming.h"
#include "core/encoding/json_document.h"
#include "core/io/filesystem_path.h"
#include "resource/cooked_resource.h"
#include "resource/prefab_asset_resources.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>
#include <string_view>

namespace {
using namespace arp;
using namespace resource;
using namespace scene2d;

// A checked binding retains identity and dependencies across content revisions.
int describe(const CookedResourceCatalog& catalog, bool checked)
{
    using Allocator = core::json::CoreJsonAllocator;
    using Buffer = rapidjson::GenericStringBuffer<rapidjson::UTF8<>, Allocator>;
    Buffer buffer(&core::json::jsonAllocator());
    rapidjson::Writer<Buffer, rapidjson::UTF8<>, rapidjson::UTF8<>, Allocator> out(
        buffer, &core::json::jsonAllocator());
    const auto text = [&](const char* key, const core::pmr::String& value) {
        out.Key(key);
        out.String(value.data(), static_cast<rapidjson::SizeType>(value.size()));
    };
    out.StartObject();
    out.Key("type");
    out.String(checked ? "arp.cooked-binding/1" : "arp.cooked-catalog/1");
    out.Key("entries");
    out.StartArray();
    for (const auto& entry : catalog.entries()) {
        out.StartObject();
        text("resourceId", entry.reference.id);
        text("resourceType", entry.reference.type);
        if (!checked) {
            text("contentVersion", entry.contentVersion);
            out.Key("payloadBytes");
            out.Uint64(entry.payloadBytes);
        }
        out.Key("schema");
        out.Uint64(entry.schema);
        out.Key("dependencies");
        out.StartArray();
        for (const auto& dep : entry.dependencies) {
            out.StartObject();
            text("resourceId", dep.binding.id);
            text("expectedType", dep.expectedType);
            text("usage", dep.binding.usage);
            out.EndObject();
        }
        out.EndArray();
        out.EndObject();
    }
    out.EndArray();
    out.EndObject();
    return std::puts(buffer.GetString()) < 0 ? 1 : 0;
}

int checkPackage(ResourceDomain& domain, const CookedResourceCatalog& catalog)
{
    const auto& entries = catalog.entries();
    if (entries.empty()) {
        std::fputs("ARP-COOKED-EMPTY\n", stderr);
        return 1;
    }
    for (const auto& entry : entries) {
        auto acquired = domain.acquire(entry.identity());
        const auto* id = entry.reference.id.c_str();
        if (!acquired.result.success() || !acquired.lease.ready()) {
            std::fprintf(stderr, "ARP-COOKED-LOAD %s %s\n", id, acquired.diagnostics.c_str());
            return 1;
        }
        for (const auto& dep : entry.dependencies) {
            if (domain.stateOf(dep.binding.id) != ResourceState::Ready) {
                std::fprintf(stderr, "ARP-COOKED-DEPENDENCY %s %s\n", id, dep.binding.id.c_str());
                return 1;
            }
        }
        acquired.lease.reset();
        if (!domain.collect().success() || domain.stateOf(id) != ResourceState::Declared) {
            std::fprintf(stderr, "ARP-COOKED-RELEASE %s\n", id);
            return 1;
        }
    }
    if (domain.close().status != ResourceAcquireStatus::Closed) {
        std::fputs("ARP-COOKED-CLOSE\n", stderr);
        return 1;
    }
    return describe(catalog, true);
}

// This cold-load check keeps a second pin on the texture while releasing its material.
int inspectMaterial(
    ResourceDomain& domain, const CookedResourceCatalog& catalog, std::string_view id)
{
    const auto* entry = catalog.find(id);
    if (!entry || entry->reference.type != MaterialResource::resourceTypeName()) {
        std::fputs("ARP-MATERIAL-NOT-FOUND\n", stderr);
        return 1;
    }
    auto root = domain.acquire(entry->identity());
    const auto* material = root.lease.get<MaterialResource>();
    if (!root.result.success() || !material) {
        std::fprintf(stderr, "ARP-MATERIAL-LOAD %s\n", root.diagnostics.c_str());
        return 1;
    }
    const auto* texture = catalog.find(material->baseColorTextureId);
    if (!texture || texture->reference.type != TextureResource::resourceTypeName()
        || domain.stateOf(texture->reference.id) != ResourceState::Ready
        || std::count_if(entry->dependencies.begin(),
               entry->dependencies.end(),
               [&](const auto& dep) {
                   return dep.binding.usage == "texture/baseColor"
                       && dep.binding.id == texture->reference.id
                       && dep.expectedType == texture->reference.type;
               })
            != 1) {
        std::fputs("ARP-MATERIAL-BASE-COLOR\n", stderr);
        return 1;
    }
    auto pin = domain.acquire(texture->identity());
    root.lease.reset();
    if (!pin.result.success() || !domain.collect().success()
        || domain.stateOf(id) != ResourceState::Declared || !pin.lease.ready()) {
        std::fputs("ARP-MATERIAL-TEXTURE-PIN\n", stderr);
        return 1;
    }
    const auto* image = pin.lease.get<TextureResource>();
    if (!image || image->decodedRgba8.empty()) {
        std::fputs("ARP-MATERIAL-TEXTURE-DATA\n", stderr);
        return 1;
    }
    const auto bytes = image->decodedRgba8.size();
    const bool srgb = image->decodedSrgb;
    pin.lease.reset();
    if (!domain.collect().success()
        || domain.stateOf(texture->reference.id) != ResourceState::Declared
        || domain.close().status != ResourceAcquireStatus::Closed) {
        std::fputs("ARP-MATERIAL-RELEASE\n", stderr);
        return 1;
    }
    std::printf("{\"materialId\":\"%s\",\"baseColorTextureId\":\"%s\",\"rgbaBytes\":%zu,"
                "\"srgb\":%s,\"retained\":true,\"released\":true}\n",
        entry->reference.id.c_str(),
        texture->reference.id.c_str(),
        bytes,
        srgb ? "true" : "false");
    return 0;
}

// One unique texture per column. Callback storage outlives the domain even
// when a request fails before the rest of the window has finished loading.
class TextureWindow {
public:
    explicit TextureWindow(int columns, std::size_t budget)
        : grid_(Scene2DChunkGrid::explicitGrid({}, 16, columns, 1)),
          policy_(Scene2DStreamingPolicy::explicitPolicy(0, budget))
    {}

    bool bind(const CookedResourceCatalog& catalog, wchar_t** ids)
    {
        for (int i = 0; i < grid_.chunkCountX; ++i) {
            const auto id = core::FilePath::utf8(ids[i]);
            if (!isResourceUuid(id)) {
                std::fputs("ARP-TEXTURE-UUID\n", stderr);
                return false;
            }
            auto& entry = entries_[i];
            entry = catalog.find(id);
            if (!entry || entry->reference.type != TextureResource::resourceTypeName()) {
                std::fputs("ARP-TEXTURE-NOT-FOUND\n", stderr);
                return false;
            }
            for (int j = 0; j < i; ++j)
                if (entries_[j] == entry) {
                    std::fputs("ARP-STREAM-DUPLICATE\n", stderr);
                    return false;
                }
        }
        return true;
    }

    bool moveTo(ResourceDomain& domain, float x)
    {
        const auto viewport = Viewport2D::fromCenterSize({x, 8, 0}, 16, 8);
        const auto result = Scene2DStreamingPlanner().planGrid(grid_, viewport, policy_, resident_);
        if (!result.ok()) {
            std::fprintf(stderr, "ARP-STREAM-PLAN %s\n", result.diagnostic().message.c_str());
            return false;
        }
        const auto& delta = result.chunkPlan();
        for (auto chunk : delta.unload)
            slots_[chunk.x].lease.reset();
        if (!domain.collect().success()) {
            std::fputs("ARP-TEXTURE-RELEASE\n", stderr);
            return false;
        }
        for (auto chunk : delta.unload) {
            if (domain.stateOf(entries_[chunk.x]->reference.id) != ResourceState::Declared) {
                std::fputs("ARP-TEXTURE-RELEASE\n", stderr);
                return false;
            }
            ++unloads_;
        }
        for (auto chunk : delta.load) {
            const auto* entry = entries_[chunk.x];
            if (domain.stateOf(entry->reference.id) != ResourceState::Declared) {
                std::fputs("ARP-TEXTURE-REGISTER\n", stderr);
                return false;
            }
            ++pending_;
            const auto ticket = domain.acquireAsync(
                entry->identity(), [this, index = chunk.x](ResourceAcquireResult value) {
                    slots_[index] = std::move(value);
                    --pending_;
                });
            if (!ticket.success()) {
                std::fprintf(stderr,
                    "ARP-TEXTURE-REQUEST %s\n",
                    ticket.diagnosticId ? ticket.diagnosticId : "");
                return false;
            }
        }
        // This CLI waits at a checkpoint, never in a render loop. A game
        // dispatches on its owner thread over successive frames instead.
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
        while (pending_) {
            if (std::chrono::steady_clock::now() >= deadline
                || !domain.dispatchFor(std::chrono::milliseconds(5), 32).success()) {
                std::fputs("ARP-TEXTURE-DISPATCH\n", stderr);
                return false;
            }
        }
        for (auto chunk : delta.allWantedChunks) {
            const auto& slot = slots_[chunk.x];
            const auto* texture = slot.lease.get<TextureResource>();
            if (!slot.result.success() || !slot.lease.ready() || !texture
                || texture->decodedRgba8.empty()) {
                std::fprintf(stderr,
                    "ARP-TEXTURE-LOAD %s %s\n",
                    entries_[chunk.x]->reference.id.c_str(),
                    slot.diagnostics.c_str());
                return false;
            }
        }
        loads_ += delta.load.size();
        keeps_ += delta.keep.size();
        resident_ = delta.allWantedChunks;
        peak_ = std::max(peak_, resident_.size());
        return true;
    }

    int run(ResourceDomain& domain)
    {
        const bool stream = grid_.chunkCountX == 3;
        if (!moveTo(domain, stream ? 16 : 8))
            return 1;
        const auto* first = slots_[0].lease.get<TextureResource>();
        const auto width = first->decodedWidth;
        const auto height = first->decodedHeight;
        const auto bytes = first->decodedRgba8.size();
        const bool srgb = first->decodedSrgb, alpha = first->alpha;
        if (stream && (!moveTo(domain, 32) || !moveTo(domain, 16)))
            return 1;
        if (!moveTo(domain, 64))
            return 1;
        if (!resident_.empty() || domain.close().status != ResourceAcquireStatus::Closed) {
            std::fputs("ARP-TEXTURE-RELEASE\n", stderr);
            return 1;
        }
        std::printf(
            "{\"width\":%u,\"height\":%u,\"rgbaBytes\":%zu,\"srgb\":%s,\"alpha\":%s,"
            "\"version\":\"%s\",\"loads\":%zu,\"keeps\":%zu,\"unloads\":%zu,\"peak\":%zu,\"released\":true}\n",
            width,
            height,
            bytes,
            srgb ? "true" : "false",
            alpha ? "true" : "false",
            entries_[0]->contentVersion.c_str(),
            loads_,
            keeps_,
            unloads_,
            peak_);
        return 0;
    }

private:
    Scene2DChunkGrid grid_;
    Scene2DStreamingPolicy policy_;
    std::array<const CookedResourceEntry*, 3> entries_{};
    std::array<ResourceAcquireResult, 3> slots_{};
    core::pmr::Vector<ChunkCoord> resident_;
    std::size_t pending_ = 0, loads_ = 0, keeps_ = 0, unloads_ = 0, peak_ = 0;
};
} // namespace

int wmain(int argc, wchar_t** argv)
try {
    const bool external = argc >= 3 && std::wstring_view(argv[1]) == L"--input";
    const int first = external ? 3 : 1;
    const bool stream = argc == first + 5 && std::wstring_view(argv[first]) == L"--stream";
    const bool material = argc == first + 2 && std::wstring_view(argv[first]) == L"--material";
    if (argc != first + 1 && !stream && !material) {
        std::fputs(
            "usage: arp_cooked_texture [--input directory] --catalog | --check-package | uuid | --material uuid | --stream budget left middle right\n",
            stderr);
        return 2;
    }
    std::size_t budget = 1;
    if (stream) {
        const auto value = core::FilePath::utf8(argv[first + 1]);
        const auto end = value.data() + value.size();
        const auto parsed = std::from_chars(value.data(), end, budget);
        if (parsed.ec != std::errc{} || parsed.ptr != end || !budget) {
            std::fputs("ARP-STREAM-BUDGET\n", stderr);
            return 2;
        }
    }
    const auto path = external ? std::filesystem::absolute(argv[2])
                               : std::filesystem::absolute(argv[0]).parent_path() / "assets";
    core::runtime::AsyncRuntime runtime({128, 2, 64, 32});
    CookedResourceLoader loader;
    auto plan = loader.plan(path, runtime, makePrefabCookedResourceCodecs());
    if (!plan.success) {
        std::fprintf(stderr, "ARP-TEXTURE-CATALOG %s\n", plan.diagnostics.c_str());
        return 1;
    }
    if (std::wstring_view(argv[first]) == L"--catalog")
        return describe(plan.catalog, false);
    const bool check = std::wstring_view(argv[first]) == L"--check-package";
    TextureWindow window(stream ? 3 : 1, budget);
    if (!material && !check && !window.bind(plan.catalog, argv + first + (stream ? 2 : 0)))
        return 1;
    ResourceManager manager;
    constexpr std::size_t imageBytes = 64u * 1024 * 1024;
    ResourceDomain domain(manager, runtime, {32, 32, 32, 4, {32, 32, imageBytes, imageBytes, 32}});
    const auto registered = loader.registerPlan(plan, domain);
    if (!registered.success) {
        std::fprintf(stderr, "ARP-TEXTURE-REGISTER %s\n", registered.diagnostics.c_str());
        return 1;
    }
    if (check)
        return checkPackage(domain, plan.catalog);
    if (material)
        return inspectMaterial(domain, plan.catalog, core::FilePath::utf8(argv[first + 1]));
    return window.run(domain);
} catch (const std::exception& error) {
    std::fprintf(stderr, "ARP-TEXTURE-LOAD %s\n", error.what());
    return 1;
}
