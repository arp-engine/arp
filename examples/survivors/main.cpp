#include "../common/native_startup_files.h"
#include "../common/native_startup_wait.h"
#include "../common/null_smoke_shader_package.h"
#include "2d/camera_2d.h"
#include "2d/scene_component_persistence.h"
#include "content_source_task.h"
#include "core/diagnostics/diagnostic_error.h"
#include "core/diagnostics/frame_time_statistics.h"
#include "core/hash/sha256.h"
#include "core/io/filesystem_path.h"
#include "core/io/memory_file_backend.h"
#include "game.h"
#include "gameplay_source_task.h"
#include "platform/render_system.h"
#include "platform/renderdoc_capture_scope.h"
#include "record_session.h"
#include "render_session.h"
#include "renderer/scene_2d_pipeline.h"
#include "resource/asset_package_closure.h"
#include "resource/asset_package_payload.h"
#include "resource/sealed_asset_sources.h"
#include "rhi/backends/null/null_backend.h"
#include "scene/scene_asset_package.h"
#include "scene/scene_component_persistence.h"
#include "shader_source_task.h"
#include "tests/fixtures/null_hidden_frame_fixture.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <thread>

namespace {
using arp::resource::SealedAssetSources;
constexpr SealedAssetSources::Budget bundleBudget{64 * 1024, 64, 4 * 1024 * 1024, 24 * 1024 * 1024};

void useSealedSources(arp::examples::NativeStartupFileDesc& desc,
    const SealedAssetSources* bundle,
    std::string_view prefix)
{
    if (!bundle)
        return;
    using namespace arp::core;
    auto backend = makeShared<io::MemoryFileBackend>(io::MemoryFileBackendDesc{
        bundleBudget.files, bundleBudget.totalBytes, 1, desc.maxFileBytes, 512});
    pmr::Vector<std::string_view> directories;
    const auto& sources = bundle->sources();
    for (std::size_t index = 0; index < sources.size(); ++index) {
        const auto& source = *sources.sourceAt(index);
        const std::string_view bound(source.path);
        if (bound.substr(0, prefix.size()) != prefix)
            continue;
        const auto path = bound.substr(prefix.size());
        for (auto separator = path.find('/'); separator != path.npos;
            separator = path.find('/', separator + 1)) {
            const auto directory = path.substr(0, separator);
            if (std::find(directories.begin(), directories.end(), directory) != directories.end())
                continue;
            if (backend->registerDirectory(directory) != io::FileIoStatus::Success)
                throw DiagnosticError(backend->diagnostic());
            directories.push_back(directory);
        }
        if (backend->registerFile(path, source.bytes.data(), source.bytes.size())
            != io::FileIoStatus::Success)
            throw DiagnosticError(backend->diagnostic());
    }
    desc.directory.clear();
    desc.source = arp::examples::NativeStartupSource::Sealed;
    desc.sealedBackend = std::move(backend);
}

arp::resource::ResourceHandle<arp::scene::SceneAssetResource> loadPublishedScene(
    const SealedAssetSources& bundle, arp::resource::ResourceManager& resources)
{
    using namespace arp;
    const std::filesystem::path directory = "scene";
    auto factory = core::makeShared<scene::SceneComponentFactory>();
    auto codecs = core::makeShared<resource::AssetPackageCodecRegistry>(2);
    core::pmr::String diagnostic;
    if (!scene::initializeSceneAuthoringReflection() || !scene::registerScenePersistence(*factory)
        || !scene2d::registerSpritePersistence(*factory)
        || !scene::registerSceneAssetPackageCodecs(*codecs, factory, diagnostic)
        || !codecs->freeze(diagnostic))
        throw core::DiagnosticError("ARP-SURVIVORS-SCENE-CODECS");
    resource::AssetPackageSourceContext context;
    context.resources.sources = &bundle.sources();
    context.resources.requirePreloadedSources = true;
    context.resources.maxDecodedBytes = bundleBudget.fileBytes;
    const auto closing = resource::AssetPackageClosureService(codecs).inspectSources(directory,
        context,
        {1,
            bundleBudget.files,
            bundleBudget.fileBytes,
            bundleBudget.totalBytes,
            bundleBudget.fileBytes});
    core::requireSuccessfulResult(closing, "ARP-SURVIVORS-SCENE-CLOSURE");
    if (closing.package.entries.size() != 1
        || closing.package.entries.front().resourceType != "SceneAssetResource")
        throw core::DiagnosticError("ARP-SURVIVORS-SCENE-ENTRY");
    const auto result = resource::InternalAssetPackageReader{}.loadSources(
        directory, resources, context, bundleBudget.metadataBytes, 1, codecs);
    core::requireSuccessfulResult(result, "ARP-SURVIVORS-SCENE-LOAD");
    const auto& entry = closing.package.entries.front();
    std::printf("authoredScene: %s\n", entry.resourceId.c_str());
    return resources.find<scene::SceneAssetResource>(entry.resourceId);
}

bool prepareGameplay(const arp::core::pmr::String& root,
    bool remote,
    std::string_view url,
    arp::survivors::GameConfig& config,
    arp::survivors::Rules& rules,
    arp::core::pmr::String& diagnostic,
    const SealedAssetSources* bundle)
try {
    using namespace arp;
    examples::NativeStartupFileDesc desc;
    desc.source =
        remote ? examples::NativeStartupSource::Http : examples::NativeStartupSource::Directory;
    if (remote)
        desc.baseUrl = url;
    else
        desc.directory = std::filesystem::path(root.c_str());
    desc.mountName = "survivors-gameplay";
    desc.maxFileBytes = survivors::GameplayTextLimits::maxSourceBytes;
    useSealedSources(desc, bundle, "assets/");
    examples::NativeStartupFiles startup(std::move(desc),
        {"SURVIVORS-GAMEPLAY-SOURCE-CONFIG",
            "SURVIVORS-GAMEPLAY-SOURCE-MOUNT",
            "SURVIVORS-GAMEPLAY-SOURCE-RUNTIME"});
    auto& runtime = startup.runtime();
    survivors::GameplaySourceTask task(
        runtime.fileService(), runtime.completionQueue(), startup.mount());
    if (!examples::waitForNativeStartup(startup,
            task,
            std::chrono::seconds(20),
            {"SURVIVORS-GAMEPLAY-STARTUP-TIMEOUT",
                "SURVIVORS-GAMEPLAY-STARTUP-DISPATCH",
                "SURVIVORS-GAMEPLAY-STARTUP-NOT-RETIRED"},
            diagnostic))
        return false;
    const auto prepared = task.preparation();
    if (!prepared) {
        diagnostic = "SURVIVORS-GAMEPLAY-STARTUP-NOT-RETIRED";
        return false;
    }
    // Source owners survive IO shutdown. The game only receives decoded
    // configuration and the original ordered text, before any GPU creation.
    config = prepared->config;
    rules = prepared->rules;
    const auto sourceHash = core::Sha256::hexDigest(core::StringView(rules.source()));
    const auto configHash = core::Sha256::hexDigest(core::StringView(rules.configYaml()));
    std::printf(
        "gameplaySource: %s\ngameplayReads: %llu\ngameplayIoRetired: true\ngameplayScriptSha256: %s\ngameplayConfigSha256: %s\n",
        bundle       ? "SealedBundle"
            : remote ? "HTTP"
                     : "NativeDirectory",
        static_cast<unsigned long long>(task.readCount()),
        sourceHash.c_str(),
        configHash.c_str());
    return true;
} catch (const std::exception& error) {
    diagnostic = error.what();
    return false;
} catch (...) {
    diagnostic = "SURVIVORS-GAMEPLAY-STARTUP-EXCEPTION";
    return false;
}

arp::core::SharedPtr<arp::survivors::PreparedContent> prepareContent(
    const arp::core::pmr::String& root,
    bool remote,
    std::string_view url,
    const arp::survivors::GameConfig& config,
    arp::core::pmr::String& diagnostic,
    const SealedAssetSources* bundle)
try {
    using namespace arp;
    examples::NativeStartupFileDesc desc;
    desc.source =
        remote ? examples::NativeStartupSource::Http : examples::NativeStartupSource::Directory;
    if (remote)
        desc.baseUrl = url;
    else
        desc.directory = std::filesystem::path(root.c_str());
    desc.mountName = "survivors-content";
    desc.maxFileBytes = survivors::ContentSourceTask::maxSourceFileBytes;
    useSealedSources(desc, bundle, "assets/");
    examples::NativeStartupFiles files(std::move(desc),
        {"SURVIVORS-CONTENT-SOURCE-CONFIG",
            "SURVIVORS-CONTENT-SOURCE-MOUNT",
            "SURVIVORS-CONTENT-SOURCE-RUNTIME"});
    survivors::ContentSourceTask task(files.runtime().fileService(),
        files.runtime().completionQueue(),
        files.mount(),
        config,
        {},
        bundle != nullptr);
    if (!examples::waitForNativeStartup(files,
            task,
            std::chrono::seconds(20),
            {"SURVIVORS-CONTENT-STARTUP-TIMEOUT",
                "SURVIVORS-CONTENT-STARTUP-DISPATCH",
                "SURVIVORS-CONTENT-STARTUP-NOT-RETIRED"},
            diagnostic))
        return {};
    auto prepared = task.preparation();
    if (!prepared) {
        diagnostic = "SURVIVORS-CONTENT-PREPARATION";
        return {};
    }
    std::printf(
        "contentSource: %s\ncontentReads: %llu\ncontentIoRetired: true\ncontentSourceIdentity: %s\n",
        bundle       ? "SealedBundle"
            : remote ? "HTTP"
                     : "NativeDirectory",
        (unsigned long long)task.readCount(),
        prepared->sourceIdentity().c_str());
    std::printf("contentAudioDecoderPeakBytes: %llu\n",
        (unsigned long long)prepared->content().audioDecoderPeakBytes());
    return prepared;
} catch (const std::exception& error) {
    diagnostic = error.what();
    return {};
} catch (...) {
    diagnostic = "SURVIVORS-CONTENT-STARTUP-EXCEPTION";
    return {};
}

arp::renderer::ShaderPackagePreparationDesc prepareShader(const std::filesystem::path& directory,
    arp::core::pmr::String& diagnostic,
    const SealedAssetSources* bundle)
try {
    using namespace arp;
    examples::NativeStartupFileDesc desc;
    desc.directory = directory;
    desc.mountName = "survivors-sprite-shader";
    desc.maxFileBytes = survivors::SceneShaderSources::maxFileBytes;
    useSealedSources(desc, bundle, "shaders/");
    examples::NativeStartupFiles files(std::move(desc),
        {"SURVIVORS-SHADER-SOURCE-CONFIG",
            "SURVIVORS-SHADER-SOURCE-MOUNT",
            "SURVIVORS-SHADER-SOURCE-RUNTIME"});
    survivors::ShaderSourceTask task(
        files.runtime().fileService(), files.runtime().completionQueue(), files.mount());
    if (!examples::waitForNativeStartup(files,
            task,
            std::chrono::seconds(20),
            {"SURVIVORS-SHADER-STARTUP-TIMEOUT",
                "SURVIVORS-SHADER-STARTUP-DISPATCH",
                "SURVIVORS-SHADER-STARTUP-NOT-RETIRED"},
            diagnostic))
        return {};
    auto result = task.preparation();
    if (!result.prepared) {
        diagnostic = "SURVIVORS-SHADER-PREPARATION";
        return {};
    }
    std::printf("shaderSource: %s\nshaderReads: %llu\nshaderIoRetired: true\n",
        bundle ? "SealedBundle" : "NativeDirectory",
        static_cast<unsigned long long>(task.readCount()));
    return result;
} catch (const std::exception& error) {
    diagnostic = error.what();
    return {};
}

int nullSmoke(std::uint64_t seed, const std::filesystem::path& executableDirectory)
{
    auto device = arp::rhi::createNullDevice();
    if (!device)
        return 1;
    arp::rhi::ShaderPackageDesc package;
    if (!arp::examples::prepareNullSmokeShaderPackage(executableDirectory, package)) {
        std::fprintf(stderr, "ARP-SURVIVORS-NULL-SHADER-PACKAGE\n");
        return 1;
    }
    const auto report = arp::test::NullHiddenFrameFixture(*device).run(
        {"SurvivorsP0", {1280, 720}, arp::rhi::TextureFormat::Bgra8Unorm, 2, &package});
    if (!report.success) {
        std::fprintf(stderr, "%s\n", report.diagnostics.c_str());
        return 1;
    }
    arp::core::GameClock clock(1.0 / 60, 4);
    arp::core::FixedStepFrame frame;
    arp::core::SeededRandom random(seed);
    std::uint32_t checksum = 0;
    for (int i = 0; i < 120; ++i) {
        if (!clock.advance(1.0 / 60, frame))
            return 1;
        checksum ^= random.next();
    }
    std::printf(
        "type: arp.survivors.smoke\ncontractVersion: 1\nstatus: ContractComplete\nbackend: NullValidatorOnly\nseed: %llu\nticks: %llu\nchecksum: %u\nsubmittedFrames: %u\n",
        static_cast<unsigned long long>(seed),
        static_cast<unsigned long long>(clock.ticks()),
        checksum,
        report.submittedFrameCount);
    return report.submittedFrameCount == 2 && clock.ticks() == 120 ? 0 : 1;
}
} // namespace

