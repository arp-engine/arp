#include "2d/scene_component_persistence.h"
#include "core/encoding/yaml_contract.h"
#include "core/hash/sha256.h"
#include "core/io/artifact_path.h"
#include "core/io/blocking_file_reader.h"
#include "core/io/filesystem_path.h"
#include "core/time/game_clock.h"
#include "resource/asset_package_closure.h"
#include "resource/asset_package_payload.h"
#include "resource/internal_asset_package.h"
#include "scene/scene_asset_package.h"
#include "scene/scene_asset_resource.h"
#include "scene/scene_component_persistence.h"
#include "scene/script_component_persistence.h"
#include "scene/script_world_bindings.h"
#include "session_windows.h"
#include "tile_room/room_checkpoint.h"
#include "window2d.h"

#include <cstdio>
#include <filesystem>
#include <string_view>

namespace {
using namespace arp;

enum class RunMode { Check, Headless, Window, SmokeWindow };

class PlayerApplication final {
public:
    int start(const std::filesystem::path& boot,
        RunMode mode,
        const player::WindowsSession& session,
        const std::filesystem::path& saveDir) const
    {
        using Y = core::YamlContract;
        try {
            const auto source = read(boot, maxBootBytes);
            if (source.status != core::io::FileIoStatus::Success)
                return fail("PLAYER-BOOT-READ");
            const auto data = Y::parseSingleDocument(bytes(source));
            Y::onlyKeys(data,
                {"type",
                    "contractVersion",
                    "applicationId",
                    "engineContract",
                    "entryScene",
                    "presentation",
                    "execution",
                    "scriptModules",
                    "scenePackage",
                    "world",
                    "window"});
            if (Y::text(data, "type") != "arp.player-boot"
                || Y::uint32(data, "contractVersion") != 1
                || Y::text(data, "engineContract") != "arp.scene-asset/2")
                return fail("PLAYER-BOOT-VERSION");
            const auto presentation = Y::text(data, "presentation");
            const bool windowMode = mode == RunMode::Window || mode == RunMode::SmokeWindow;
            if ((presentation != "HeadlessValidation" && presentation != "Window2D")
                || (mode != RunMode::Check && windowMode != (presentation == "Window2D"))
                || Y::text(data, "execution") != "Interpreter"
                || Y::sequence(data, "scriptModules").size() > 1)
                return fail("PLAYER-BOOT-PROFILE-UNSUPPORTED");
            const auto app = Y::text(data, "applicationId");
            const auto scene = Y::text(data, "entryScene");
            if (!resource::isResourceUuid(app) || !resource::isResourceUuid(scene))
                return fail("PLAYER-BOOT-IDENTITY");

            const auto& package = Y::required(data, "scenePackage");
            Y::onlyKeys(package, {"path", "manifestSha256", "maxMetadataBytes"});
            const auto path = Y::text(package, "path");
            const auto digest = Y::text(package, "manifestSha256");
            const auto budget = Y::uint64(Y::required(package, "maxMetadataBytes"));
            if (!budget || budget > maxMetadataBytes || !core::Sha256::isHexDigest(digest))
                return fail("PLAYER-BOOT-PACKAGE-CONTRACT");
            if (!core::FilePath::isSafeRelativePath(path) || path.find('\0') != path.npos)
                return fail("PLAYER-BOOT-PACKAGE-PATH");
            std::error_code error;
            const auto root = std::filesystem::canonical(boot.parent_path(), error);
            if (error)
                return fail("PLAYER-BOOT-PACKAGE-PATH");
            const auto directory = std::filesystem::canonical(
                root / std::filesystem::u8path(path.begin(), path.end()), error);
            if (error || !core::FilePath::contains(root, directory))
                return fail("PLAYER-BOOT-PACKAGE-PATH");
            const auto manifest =
                std::filesystem::canonical(directory / "manifest.arpkg.yaml", error);
            if (error || !core::FilePath::contains(directory, manifest))
                return fail("PLAYER-BOOT-PACKAGE-MANIFEST");
            const auto inventory = read(manifest, budget);
            if (inventory.status != core::io::FileIoStatus::Success
                || !core::Sha256::matchesHexDigest(bytes(inventory), digest))
                return fail("PLAYER-BOOT-PACKAGE-FINGERPRINT");

            const auto loaded = resource::InternalAssetPackageReader{}.read(
                directory, static_cast<std::size_t>(budget), 1);
            if (!loaded.success || loaded.package.closurePath.empty()
                || loaded.package.entries.size() != 1)
                return fail("PLAYER-BOOT-PACKAGE-INVENTORY");
            const auto& entry = loaded.package.entries.front();
            if (entry.resourceId != scene || entry.resourceType != "SceneAssetResource")
                return fail("PLAYER-BOOT-ENTRY-SCENE");
            if (mode == RunMode::Check) {
                std::puts("PLAYER-BOOT-PREFLIGHT-PASSED");
                return 0;
            }
            examples::RoomCheckpoint slot;
            if (!saveDir.empty()) {
                if (!windowMode || !data.contains("window")
                    || !Y::required(data, "window").contains("tileRoom")
                    || !Y::required(Y::required(data, "window"), "tileRoom").contains("portal"))
                    return fail("PLAYER-SAVE-UNSUPPORTED");
                if (!slot.open(saveDir, bytes(source)))
                    return fail("PLAYER-SAVE-OPEN");
            }
            const int result = validateRuntime(root,
                directory,
                scene,
                digest,
                budget,
                Y::required(data, "world"),
                Y::sequence(data, "scriptModules"),
                windowMode ? &Y::required(data, "window") : nullptr,
                mode == RunMode::SmokeWindow,
                session,
                saveDir.empty() ? nullptr : &slot);
            if (!saveDir.empty() && !slot.finish())
                return fail("PLAYER-SAVE-FINISH");
            return result;
        } catch (...) {
            return fail("PLAYER-BOOT-SCHEMA");
        }
    }

private:
    static constexpr std::uint64_t maxBootBytes = 64 * 1024;
    static constexpr std::uint64_t maxMetadataBytes = 1024 * 1024;

