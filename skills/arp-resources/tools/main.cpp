#include "core/algorithm/dependency_order.h"
#include "core/io/filesystem_path.h"
#include "resource/internal_asset_package.h"

#include <cstdio>
#include <string_view>

namespace {
using namespace arp;

class PackageInspection final {
public:
    static int run(const std::filesystem::path& package, std::string_view id)
    {
        if (!resource::isResourceUuid(id))
            return reject("ARP-PACKAGE-RESOURCE-ID");
        resource::ResourceManager manager;
        const resource::InternalAssetPackageReader reader;
        const auto load = reader.load(package, manager);
        if (!load.success)
            return reject(load.diagnostics.c_str());
        const auto* ready = manager.recordSnapshot(id);
        if (!ready || ready->state != resource::ResourceState::Ready)
            return reject("ARP-PACKAGE-RESOURCE-NOT-READY");
        const auto generation = ready->generation;
        const auto inventory = reader.read(package);
        if (!inventory.success)
            return reject(inventory.diagnostics.c_str());
        const auto& entries = inventory.package.entries;
        core::pmr::UnorderedMap<core::StringView, std::size_t> indices;
        for (std::size_t index = 0; index < entries.size(); ++index)
            indices.emplace(entries[index].resourceId, index);
        core::DependencyOrder::Dependencies dependencies(entries.size());
        for (std::size_t index = 0; index < entries.size(); ++index) {
            for (const auto& dependency : entries[index].dependencies) {
                const auto found = indices.find(dependency.id);
                if (found == indices.end())
                    return reject("ARP-PACKAGE-DEPENDENCY-NOT-PRESENT");
                dependencies[index].push_back(found->second);
            }
        }
        core::pmr::Vector<std::size_t> order;
        if (!core::DependencyOrder::resolve(dependencies, order))
            return reject("ARP-PACKAGE-DEPENDENCY-ORDER");
        for (auto it = order.rbegin(); it != order.rend(); ++it) {
            const auto unload = manager.unload(entries[*it].resourceId);
            if (!unload.success)
                return reject(unload.diagnostics.c_str());
        }
        const auto* unloaded = manager.recordSnapshot(id);
        if (!unloaded || unloaded->state != resource::ResourceState::Unloaded)
            return reject("ARP-PACKAGE-RESOURCE-NOT-UNLOADED");
        const auto reload = reader.load(package, manager);
        if (!reload.success)
            return reject(reload.diagnostics.c_str());
        const auto* reloaded = manager.recordSnapshot(id);
        if (!reloaded || reloaded->state != resource::ResourceState::Ready
            || reloaded->generation <= generation)
            return reject("ARP-PACKAGE-RESOURCE-GENERATION");
        std::printf("{\"initialGeneration\":%llu,\"reloadedGeneration\":%llu,"
                    "\"state\":\"Ready\",\"dependencyCount\":%zu}\n",
            static_cast<unsigned long long>(generation),
            static_cast<unsigned long long>(reloaded->generation),
            reloaded->dependencies.size());
        return 0;
    }

private:
    static int reject(const char* diagnostic)
    {
        std::fputs(diagnostic, stderr);
        std::fputc('\n', stderr);
        return 1;
    }
};
} // namespace

int wmain(int argc, wchar_t** argv)
{
    if (argc != 3) {
        std::fputs("Usage: arp_package_inspect <package-directory> <resource-uuid>\n", stderr);
        return 2;
    }
    return PackageInspection::run(argv[1], arp::core::FilePath::utf8(argv[2]));
}