int main(int argc, char** argv)
{
    using namespace arp;
    using namespace survivors;
    using Clock = std::chrono::steady_clock;
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    bool null = false, hidden = false, autoplay = false, fixed = false, simulate = false,
         stress = false, integer = false, mute = false, resizeCheck = false,
         scriptInterpreter = true, remoteGameplay = false, remoteContent = false;
    std::uint64_t seed = 42, framesLimit = 0, captureFrame = UINT64_MAX, restarts = 0,
                  normalRestarts = 0, endedFrame = UINT64_MAX;
    std::uint32_t width = 1280, height = 720, resultHold = 0, startDelay = 0, captureEveryMs = 1000;
    double secondsLimit = 0, endedAt = -1;
    core::pmr::String captureSeries, gameplayBaseUrl, contentBaseUrl;
    std::filesystem::path bundlePath;
    bool assetsOverride = false, profile = false, vmTiming = false;
    std::uint32_t seriesCount = 0;
    const auto executable = std::filesystem::absolute(std::filesystem::path(argv[0])).parent_path();
    core::pmr::String root((executable / "assets").string().c_str()),
        saveRoot((executable / "user-data").string().c_str()), capturePath, captureState, scenario;
    auto integerArgument = [&](int& i, auto& value) {
        if (++i >= argc)
            return false;
        const std::string_view input(argv[i]);
        auto result = std::from_chars(input.data(), input.data() + input.size(), value);
        return result.ec == std::errc{} && result.ptr == input.data() + input.size();
    };
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        bool valid = true;
        if (arg == "--script-interpreter")
            scriptInterpreter = true;
        else if (arg == "--script-aot")
            scriptInterpreter = false;
        else if (arg == "--null-smoke")
            null = true;
        else if (arg == "--hidden")
            hidden = true;
        else if (arg == "--autoplay")
            autoplay = true;
        else if (arg == "--fixed-step")
            fixed = true;
        else if (arg == "--simulate")
            simulate = true;
        else if (arg == "--stress")
            stress = true;
        else if (arg == "--vm-timing")
            vmTiming = true;
        else if (arg == "--profile")
            profile = true;
        else if (arg == "--resize-check")
            resizeCheck = true;
        else if (arg == "--integer-scale")
            integer = true;
        else if (arg == "--mute")
            mute = true;
        else if (arg == "--seed")
            valid = integerArgument(i, seed);
        else if (arg == "--frames")
            valid = integerArgument(i, framesLimit);
        else if (arg == "--width")
            valid = integerArgument(i, width);
        else if (arg == "--height")
            valid = integerArgument(i, height);
        else if (arg == "--seconds") {
            std::uint32_t seconds = 0;
            valid = integerArgument(i, seconds);
            secondsLimit = seconds;
        } else if (arg == "--capture-frame")
            valid = integerArgument(i, captureFrame);
        else if (arg == "--restart-check")
            valid = integerArgument(i, restarts);
        else if (arg == "--normal-restart-check")
            valid = integerArgument(i, normalRestarts) && normalRestarts >= 3;
        else if (arg == "--result-hold")
            valid = integerArgument(i, resultHold);
        else if (arg == "--start-delay")
            valid = integerArgument(i, startDelay);
        else if (arg == "--capture-every-ms")
            valid = integerArgument(i, captureEveryMs);
        else if (arg == "--capture-series" && i + 1 < argc)
            captureSeries = argv[++i];
        else if (arg == "--asset-bundle" && i + 1 < argc)
            bundlePath = std::filesystem::u8path(argv[++i]);
        else if (arg == "--assets" && i + 1 < argc) {
            assetsOverride = true;
            root = argv[++i];
        } else if (arg == "--gameplay-base-url" && i + 1 < argc) {
            remoteGameplay = true;
            gameplayBaseUrl = argv[++i];
        } else if (arg == "--content-base-url" && i + 1 < argc) {
            remoteContent = true;
            contentBaseUrl = argv[++i];
        } else if (arg == "--save-dir" && i + 1 < argc)
            saveRoot = argv[++i];
        else if (arg == "--capture-path" && i + 1 < argc)
            capturePath = argv[++i];
        else if (arg == "--capture-state" && i + 1 < argc)
            captureState = argv[++i];
        else if (arg == "--scenario" && i + 1 < argc)
            scenario = argv[++i];
        else
            valid = false;
        if (!valid) {
            std::fprintf(stderr, "ARP-SURVIVORS-ARGUMENT: %s\n", argv[i]);
            return 2;
        }
    }
    if (vmTiming
        && (!stress || !scriptInterpreter || null || framesLimit || secondsLimit <= 1 || restarts
            || normalRestarts || !scenario.empty() || !capturePath.empty()
            || !captureSeries.empty())) {
        std::fputs("ARP-SURVIVORS-VM-TIMING-ARGUMENTS\n", stderr);
        return 2;
    }
    if (null)
        return nullSmoke(seed, executable);
    if (!scenario.empty() && scenario != "death" && scenario != "pause" && scenario != "upgrades"
        && scenario != "evolution")
        return 2;
    if (!captureEveryMs || !width || !height || width > INT32_MAX || height > INT32_MAX
        || ((captureFrame != UINT64_MAX || !captureState.empty()) && capturePath.empty()))
        return 2;
    if (stress && (fixed || simulate)) {
        std::fputs("ARP-SURVIVORS-STRESS-REQUIRES-REAL-TIME-NATIVE-RENDERING\n", stderr);
        return 2;
    }
    if (profile
        && (stress || fixed || simulate || secondsLimit <= 1 || framesLimit || restarts
            || normalRestarts || !capturePath.empty() || !captureSeries.empty())) {
        std::fputs("ARP-SURVIVORS-PROFILE-REQUIRES-REAL-TIME-SECONDS\n", stderr);
        return 2;
    }
    if (normalRestarts
        && (stress || restarts || framesLimit || secondsLimit || !scenario.empty())) {
        std::fputs("ARP-SURVIVORS-NORMAL-RESTART-ARGUMENT-CONFLICT\n", stderr);
        return 2;
    }
    GameConfig config;
    core::pmr::String diagnostic;
    SealedAssetSources sealed;
    const auto* bundle = bundlePath.empty() ? nullptr : &sealed;
    if (bundle && (assetsOverride || remoteGameplay || remoteContent || !scriptInterpreter)) {
        std::fputs("ARP-SURVIVORS-SEALED-PROFILE\n", stderr);
        return 2;
    }
    if (bundle && !sealed.load(bundlePath, bundleBudget, diagnostic)) {
        std::fprintf(stderr, "%s\n", diagnostic.c_str());
        return 1;
    }
    Rules rules;
    if (!prepareGameplay(
            root, remoteGameplay, gameplayBaseUrl, config, rules, diagnostic, bundle)) {
        std::fprintf(stderr, "%s\n", diagnostic.c_str());
        return 1;
    }
    rules.useInterpreter(scriptInterpreter);
    std::printf("scriptExecution: %s\n", scriptInterpreter ? "Interpreter" : "DirectNativeV5");
    auto preparedContent =
        prepareContent(root, remoteContent, contentBaseUrl, config, diagnostic, bundle);
    if (!preparedContent) {
        std::fprintf(stderr, "%s\n", diagnostic.c_str());
        return 1;
    }
    auto& resources = preparedContent->resources();
    resource::ResourceHandle<scene::SceneAssetResource> authoredScene;
    if (bundle) {
        try {
            authoredScene = loadPublishedScene(*bundle, resources);
            if (!authoredScene.ready())
                throw core::DiagnosticError("ARP-SURVIVORS-SCENE-ENTRY");
        } catch (const std::exception& error) {
            std::fprintf(stderr, "%s\n", error.what());
            return 1;
        }
    }
    auto& content = preparedContent->content();
    std::error_code filesystemError;
    std::filesystem::create_directories(std::filesystem::path(saveRoot.c_str()), filesystemError);
    if (filesystemError) {
        std::fprintf(
            stderr, "ARP-SURVIVORS-SAVE-DIRECTORY: %s\n", filesystemError.message().c_str());
        return 1;
    }
    examples::NativeStartupFileDesc recordFilesDesc;
    recordFilesDesc.directory = std::filesystem::path(saveRoot.c_str());
    recordFilesDesc.mountName = "survivors-record";
    recordFilesDesc.maxFileBytes = RecordSession::maxFileBytes;
    recordFilesDesc.allowObservedBaselineReplace = true;
    recordFilesDesc.maxBackendSaveScratchBytes = RecordSession::maxBackendSaveScratchBytes;
    examples::NativeStartupFiles recordFiles(std::move(recordFilesDesc),
        {"SURVIVORS-RECORD-FILES-CONFIG",
            "SURVIVORS-RECORD-FILES-MOUNT",
            "SURVIVORS-RECORD-FILES-RUNTIME"});
    auto& recordRuntime = recordFiles.runtime();
    RecordSession store(recordRuntime.fileService(), recordFiles.mount());
    if (!store.load())
        return 1;
    const auto loadDeadline = Clock::now() + std::chrono::seconds(10);
    while (store.phase() == RecordPhase::Loading) {
        if (Clock::now() > loadDeadline || !recordRuntime.dispatch().success())
            return 1;
        std::this_thread::yield();
    }
    if (store.phase() != RecordPhase::Ready) {
        std::fprintf(stderr, "%s (original retained)\n", store.diagnostic());
        return 1;
    }
    Record record = store.record();
    std::puts("recordSource: NativeDirectory\nrecordIo: FileService");
    std::printf(
        "recordLoaded: { bestKills: %u, bestSeconds: %u, wins: %u, unlockPoints: %u, volume: %.17g }\n",
        record.bestKills,
        record.bestSeconds,
        record.wins,
        record.unlockPoints,
        record.volume);
    core::UniquePtr<audio::AudioSystem> audio;
    if (!mute) {
        audio = core::makeUnique<audio::AudioSystem>();
        if (audio->status() != audio::AudioStatus::Ready) {
            std::fputs(
                "ARP-SURVIVORS-AUDIO-DEVICE-UNAVAILABLE; use explicit --mute for silent automation\n",
                stderr);
            return 1;
        }
    }
    const auto createGame = [&]() {
        return core::makeUnique<GameRun>(resources,
            content,
            rules,
            config,
            seed,
            audio.get(),
            authoredScene.ready() ? authoredScene.get() : nullptr);
    };
    auto game = createGame();
    if (!game->setRecord(record)) {
        std::fprintf(stderr, "%s\n", game->diagnostic().c_str());
        return 1;
    }
    int savedRevision = 0;
    if (!game->valid()) {
        std::fprintf(stderr, "%s\n", game->diagnostic().c_str());
        return 1;
    }
    const auto restartBaseline = game->physics().telemetry();
    const auto restartObjects = game->liveCounts();
    std::uint64_t completedRestarts = 0, restartCpuBytes = 0, restartThirdPartyBytes = 0,
                  restartGpuBytes = 0;
    if (restarts) {
        fixed = true;
        if (!game->populateStress())
            return 1;
    } else if (stress && !game->populateStress()) {
        std::fprintf(stderr, "%s\n", game->diagnostic().c_str());
        return 1;
    }
    if (normalRestarts) {
        fixed = true;
        restarts = normalRestarts;
    }
    platform::WindowSystem windowSystem;
    platform::PlatformWindow window;
    platform::RenderSystem renderSystem;
    core::UniquePtr<render_graph::FrameGraph> spriteGraph;
    core::UniquePtr<renderer::Scene2DRenderPipeline> pipeline;
    if (!simulate) {
        const auto shader = prepareShader(executable / "shaders", diagnostic, bundle);
        if (!shader.prepared) {
            std::fprintf(stderr, "ARP-SURVIVORS-SHADER %s\n", diagnostic.c_str());
            return 1;
        }
        if (!windowSystem.initialize().success)
            return 1;
        window = windowSystem.createWindow(
            {"Copperlight Survivors", int(width), int(height), hidden, true});
        if (!window.valid())
            return 1;
        // The Vulkan-only presentation uploads one startup atlas. CPU metadata
        // has its own authored ceiling, independent of GPU page capacity.
        constexpr rhi::semantics::UploadStagingMetadataBudget stagingMetadata{1u, 64u * 1024u};
        renderSystem = platform::createDefaultRenderSystem(windowSystem,
            window,
            "Copperlight Survivors",
            rhi::PresentationMode::Immediate,
            nullptr,
            nullptr,
            &stagingMetadata);
        if (!renderSystem.valid() || renderSystem.backend() != rhi::Backend::Vulkan) {
            std::fprintf(stderr, "%s\n", renderSystem.diagnostics().c_str());
            return 1;
        }
        constexpr std::uint32_t atlasCapacity = 1;
        renderer::Scene2DRendererDesc description;
        description.shaderPath = SceneShaderSources::module;
        description.colorFormat = renderSystem.colorFormat();
        description.maxInstances = config.maxDrawItems;
        description.maxAtlases = atlasCapacity;
        description.frameSlots = 3;
        pipeline = core::makeUnique<renderer::Scene2DRenderPipeline>(std::move(description));
        auto result = pipeline->create({*renderSystem.gpuDevice(),
                                           renderSystem.colorFormat(),
                                           rhi::TextureFormat::Unknown,
                                           {width, height}},
            shader);
        if (result.success)
            result = pipeline->prepareAtlas(content.atlas.get()->renderImage());
        if (!result.success) {
            std::fprintf(stderr, "%s\n", result.diagnostics.c_str());
            return 1;
        }
        spriteGraph = core::makeUnique<render_graph::FrameGraph>(
            *renderSystem.gpuDevice(), nullptr, render_graph::FrameGraph::BarrierTracing::Disabled);
        spriteGraph->reserveBuildStorage(atlasCapacity + 1, 1, 1);
        std::puts("renderPath: RenderGraph");
    }
    scene2d::Viewport2DMapping mapping;
    scene2d::Camera2D camera;
    scene2d::SpriteDrawPlan plan(config.maxDrawItems);
    std::uint64_t presentationEpoch = 0;
    core::UniquePtr<SpriteRenderSession> presentation;
    auto resetPresentation = [&]() {
        if (!simulate) {
            if (presentationEpoch == UINT64_MAX)
                throw core::DiagnosticError("ARP-SURVIVORS-PRESENTATION-EPOCH");
            presentation = core::makeUnique<SpriteRenderSession>(
                ++presentationEpoch, config.maxDrawItems, content.atlas.get()->renderImage());
        }
    };
    resetPresentation();
    platform::WindowEventBatch events;
    events.windowEvents.reserve(64);
    events.inputEvents.reserve(256);
    std::array<bool, static_cast<std::size_t>(platform::WindowKey::Count)> held{};
    platform::RenderDocCaptureScope capture;
    bool captured = false, close = false, scenarioStarted = false, scenarioResumed = false,
         evolutionMenu = false;
    double pauseStarted = 0;
    std::uint32_t resizeEvents = 0;
    bool saveDirty = false;
    auto save = [&]() {
        saveDirty = true;
        return true;
    };
    auto flushSave = [&]() {
        if (store.phase() == RecordPhase::Saving || !saveDirty)
            return true;
        if (!store.save(record))
            return false;
        saveDirty = false;
        return true;
    };
    auto previous = Clock::now(), started = previous, lastPresented = previous;
    std::uint64_t frames = 0, deferredFrames = 0;
    double deferredSince = -1;
    core::FrameTimeStatistics frameTimes(config.maxFrameSamples), cpuTimes(config.maxFrameSamples),
        gpuTimes(config.maxFrameSamples);
    std::uint64_t lastGpuSerial = 0;
    arp::survivors::CombatProfile work;
    if (vmTiming)
        game->prepareScriptTiming(work);
    arp::survivors::CombatProfile::Cursor frameCost;
    bool sampleFinished = false;
    std::uint32_t maximumDraws = 0, maximumInstances = 0;
    const auto memoryBaseline = core::defaultCpuAllocator().stats();
    auto sampleBaseline = memoryBaseline;
    bool sampling = false;
    const double sampleStart = profile || vmTiming ? 1.0 : config.warmup;
    const double sampleEnd = profile || vmTiming ? secondsLimit : config.warmup + config.sample;
    std::uint64_t sampledThirdPartyBytes = 0, sampledThirdPartyPeakBytes = 0;
    if (stress && secondsLimit == 0)
        secondsLimit = config.warmup + config.sample;
    if (simulate)
        fixed = true;
    std::puts("ready: true");
    while (!close) {
        const auto begin = Clock::now();
        const double elapsed = std::chrono::duration<double>(begin - started).count();
        sampleFinished = elapsed >= sampleEnd;
        const bool measure = (stress || profile) && elapsed >= sampleStart && !sampleFinished;
        if ((stress || profile) && !sampling && elapsed >= sampleStart) {
            sampling = true;
            sampleBaseline = core::defaultCpuAllocator().stats();
            const auto p = game->physics().telemetry();
            sampledThirdPartyBytes = p.thirdPartyBytes;
            sampledThirdPartyPeakBytes = p.thirdPartyPeakBytes;
        }
        const double delta =
            fixed ? 1.0 / 60 : std::chrono::duration<double>(begin - previous).count();
        previous = begin;
        if (!recordRuntime.dispatch().success())
            return 1;
        if (store.phase() == RecordPhase::Failed || !flushSave()) {
            std::fprintf(stderr, "%s\n", store.diagnostic());
            return 1;
        }
        RunInput input;
        if (!scenarioStarted && game->telemetry().seconds >= 1) {
            scenarioStarted = true;
            if (scenario == "death")
                game->forceDefeat();
            if (scenario == "pause") {
                input.pause = true;
                pauseStarted = elapsed;
            }
            if (scenario == "upgrades" && !game->grantExperience(config.xpPerUpgrade * 3))
                return 1;
            if (scenario == "evolution" && !game->grantExperience(config.xpPerUpgrade * 18))
                return 1;
        }
        if (scenario == "evolution" && !evolutionMenu && game->telemetry().seconds >= 12) {
            // Autoplay consumes one selection per frame; two queued choices
            // leave a real upgrade frame for the evolved-menu capture.
            evolutionMenu = true;
            if (!game->grantExperience(config.xpPerUpgrade * 2))
                return 1;
        }
        if (scenario == "pause" && scenarioStarted && !scenarioResumed
            && elapsed - pauseStarted >= 1) {
            input.pause = true;
            scenarioResumed = true;
        }
        if (!simulate) {
            if (resizeCheck && (frames == 20 || frames == 40 || frames == 60)) {
                window.resize(frames == 20 ? 1920
                        : frames == 40     ? 1600
                                           : 1280,
                    frames == 20       ? 1080
                        : frames == 40 ? 1000
                                       : 720);
                const auto synced = window.sync();
                if (!synced.success) {
                    std::fprintf(
                        stderr, "ARP-SURVIVORS-WINDOW-RESIZE: %s\n", synced.diagnostics.c_str());
                    return 1;
                }
            }
            events.clear();
            windowSystem.pumpEvents(events);
            for (const auto& event : events.windowEvents) {
                if (event.type == platform::WindowEventType::CloseRequested)
                    close = true;
                if (event.type == platform::WindowEventType::Resized && window.pixelWidth() > 0
                    && window.pixelHeight() > 0) {
                    ++resizeEvents;
                    width = window.pixelWidth();
                    height = window.pixelHeight();
                    spriteGraph->resetForNextFrame();
                    auto result = renderSystem.resize({width, height});
                    if (!result.success) {
                        std::fprintf(stderr,
                            "ARP-SURVIVORS-SWAPCHAIN-RESIZE: %s\n",
                            result.diagnostics.c_str());
                        return 1;
                    }
                    pipeline->resize({width, height});
                }
            }
            for (const auto& event : events.inputEvents) {
                if (event.kind == platform::WindowInputEvent::Kind::FocusLost) {
                    held.fill(false);
                    continue;
                }
                const auto key = std::size_t(event.key);
                if (key >= held.size())
                    continue;
                const bool down = event.kind == platform::WindowInputEvent::Kind::KeyDown;
                if (event.kind != platform::WindowInputEvent::Kind::KeyUp && !down)
                    continue;
                const bool pressed = down && !held[key];
                held[key] = down;
                if (!pressed)
                    continue;
                input.start |= event.key == platform::WindowKey::Enter;
                input.pause |= event.key == platform::WindowKey::Escape;
                if (event.key >= platform::WindowKey::Num1
                    && event.key <= platform::WindowKey::Num3)
                    input.upgrade = int(event.key) - int(platform::WindowKey::Num1);
                input.restart |= event.key == platform::WindowKey::R;
                if (event.key == platform::WindowKey::Minus)
                    --input.volumeDelta;
                if (event.key == platform::WindowKey::Equals)
                    ++input.volumeDelta;
            }
            auto key = [&](platform::WindowKey k) {
                return held[std::size_t(k)];
            };
            input.movement = {
                float(key(platform::WindowKey::D) || key(platform::WindowKey::ArrowRight))
                    - float(key(platform::WindowKey::A) || key(platform::WindowKey::ArrowLeft)),
                float(key(platform::WindowKey::W) || key(platform::WindowKey::ArrowUp))
                    - float(key(platform::WindowKey::S) || key(platform::WindowKey::ArrowDown))};
        }
        if (measure)
            frameCost.begin();
        if (!game->update(input,
                delta,
                normalRestarts || (autoplay && !stress && elapsed >= startDelay),
                measure ? &work : nullptr)) {
            std::fprintf(stderr, "%s\n", game->diagnostic().c_str());
            return 1;
        }
        if (measure)
            frameCost.end(work.gameplay);
        const auto t = game->telemetry();
        const bool ended = t.state == RunState::Victory || t.state == RunState::Defeat;
        if (ended && endedAt < 0) {
            endedAt = elapsed;
            endedFrame = frames;
        }
        if (game->recordRevision() != savedRevision) {
            record = game->record();
            savedRevision = game->recordRevision();
            if (!save())
                return 1;
        }
        if (game->restartRequested()) {
            game.reset();
            game = createGame();
            if (!game->valid() || !game->setRecord(record))
                return 1;
            savedRevision = 0;
            endedAt = -1;
            endedFrame = UINT64_MAX;
            camera.setPosition({});
            resetPresentation();
        }
        if (!simulate) {
            if (!camera.follow(game->playerPosition(), float(delta), 8)
                || !mapping.configure(width, height, {1280, 720}, integer))
                return 1;
            core::Vec2 aligned;
            if (!camera.alignedPosition(config.ppu, mapping.scale(), aligned))
                return 1;
            if (measure)
                frameCost.begin();
            const bool extracted = game->extract(aligned, game->interpolation());
            if (measure)
                frameCost.end(work.extract);
            arp::survivors::CombatProfile::Cursor packetCost;
            if (measure)
                packetCost.begin();
            const bool planned = extracted && plan.build(resources, game->items());
            if (measure)
                packetCost.end(work.packetPlan);
            if (!planned
                || !presentation->publishState(
                    plan, game->simulationTicks(), game->simulationSeconds())) {
                std::fprintf(stderr,
                    "draw: %s %s\n",
                    game->diagnostic().c_str(),
                    plan.diagnostic() ? plan.diagnostic() : "");
                return 1;
            }
            if (measure)
                packetCost.end(work.packetPublish);
            if (const auto* diagnostic = presentation->update(delta)) {
                std::fprintf(stderr, "%s\n", diagnostic);
                return 1;
            }
            const auto& packet = presentation->packet();
            if (measure) {
                packetCost.end(work.packetBuild);
                frameCost.end(work.packet);
            }
            // Keep pumping input/simulation while a frame slot is in flight.
            // No hostWait or busy retry of render()/acquire in the hot path.
            if (!pipeline->readyForFrame(frames)) {
                ++deferredFrames;
                if (deferredSince < 0)
                    deferredSince = elapsed;
                if (elapsed - deferredSince > 10) {
                    std::fputs("ARP-SURVIVORS-GPU-COMPLETION-TIMEOUT\n", stderr);
                    return 1;
                }
                std::this_thread::yield();
                continue;
            }
            deferredSince = -1;
            const bool evolvedPulse = captureState == "evolved"
                && std::any_of(game->items().begin(), game->items().end(), [&](const auto& item) {
                       return item.sprite.id() == content.sprite("pulse").id() && item.color.w > .3f
                           && item.color.w < .6f;
                   });
            const bool captureNow = !captured
                && (frames == captureFrame
                    || (!captureState.empty()
                        && ((captureState == "upgrade" && t.state == RunState::Upgrade)
                            || (captureState == "pause" && t.state == RunState::Paused)
                            || (captureState == "victory" && t.state == RunState::Victory
                                && frames > endedFrame)
                            || (captureState == "death" && t.state == RunState::Defeat)
                            || (captureState == "combat" && t.seconds >= 60)
                            || (captureState == "physics" && frames >= 10)
                            || (captureState == "evolved" && t.upgrades >= 18 && t.seconds >= 10
                                && evolvedPulse)
                            || (captureState == "evolved-upgrade" && t.upgrades >= 18
                                && t.state == RunState::Upgrade))));
            const bool seriesNow =
                !captureSeries.empty() && elapsed >= double(seriesCount) * captureEveryMs / 1000.0;
            core::pmr::String framePath = capturePath;
            if (seriesNow) {
                char index[24];
                std::snprintf(index, sizeof(index), "-%05u", seriesCount);
                framePath = captureSeries + index;
            }
            if ((captureNow || seriesNow) && !capture.begin(framePath)) {
                std::fputs("ARP-SURVIVORS-RENDERDOC-NOT-INJECTED\n", stderr);
                return 1;
            }
            auto frame = renderSystem.swapchain()->acquireNextFrame();
            if (!frame.success) {
                std::fprintf(stderr, "ARP-SURVIVORS-ACQUIRE: %s\n", frame.diagnostics.c_str());
                return 1;
            }
            auto image = renderSystem.swapchain()->acquiredImage(frame);
            if (!image.success || !image.texture)
                return 1;
            auto result = pipeline->renderGraphFrame(
                *spriteGraph, std::move(image), packet, mapping, aligned, config.ppu, frames);
            if (!result.success) {
                std::fprintf(stderr, "%s\n", result.diagnostics.c_str());
                return 1;
            }
            const auto presented =
                renderSystem.swapchain()->present(frame, {spriteGraph->submissionCompletion()});
            if (!presented.success) {
                std::fprintf(stderr, "ARP-SURVIVORS-PRESENT: %s\n", presented.diagnostics.c_str());
                return 1;
            }
            maximumDraws = std::max(maximumDraws, pipeline->lastDrawCount());
            maximumInstances = std::max(maximumInstances, std::uint32_t(plan.instances().size()));
            if (measure) {
                frameCost.end(work.submit);
                const auto gpu = renderSystem.gpuDevice()->latestGpuTiming();
                if (gpu.availability == rhi::GpuTimingAvailability::Available
                    && gpu.completedFrameSerial > lastGpuSerial) {
                    lastGpuSerial = gpu.completedFrameSerial;
                    for (std::uint32_t i = 0; i < gpu.scopeCount; ++i)
                        if (gpu.scopes[i].scopeId == 0 && !gpuTimes.add(gpu.scopes[i].elapsedMs))
                            return 1;
                }
            }
            if (captureNow || seriesNow) {
                renderSystem.waitGpuIdle();
                if (!capture.end())
                    return 1;
                if (captureNow)
                    captured = true;
                if (seriesNow)
                    ++seriesCount;
                std::printf("captured frame %llu game %.2fs\n",
                    static_cast<unsigned long long>(frames),
                    t.seconds);
            }
        }
        const auto completed = Clock::now();
        const double milliseconds =
            std::chrono::duration<double, std::milli>(completed - begin).count();
        const double presentationMs =
            std::chrono::duration<double, std::milli>(completed - lastPresented).count();
        lastPresented = completed;
        if (measure) {
            if (!frameTimes.add(presentationMs) || !cpuTimes.add(milliseconds)) {
                std::fputs("ARP-SURVIVORS-SAMPLE-CAPACITY\n", stderr);
                return 1;
            }
        }
        ++frames;
        // Normal memory regression runs three seconds of ordinary combat per
        // world. The legacy pressure-population check retains its own cadence.
        const std::uint64_t restartFrames = normalRestarts ? 180 : 2;
        if (restarts && frames % restartFrames == 0) {
            if (normalRestarts) {
                if (t.seconds < 2.99 || (!t.enemies && !t.kills)) {
                    std::fputs("ARP-SURVIVORS-NORMAL-RESTART-WORKLOAD-MISSING\n", stderr);
                    return 1;
                }
                std::printf(
                    "normalCombat: { iteration: %llu, seconds: %.3f, enemies: %u, projectiles: %u, pickups: %u, kills: %u }\n",
                    static_cast<unsigned long long>(completedRestarts + 1),
                    t.seconds,
                    t.enemies,
                    t.projectiles,
                    t.pickups,
                    t.kills);
                // Cold test checkpoint: drain real submissions before comparing
                // retained GPU bytes; no change to the rendering hot path.
                if (!simulate)
                    renderSystem.waitGpuIdle();
            }
            game.reset();
            game = createGame();
            if (!game->valid() || !game->setRecord(record))
                return 1;
            resetPresentation();
            savedRevision = 0;
            const auto t = game->telemetry();
            const auto p = game->physics().telemetry();
            if (t.enemies || t.projectiles || t.pickups || p.bodies != restartBaseline.bodies
                || p.colliders != restartBaseline.colliders || p.joints != restartBaseline.joints
                || !(game->liveCounts() == restartObjects)) {
                std::fprintf(stderr,
                    "ARP-SURVIVORS-RESTART-BASELINE: %llu\n",
                    static_cast<unsigned long long>(completedRestarts));
                return 1;
            }
            ++completedRestarts;
            const auto live = core::defaultCpuAllocator().stats().liveBytes;
            const auto gpuBytes =
                simulate ? 0 : renderSystem.gpuDevice()->memoryStats().allocatedBytes;
            if (completedRestarts == 2) {
                restartCpuBytes = live;
                restartThirdPartyBytes = p.thirdPartyBytes;
                restartGpuBytes = gpuBytes;
            }
            if (completedRestarts > 2)
                std::printf(
                    "restartMemory: { iteration: %llu, coreDelta: %lld, box2dDelta: %lld, gpuDelta: %lld }\n",
                    static_cast<unsigned long long>(completedRestarts),
                    static_cast<long long>(live) - static_cast<long long>(restartCpuBytes),
                    static_cast<long long>(p.thirdPartyBytes)
                        - static_cast<long long>(restartThirdPartyBytes),
                    static_cast<long long>(gpuBytes) - static_cast<long long>(restartGpuBytes));
            if (normalRestarts && completedRestarts > 2
                && (live != restartCpuBytes || p.thirdPartyBytes != restartThirdPartyBytes
                    || gpuBytes != restartGpuBytes)) {
                std::fputs("ARP-SURVIVORS-NORMAL-RESTART-MEMORY-BASELINE\n", stderr);
                return 1;
            }
            if (completedRestarts == restarts)
                close = true;
            else if (!normalRestarts && !game->populateStress())
                return 1;
        }
        // A fixed step can end the run after this frame's variable HUD update.
        // Present one subsequent update before automatic exit/capture.
        if ((framesLimit && frames >= framesLimit)
            || (secondsLimit > 0 && (simulate ? t.seconds : elapsed) >= secondsLimit)
            || (autoplay && ended && frames > endedFrame + 1 && elapsed - endedAt >= resultHold))
            close = true;
    }
    if (!simulate)
        renderSystem.waitGpuIdle();
    std::printf("deferredFramePolls: %llu\n", static_cast<unsigned long long>(deferredFrames));
    std::printf("seriesCaptures: %u\n", seriesCount);
    if (resizeCheck && resizeEvents < 3) {
        std::fputs("ARP-SURVIVORS-RESIZE-EVENT-MISSING\n", stderr);
        return 1;
    }
    std::printf("resizeEvents: %u\npixelDensity: %.2f\n",
        resizeEvents,
        simulate ? 1.f : window.pixelDensity());
    std::printf("restartChecks: %llu\n", static_cast<unsigned long long>(completedRestarts));
    if (normalRestarts) {
        if (completedRestarts != normalRestarts) {
            std::fputs("ARP-SURVIVORS-NORMAL-RESTART-INCOMPLETE\n", stderr);
            return 1;
        }
        std::printf("normalRestartMemory: Passed\nnormalFramesPerRun: 180\n");
    }
    const auto final = game->telemetry();
    const auto physics = game->physics().telemetry();
    const auto memory = core::defaultCpuAllocator().stats();
    const auto live = game->liveCounts();
    std::printf("sceneObjects: %zu\nsceneComponents: %zu\nscriptInstances: %zu\n",
        live.objects,
        live.components,
        live.scripts);
    const auto& weapons = game->weapons();
    std::printf(
        "weaponEvolution: { boltShots: %u, pierces: %u, bounces: %u, blades: %u, pulseRadiusPercent: %u }\n",
        weapons.boltShots,
        weapons.boltPierces,
        weapons.boltBounces,
        weapons.orbitBlades,
        weapons.pulseRadiusPercent);
    std::printf("catchupDebtSeconds: %.6f\nrejectedSpawns: %llu\n",
        final.catchupDebtSeconds,
        static_cast<unsigned long long>(final.rejectedSpawns));
    double p95 = 0, p99 = 0, cpu95 = 0;
    frameTimes.percentile(.95, p95);
    frameTimes.percentile(.99, p99);
    cpuTimes.percentile(.95, cpu95);
    double gpu95 = 0;
    gpuTimes.percentile(.95, gpu95);
    std::printf("gpuSamples: %zu\ngpuP95Ms: %.6f\nmaxDraws: %u\nmaxInstances: %u\n",
        gpuTimes.count(),
        gpu95,
        maximumDraws,
        maximumInstances);
    std::printf(
        "sampleAllocations: %llu\nsampleLiveByteDelta: %lld\nthirdPartySampleLiveByteDelta: %lld\nthirdPartySamplePeakByteDelta: %lld\n",
        static_cast<unsigned long long>(memory.allocationCount - sampleBaseline.allocationCount),
        static_cast<long long>(memory.liveBytes) - static_cast<long long>(sampleBaseline.liveBytes),
        static_cast<long long>(physics.thirdPartyBytes)
            - static_cast<long long>(sampledThirdPartyBytes),
        static_cast<long long>(physics.thirdPartyPeakBytes)
            - static_cast<long long>(sampledThirdPartyPeakBytes));
    if (!simulate) {
        const auto gpuMemory = renderSystem.gpuDevice()->memoryStats();
        std::printf(
            "gpuAllocatedBytes: %llu\n", static_cast<unsigned long long>(gpuMemory.allocatedBytes));
    }
    std::printf(
        "type: arp.survivors-run\ncontractVersion: 1\nmode: %s\nframes: %llu\nseconds: %.3f\nstate: %u\nkills: %u\nupgrades: %u\nbossDefeated: %s\nenemies: %u\nprojectiles: %u\npickups: %u\nphysicsBodies: %u\nphysicsColliders: %u\nphysicsJoints: %u\nthirdPartyBytes: %llu\nthirdPartyPeakBytes: %llu\ncoreLiveBytes: %llu\ncorePeakBytes: %llu\ncoreAllocations: %llu\nsamples: %zu\nframeP95Ms: %.6f\nframeP99Ms: %.6f\ncpuP95Ms: %.6f\ngpuTimingSource: RHI-latest-completed-frame\n",
        simulate     ? "SimulationOnly"
            : stress ? "VulkanStress"
                     : "VulkanGame",
        static_cast<unsigned long long>(frames),
        final.seconds,
        unsigned(final.state),
        final.kills,
        final.upgrades,
        final.bossDefeated ? "true" : "false",
        final.enemies,
        final.projectiles,
        final.pickups,
        physics.bodies,
        physics.colliders,
        physics.joints,
        static_cast<unsigned long long>(physics.thirdPartyBytes),
        static_cast<unsigned long long>(physics.thirdPartyPeakBytes),
        static_cast<unsigned long long>(memory.liveBytes),
        static_cast<unsigned long long>(memory.peakBytes),
        static_cast<unsigned long long>(memory.allocationCount - memoryBaseline.allocationCount),
        frameTimes.count(),
        p95,
        p99,
        cpu95);
    {
        const auto deadline = Clock::now() + std::chrono::seconds(10);
        while (store.phase() == RecordPhase::Saving || saveDirty) {
            if (Clock::now() > deadline || !recordRuntime.dispatch().success()
                || store.phase() == RecordPhase::Failed || !flushSave())
                return 1;
            std::this_thread::yield();
        }
        recordRuntime.shutdown();
        if (recordRuntime.completionQueue().pending() || recordRuntime.completionQueue().reserved())
            return 1;
    }
    if (!capturePath.empty() && !captured)
        return 1;
    if (scenario == "death")
        return final.state == RunState::Defeat ? 0 : 1;
    if (scenario == "evolution"
        && (final.upgrades < 18 || weapons.boltShots <= 1 || !weapons.boltPierces
            || !weapons.boltBounces || weapons.orbitBlades <= config.baseOrbitBlades
            || weapons.pulseRadiusPercent <= 100))
        return 1;
    if (audio) {
        const auto mixer = audio->telemetry();
        std::printf(
            "audioOutput: Device\naudioRenderedFrames: %llu\naudioSubmittedCommands: %llu\n",
            static_cast<unsigned long long>(mixer.renderedFrames),
            static_cast<unsigned long long>(mixer.submittedCommands));
    }
    const bool threadCpuAvailable = (profile || stress) && work.report();
    if (profile && (!frameTimes.count() || !gpuTimes.count())) {
        std::fputs("ARP-SURVIVORS-PROFILE-SAMPLES-UNAVAILABLE\n", stderr);
        return 1;
    }
    if (stress && (vmTiming || secondsLimit >= config.warmup + config.sample)) {
        std::printf(
            "shapeCastWork: {\"version\":1,\"total\":%llu,\"minPerStep\":%llu,\"maxPerStep\":%llu}\n",
            static_cast<unsigned long long>(work.shapeCasts),
            static_cast<unsigned long long>(work.minCastsPerStep),
            static_cast<unsigned long long>(work.maxCastsPerStep));
        if (!work.fixedScene.visits || work.minCastsPerStep != config.stressProjectiles
            || work.maxCastsPerStep != config.stressProjectiles
            || work.shapeCasts != work.fixedScene.visits * config.stressProjectiles) {
            std::fputs("ARP-SURVIVORS-SHAPE-CAST-WORKLOAD\n", stderr);
            return 1;
        }
    }
    if (vmTiming) {
        const auto& totals = *work.fixedScript;
        if (!sampleFinished || !frameTimes.count() || !gpuTimes.count() || !work.fixedScene.visits
            || totals.outside.visits != work.fixedScene.visits || !totals.entry.visits
            || !totals.bytecode.visits || !totals.reflection.visits) {
            std::fputs("ARP-SURVIVORS-VM-TIMING-INCOMPLETE\n", stderr);
            return 1;
        }
        std::printf("vmTiming: {\"version\":2,\"width\":%u,\"height\":%u,\"seed\":%llu,"
                    "\"warmupSeconds\":%.0f,\"sampleSeconds\":%.0f",
            width,
            height,
            static_cast<unsigned long long>(seed),
            sampleStart,
            sampleEnd - sampleStart);
        const auto writeTiming = [](const char* name, const script::VmTimingScope::Phase& phase) {
            std::printf(",\"%s\":{\"visits\":%llu,\"nanoseconds\":%llu}",
                name,
                static_cast<unsigned long long>(phase.visits),
                static_cast<unsigned long long>(phase.nanoseconds));
        };
        writeTiming("outside", totals.outside);
        const auto writeCalls = [&](const script::VmTimingScope::Totals& calls) {
            writeTiming("entry", calls.entry);
            writeTiming("bytecode", calls.bytecode);
            writeTiming("reflection", calls.reflection);
            writeTiming("host", calls.host);
        };
        writeCalls(totals);
        std::printf(",\"entries\":[");
        bool first = true;
        std::uint64_t visits = 0;
        for (const auto& row : work.entries) {
            if (!row.totals.entry.visits)
                continue;
            if (row.id.empty() || std::any_of(row.id.begin(), row.id.end(), [](unsigned char c) {
                    return c < 0x20 || c == '"' || c == '\\';
                })) {
                std::fputs("ARP-SURVIVORS-VM-TIMING-ID\n", stderr);
                return 1;
            }
            std::printf("%s{\"id\":\"%s\"", first ? "" : ",", row.id.c_str());
            writeCalls(row.totals);
            std::printf("}");
            first = false;
            visits += row.totals.entry.visits;
        }
        if (visits != totals.entry.visits) {
            std::fputs("ARP-SURVIVORS-VM-TIMING-INCOMPLETE\n", stderr);
            return 1;
        }
        std::puts("]}");
    } else if (stress && secondsLimit >= config.warmup + config.sample) {
        if (!threadCpuAvailable) {
            std::fputs("ARP-SURVIVORS-THREAD-CPU-UNAVAILABLE\n", stderr);
            return 1;
        }
        const bool accepted = sampleFinished && frameTimes.count() > 0 && gpuTimes.count() > 0
            && p95 <= 16.67 && p99 <= 33.33 && final.enemies == config.stressEnemies
            && final.projectiles == config.stressProjectiles
            && final.pickups == config.stressPickups;
#if ARP_COPPERLIGHT_RELEASE
        constexpr auto releaseBuild = "true";
#else
        constexpr auto releaseBuild = "false";
#endif
        std::printf(
            "stressRun: {\"version\":3,\"release\":%s,\"completed\":%s,\"width\":%u,\"height\":%u,"
            "\"warmupSeconds\":%.0f,\"sampleSeconds\":%.0f,\"seed\":%llu,"
            "\"enemies\":%u,\"projectiles\":%u,\"pickups\":%u,"
            "\"samples\":%zu,\"gpuSamples\":%zu,\"frameP95Ms\":%.6f,\"frameP99Ms\":%.6f,"
            "\"cpuP95Ms\":%.6f,\"gpuP95Ms\":%.6f,\"maxDraws\":%u,\"maxInstances\":%u,"
            "\"allocations\":%llu,\"catchupDebtSeconds\":%.6f}\n",
            releaseBuild,
            sampleFinished ? "true" : "false",
            width,
            height,
            static_cast<double>(config.warmup),
            static_cast<double>(config.sample),
            static_cast<unsigned long long>(seed),
            final.enemies,
            final.projectiles,
            final.pickups,
            frameTimes.count(),
            gpuTimes.count(),
            p95,
            p99,
            cpu95,
            gpu95,
            maximumDraws,
            maximumInstances,
            static_cast<unsigned long long>(
                memory.allocationCount - sampleBaseline.allocationCount),
            final.catchupDebtSeconds);
        std::printf("performanceAcceptance: %s\n", accepted ? "Passed" : "Failed");
        if (!accepted)
            return 1;
    }
    return !normalRestarts && autoplay && final.state != RunState::Victory
            && (!framesLimit && !secondsLimit)
        ? 1
        : 0;
}