    static int validateRuntime(const std::filesystem::path& root,
        const std::filesystem::path& directory,
        const core::pmr::String& sceneId,
        const core::pmr::String& manifestDigest,
        std::uint64_t manifestBytes,
        const core::YamlContract::Node& world,
        const core::YamlContract::Node& modules,
        const core::YamlContract::Node* windowConfig,
        bool smokeWindow,
        const player::WindowsSession& session,
        examples::RoomCheckpoint* slot)
    {
        using Y = core::YamlContract;
        Y::onlyKeys(world,
            {"fixedStepSeconds",
                "maxObjects",
                "maxComponents",
                "maxPackageFiles",
                "maxPackageFileBytes",
                "maxPackageBytes",
                "maxDecodedBytes"});
        const auto fixedStep = Y::number(world, "fixedStepSeconds");
        const auto objects = Y::uint32(world, "maxObjects");
        const auto components = Y::uint32(world, "maxComponents");
        const auto files = Y::uint32(world, "maxPackageFiles");
        const auto fileBytes = Y::uint32(world, "maxPackageFileBytes");
        const auto totalBytes = Y::uint32(world, "maxPackageBytes");
        const auto decodedBytes = Y::uint32(world, "maxDecodedBytes");
        if (!(fixedStep > 0 && fixedStep <= 1.0) || !objects || objects > 4096 || !components
            || components > 4096 || !files || files > 64 || !fileBytes || !totalBytes
            || !decodedBytes || fileBytes > totalBytes || totalBytes > 16 * 1024 * 1024
            || decodedBytes > 16 * 1024 * 1024)
            return fail("PLAYER-WORLD-BUDGET");

        resource::ResourceManager resources;
        auto factory = core::makeShared<scene::SceneComponentFactory>();
        auto codecs = core::makeShared<resource::AssetPackageCodecRegistry>(2);
        core::pmr::String diagnostic;
        script::ScriptPluginRuntimeScope scriptScope;
        scene::MainSceneRegistry sceneRegistry;
        auto runtime = core::makeUnique<scene::Scene>();
        runtime->configureObjectCapacity(objects);
        if (!scene::registerScenePersistence(*factory))
            return fail("PLAYER-WORLD-CODECS");
        player::Window2D window;
        if (windowConfig
            && (!scene2d::registerSpritePersistence(*factory)
                || !window.prepare(root, *windowConfig, resources)))
            return fail("PLAYER-WINDOW2D-CONTRACT");
        if (windowConfig)
            runtime->setComponentFactory([factory](auto&, const auto& type) {
                return factory->create(type);
            });
        if (!modules.empty()
            && !installScript(
                root, *modules.begin(), *runtime, sceneRegistry, scriptScope, *factory))
            return 1;
        if (!scene::registerSceneAssetPackageCodecs(*codecs, factory, diagnostic)
            || !codecs->freeze(diagnostic))
            return fail("PLAYER-WORLD-CODECS");
        const resource::AssetPackageClosureBudget closureBudget{
            1, files, fileBytes, totalBytes, decodedBytes};
        const resource::AssetPackageClosureService closure(codecs);
        const auto inventory = closure.inspect(directory, closureBudget);
        if (!inventory.success) {
            std::fprintf(stderr, "PLAYER-WORLD-CLOSURE %s\n", inventory.diagnostics.c_str());
            return 1;
        }
        resource::ResourceSourceSet snapshot;
        const auto acquire = [&](const core::pmr::String& name,
                                 std::uint64_t maximum,
                                 const core::pmr::String* digest = nullptr) {
            std::error_code error;
            const auto path = std::filesystem::canonical(
                directory / std::filesystem::u8path(name.begin(), name.end()), error);
            if (error || !core::FilePath::contains(directory, path))
                return false;
            auto input = read(path, maximum);
            if (input.status != core::io::FileIoStatus::Success
                || (digest && !core::Sha256::matchesHexDigest(bytes(input), *digest)))
                return false;
            resource::ResourceSourceBuffer source;
            source.pathScope = core::io::FilePathScope::HostFilesystem;
            source.path = core::FilePath::utf8(directory / std::filesystem::u8path(name));
            source.bytes = std::move(input.bytes);
            return snapshot.add(std::move(source));
        };
        if (!acquire("manifest.arpkg.yaml", manifestBytes, &manifestDigest)
            || !acquire(inventory.package.closurePath, maxMetadataBytes))
            return fail("PLAYER-WORLD-SNAPSHOT-METADATA");
        for (const auto& entry : inventory.package.entries)
            if (!acquire(entry.envelopePath, maxMetadataBytes))
                return fail("PLAYER-WORLD-SNAPSHOT-RESOURCE");
        for (const auto& file : inventory.files)
            if (!acquire(file.path, std::max<std::size_t>(1, file.byteCount)))
                return fail("PLAYER-WORLD-SNAPSHOT-RESOURCE");
        resource::AssetPackageSourceContext context;
        context.resources.sources = &snapshot;
        context.resources.requirePreloadedSources = true;
        context.resources.maxDecodedBytes = decodedBytes;
        if (!closure.inspectSources(directory, context, closureBudget).success)
            return fail("PLAYER-WORLD-SNAPSHOT-CHANGED");
        resource::ResourceBudgetConfig budget;
        budget.maxGraphNodes = 1;
        budget.maxDecodedBytes = decodedBytes;
        resources.setBudgetConfig(budget);
        if (!resource::InternalAssetPackageReader{}
                .loadSources(directory, resources, context, manifestBytes, 1, codecs)
                .success)
            return fail("PLAYER-WORLD-RESOURCE-UNAVAILABLE");
        const auto entry = resources.find<scene::SceneAssetResource>(sceneId);
        if (!entry.ready())
            return fail("PLAYER-WORLD-ENTRY-UNAVAILABLE");
        if (!entry.get()->restoreRuntimeRoot(*runtime, resources, *factory, diagnostic)) {
            std::fprintf(stderr, "PLAYER-WORLD-INSTANTIATE %s\n", diagnostic.c_str());
            return 1;
        }
        if (windowConfig)
            return window.run(*runtime,
                *factory,
                resources,
                fixedStep,
                objects,
                components,
                smokeWindow,
                session,
                slot);
        core::GameClock clock(fixedStep, 1);
        core::FixedStepFrame timing;
        if (!clock.advance(fixedStep, timing) || timing.steps != 1)
            return fail("PLAYER-WORLD-CLOCK");
        const auto delta = static_cast<float>(timing.stepSeconds);
        const scene::SceneUpdateOptions update{delta, clock.ticks(), objects, components, delta};
        if (!runtime->fixedUpdate(update).ok() || !runtime->update(update).ok())
            return fail("PLAYER-WORLD-TICK");
        const auto restoredObjects = runtime->objects().size();
        std::printf("scene: %s\n", runtime->name().c_str());
        runtime.reset();
        std::printf("PLAYER-HEADLESS-VALIDATED ticks=1 objects=%zu\n", restoredObjects);
        return 0;
    }

