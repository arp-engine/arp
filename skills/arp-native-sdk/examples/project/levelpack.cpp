#include "levelpack.h"

#include "core/io/file_service.h"
#include "core/io/filesystem_path.h"
#include "core/io/mounted_file_backend.h"
#include "core/io/native_directory_file_backend.h"
#include "core/runtime/completion_queue.h"
#include "resource/internal_asset_package_loader.h"
#include "scene/main_scene_registry.h"

#include <chrono>
#include <string_view>

namespace {
using namespace arp;

// One request owns its completion state until the owner thread dispatches it.
struct LoadCompletion {
    unsigned calls = 0;
    resource::AssetPackageLoadResult result;

    static void finish(void* data, resource::AssetPackageLoadResult result) noexcept
    {
        auto& load = *static_cast<LoadCompletion*>(data);
        ++load.calls;
        load.result = std::move(result);
    }
};

bool loadAsync(const std::filesystem::path& root,
    const LevelPackage& schema,
    resource::ResourceManager& resources,
    std::wstring_view mode)
{
    using namespace core::io;
    core::runtime::CompletionQueue queue({4});
    // One read-only mount, one package request and at most one read at a time.
    NativeDirectoryFileBackendDesc local;
    local.rootPath = core::FilePath::utf8(root.parent_path());
    local.maxInFlight = 2;
    local.maxBytesInFlight = schema.limits.maxTotalFileBytes;
    local.maxPathBytes = 1024;
    local.ioChunkBytes = 16384;
    local.directoryBufferBytes = 4096;
    local.maxScanEntries = 32;
    local.maxScanNameBytes = 4096;
    MountedFileBackend mounts(
        {1, local.maxInFlight, local.maxBytesInFlight, 32, local.maxPathBytes});
    const auto mount = mounts.mount("game", core::makeShared<NativeDirectoryFileBackend>(local));
    if (!mount) {
        std::fputs("ARP-PACK-MOUNT\n", stderr);
        return false;
    }
    FileService files(queue, mounts);
    resource::InternalAssetPackageLoader loader(resources, files, queue);
    bool retry = mode == L"--cancel-retry";
    bool success = false;
    for (;;) {
        core::runtime::CancellationSource cancel;
        resource::AssetPackageLoadRequest request;
        request.directory = root.filename();
        request.origin = {FilePathScope::MountedResource, mount};
        request.codecs = schema.codecs;
        request.requiredClosurePath = "closure.yaml";
        request.budget = {schema.limits.maxFileBytes,
            schema.limits.maxResources,
            schema.limits.maxFiles,
            schema.limits.maxFileBytes,
            schema.limits.maxTotalFileBytes,
            schema.limits.maxDecodedBytes};
        request.cancellation = cancel.token();
        if (mode == L"--reject")
            request.budget.maxFileReads = 0;
        LoadCompletion pending;
        const auto status = loader.submit(std::move(request), {LoadCompletion::finish, &pending});
        if (status != FileIoStatus::Accepted) {
            std::fprintf(stderr,
                "ARP-PACK-REJECTED status=%u callbacks=%u\n",
                unsigned(status),
                pending.calls);
            break;
        }
        // Dispatch the initial plan first. Cancelling now precedes the first IO completion.
        queue.dispatch(1);
        if (retry)
            cancel.cancel();
        // This console host waits for work. A game dispatches a bounded batch per frame.
        using Clock = std::chrono::steady_clock;
        const auto deadline = Clock::now() + std::chrono::seconds(10);
        while (!pending.calls) {
            if (Clock::now() >= deadline)
                cancel.cancel();
            queue.waitUntil(Clock::now() + std::chrono::milliseconds(50));
            queue.dispatch(4);
        }
        const auto& result = pending.result;
        const auto& stats = result.telemetry;
        if (pending.calls != 1 || stats.completions != 1 || !resources.isOwnerThread()) {
            std::fputs("ARP-PACK-COMPLETION\n", stderr);
            break;
        }
        if (!result.resource.success || !stats.committed) {
            if (stats.committed || resources.recordSnapshot(schema.sceneId)
                || resources.recordSnapshot(schema.materialId)) {
                std::fputs("ARP-PACK-PARTIAL\n", stderr);
                break;
            }
            if (retry && result.fileStatus == FileIoStatus::Cancelled && stats.submittedReads) {
                std::puts("ARP-PACK-CANCELLED callbacks=1 committed=0 records=0");
                retry = false;
                continue;
            }
            std::fprintf(stderr,
                "ARP-PACK-ASYNC-FAILED callbacks=1 committed=0 records=0 %s %s\n",
                result.diagnosticId ? result.diagnosticId : "",
                result.resource.diagnostics.c_str());
            break;
        }
        if (retry || !stats.submittedReads) {
            std::fputs("ARP-PACK-COMPLETION\n", stderr);
            break;
        }
        std::printf("ARP-PACK-ASYNC callbacks=1 committed=1 reads=%llu\n",
            static_cast<unsigned long long>(stats.submittedReads));
        success = true;
        break;
    }
    files.shutdown();
    queue.shutdown();
    return success;
}

// A scene and its entire dependency graph are replaced together. Candidate and
// active resources may use the same UUIDs, so their managers must stay separate.
class Gallery final {
public:
    bool prepare(const std::filesystem::path& root,
        LevelPackage& schema,
        unsigned instance,
        std::wstring_view mode)
    {
        if (!mode.empty()) {
            if (!loadAsync(root, schema, resources, mode))
                return false;
        } else {
            const auto inspected =
                resource::AssetPackageClosureService(schema.codecs).inspect(root, schema.limits);
            if (!inspected.success || inspected.package.entries.size() != 2
                || inspected.package.closurePath != "closure.yaml") {
                std::fprintf(stderr, "ARP-PACK-CLOSURE %s\n", inspected.diagnostics.c_str());
                return false;
            }
            const auto loaded =
                resource::InternalAssetPackageReader().load(root, resources, schema.codecs);
            if (!loaded.success) {
                std::fprintf(stderr, "ARP-PACK-LOAD %s\n", loaded.diagnostics.c_str());
                return false;
            }
        }
        const auto entry = resources.find<scene::SceneAssetResource>(schema.sceneId);
        room = core::makeUnique<scene::Scene>("Gallery", scene::SceneId::fromValue(instance));
        if (!entry.ready()
            || !entry.get()->restoreRuntimeRoot(
                *room, resources, *schema.factory, schema.diagnostic)) {
            std::fprintf(stderr, "ARP-PACK-RESTORE %s\n", schema.diagnostic.c_str());
            return false;
        }

        return true;
    }