    static bool installScript(const std::filesystem::path& root,
        const core::YamlContract::Node& config,
        scene::Scene& runtime,
        scene::MainSceneRegistry& sceneRegistry,
        script::ScriptPluginRuntimeScope& scope,
        scene::SceneComponentFactory& factory)
    {
        using Y = core::YamlContract;
        const auto reject = [](const char* diagnostic) {
            fail(diagnostic);
            return false;
        };
        Y::onlyKeys(config,
            {"id",
                "resourceId",
                "schemaVersion",
                "source",
                "sha256",
                "maxSourceBytes",
                "maxInstances",
                "execution"});
        const auto id = Y::text(config, "id");
        const auto resourceId = Y::text(config, "resourceId");
        const auto schema = Y::uint32(config, "schemaVersion");
        const auto file = Y::text(config, "source");
        const auto digest = Y::text(config, "sha256");
        const auto maxSource = Y::uint32(config, "maxSourceBytes");
        const auto instances = Y::uint32(config, "maxInstances");
        if (!core::isFlatArtifactFilename(id) || !resource::isResourceUuid(resourceId) || !schema
            || !core::FilePath::isSafeRelativePath(file) || file.find('\0') != file.npos
            || !core::Sha256::isHexDigest(digest) || !maxSource || maxSource > 1024 * 1024
            || !instances || instances > 4096)
            return reject("PLAYER-SCRIPT-CONTRACT");
        const auto& limits = Y::required(config, "execution");
        Y::onlyKeys(limits,
            {"instructionLimit",
                "recursionLimit",
                "maxFrameValues",
                "maxContainerValues",
                "maxCallArguments",
                "maxContinuationFrames",
                "maxMemoryBytes"});
        script::AotExecutionBudgetV5 budget;
        budget.instructionLimit = Y::uint64(Y::required(limits, "instructionLimit"));
        budget.recursionLimit = Y::uint32(limits, "recursionLimit");
        budget.maxFrameValues = Y::uint32(limits, "maxFrameValues");
        budget.maxContainerValues = Y::uint32(limits, "maxContainerValues");
        budget.maxCallArguments = Y::uint32(limits, "maxCallArguments");
        budget.maxContinuationFrames = Y::uint32(limits, "maxContinuationFrames");
        budget.maxMemoryBytes = Y::uint64(Y::required(limits, "maxMemoryBytes"));
        if (!budget.instructionLimit || budget.instructionLimit > 1000000 || !budget.recursionLimit
            || budget.recursionLimit > 128 || !budget.maxFrameValues || budget.maxFrameValues > 4096
            || !budget.maxContainerValues || budget.maxContainerValues > 65536
            || !budget.maxCallArguments || budget.maxCallArguments > 1024
            || !budget.maxContinuationFrames || budget.maxContinuationFrames > 1024
            || !budget.maxMemoryBytes || budget.maxMemoryBytes > 16 * 1024 * 1024)
            return reject("PLAYER-SCRIPT-BUDGET");
        std::error_code error;
        const auto path = std::filesystem::canonical(
            root / std::filesystem::u8path(file.begin(), file.end()), error);
        if (error || !core::FilePath::contains(root, path))
            return reject("PLAYER-SCRIPT-PATH");
        const auto source = read(path, maxSource);
        if (source.status != core::io::FileIoStatus::Success
            || !core::Sha256::matchesHexDigest(bytes(source), digest))
            return reject("PLAYER-SCRIPT-FINGERPRINT");
        if (!scene::ScriptWorldBindings::install(scope, runtime, sceneRegistry))
            return reject("PLAYER-SCRIPT-PLUGINS");
        auto module = core::makeShared<script::ScriptComponentModule>();
        if (!module->load(core::pmr::String(bytes(source)),
                id,
                resourceId,
                schema,
                scope.modules(),
                {"arp_scene"},
                budget,
                instances)) {
            std::fprintf(stderr, "PLAYER-SCRIPT-COMPILE %s\n", module->diagnostic().c_str());
            return false;
        }
        if (!script::registerScriptComponentPersistence(factory, std::move(module)))
            return reject("PLAYER-SCRIPT-PERSISTENCE");
        return true;
    }

    static int fail(const char* diagnostic)
    {
        std::fprintf(stderr, "%s\n", diagnostic);
        return 1;
    }

    static core::io::FileReadResult read(const std::filesystem::path& path, std::uint64_t maxBytes)
    {
        core::io::FileReadRequest request;
        request.contractVersion = 1;
        request.pathScope = core::io::FilePathScope::HostFilesystem;
        request.path = core::FilePath::utf8(path);
        request.maxBytes = maxBytes;
        return core::io::BlockingFileReader{}.read(request);
    }

    static core::StringView bytes(const core::io::FileReadResult& result)
    {
        if (result.bytes.empty())
            return {};
        return {reinterpret_cast<const char*>(result.bytes.data()), result.bytes.size()};
    }
};
} // namespace

#ifdef _WIN32
int wmain(int argc, wchar_t** argv)
{
    const bool embedded = argc == 6 && std::wstring_view(argv[3]) == L"--session-v1";
    const bool save = argc == 5 && std::wstring_view(argv[3]) == L"--save-dir";
    const auto option =
        argc == 3 || embedded || save ? std::wstring_view(argv[1]) : std::wstring_view{};
    const bool check = option == L"--check-boot";
    const bool runHeadless = option == L"--run-headless";
    const bool runWindow = option == L"--run-window";
    const bool smokeWindow = option == L"--smoke-window";
#endif
    if ((!check && !runHeadless && !runWindow && !smokeWindow)
        || (save
            && (!(runWindow || smokeWindow) || !std::filesystem::path(argv[4]).is_absolute()))) {
        std::fputs(
            "Usage: arp_player (--check-boot|--run-headless|--run-window|--smoke-window) <absolute-boot.arp.yaml> [--save-dir <absolute-directory>]\n",
            stderr);
        return 2;
    }
    const std::filesystem::path path(argv[2]);
    if (!path.is_absolute()) {
        std::fputs("PLAYER-BOOT-PATH\n", stderr);
        return 2;
    }
    const auto mode = check ? RunMode::Check
        : runHeadless       ? RunMode::Headless
        : smokeWindow       ? RunMode::SmokeWindow
                            : RunMode::Window;
    arp::player::WindowsSession session;
    if (embedded) {
        const auto parseHandle = [](const wchar_t* text) -> std::uintptr_t {
            if (!*text || std::any_of(text, text + std::wcslen(text), [](wchar_t c) {
                    return c < L'0' || c > L'9';
                }))
                return 0;
            errno = 0;
            const auto handle = std::wcstoull(text, nullptr, 10);
            return !errno && handle <= UINTPTR_MAX ? static_cast<std::uintptr_t>(handle) : 0;
        };
        session = arp::player::WindowsSession(parseHandle(argv[4]), parseHandle(argv[5]));
        if (!runWindow || !session.valid()) {
            std::fputs("PLAYER-WINDOW2D-SESSION-CONTRACT\n", stderr);
            return 2;
        }
    }
    return PlayerApplication{}.start(path, mode, session, save ? argv[4] : L"");
}