    bool readFinish(const LevelPackage& schema, float& value)
    {
        scene::GameObject* pedestal = nullptr;
        for (const auto& object : room->objects()) {
            if (object->name() != "Pedestal")
                continue;
            if (pedestal) {
                std::fputs("ARP-PACK-BINDING duplicate Pedestal\n", stderr);
                return false;
            }
            pedestal = object.get();
        }
        auto* mesh = pedestal && pedestal->activeInHierarchy()
            ? pedestal->getComponent<scene3d::MeshComponent>()
            : nullptr;
        if (!mesh || mesh->materialResourceId() != schema.materialId) {
            std::fputs("ARP-PACK-BINDING\n", stderr);
            return false;
        }
        const auto finish = resources.find<resource::MaterialResource>(mesh->materialResourceId());
        if (!finish.ready()) {
            std::fputs("ARP-PACK-MATERIAL\n", stderr);
            return false;
        }

        value = finish.get()->roughnessFactor;
        return true;
    }

    bool retire(const LevelPackage& schema)
    {
        // No consumers may outlive the old runtime scene. Unload the parent first.
        const auto oldScene = resources.find<scene::SceneAssetResource>(schema.sceneId);
        const auto oldFinish = resources.find<resource::MaterialResource>(schema.materialId);
        room.reset();
        return resources.unload(schema.sceneId).success && !oldScene.ready() && oldFinish.ready()
            && resources.unload(schema.materialId).success && !oldFinish.ready();
    }

    scene::Scene& runtime() { return *room; }

private:
    resource::ResourceManager resources;
    core::UniquePtr<scene::Scene> room;
};

int updateGallery(Gallery& current, LevelPackage& schema, const std::filesystem::path& path)
{
    Gallery next;
    scene::MainSceneRegistry registry;
    const scene::SceneUpdateOptions first{0.25f, 0, 17, 64};
    const scene::SceneUpdateOptions second{0.25f, 1, 17, 64};
    float before, after;
    if (!registry.registerScene(current.runtime()) || !registry.active()->update(first).ok()
        || !current.readFinish(schema, before))
        return 1;
    const auto generation = registry.generation();
    const auto oldRoot = current.runtime().nativeReflectionObject();
    if (!next.prepare(path, schema, 2, L"--async") || !next.readFinish(schema, after)) {
        // Verify the original binding and update it again after rejecting the candidate.
        float retained;
        if (registry.active() != &current.runtime() || registry.pending()
            || registry.generation() != generation || !oldRoot.native_reference_alive()
            || !registry.active()->update(second).ok() || !current.readFinish(schema, retained)
            || retained != before)
            return 1;
        std::fprintf(stderr,
            "ARP-PACK-RETAINED roughness=%g generation=%llu\n",
            retained,
            static_cast<unsigned long long>(registry.generation()));
        return 2;
    }
    if (!registry.registerScene(next.runtime()) || !registry.request(next.runtime())
        || registry.active() != &current.runtime() || !registry.commit()
        || registry.active() != &next.runtime() || !registry.unregisterScene(current.runtime())) {
        std::fputs("ARP-PACK-SWITCH\n", stderr);
        return 1;
    }
    if (!current.retire(schema) || oldRoot.native_reference_alive()) {
        std::fputs("ARP-PACK-RETIRE\n", stderr);
        return 1;
    }
    float active;
    if (!registry.active()->update(second).ok() || !next.readFinish(schema, active)
        || active != after)
        return 1;
    std::printf("ARP-PACK-UPDATED from=%g to=%g generation=%llu released=2\n",
        before,
        active,
        static_cast<unsigned long long>(registry.generation()));
    return 0;
}
} // namespace

int wmain(int argc, wchar_t** argv)
{
    const std::wstring_view mode = argc > 1 ? argv[1] : L"";
    const bool update = argc == 3 && mode == L"--update" && *argv[2];
    if (argc != 1 && !update
        && (argc != 2
            || (mode != L"--async" && mode != L"--cancel-retry" && mode != L"--reject"))) {
        std::fputs("ARP-PACK-ARGS expected --async, --cancel-retry, --reject or --update PACKAGE\n",
            stderr);
        return 2;
    }
    LevelPackage schema;
    if (!schema.initialize()) {
        std::fprintf(stderr, "ARP-PACK-SCHEMA %s\n", schema.diagnostic.c_str());
        return 1;
    }
    const auto root = std::filesystem::absolute(argv[0]).parent_path() / "Gallery.arpkg";

    Gallery current;
    if (!current.prepare(root, schema, 1, update ? L"" : mode))
        return 1;
    if (update)
        return updateGallery(current, schema, std::filesystem::absolute(argv[2]));
    float roughness;
    if (!current.readFinish(schema, roughness))
        return 1;
    std::printf("ARP-LEVELPACK-READY entries=2 roughness=%g\n", roughness);
    return 0;
}
