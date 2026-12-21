#include "2d/scene_sprite_extractor.h"
#include "2d/sprite_animator.h"
#include "2d/sprite_draw_plan.h"
#include "audio/audio_cue_presenter.h"
#include "core/diagnostics/frame_time_statistics.h"
#include "core/io/filesystem_path.h"
#include "core/text/utf8.h"
#include "core/time/game_clock.h"
#include "platform/render_system.h"
#include "platform/renderdoc_capture_scope.h"
#include "renderer/scene_2d_pipeline.h"
#include "resource/audio_clip_resource.h"
#include "sprite_assets.h"
#include "ui/ui_bitmap_font_resource.h"

#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <limits>
#include <optional>
#include <string_view>
#include <thread>

namespace {
using namespace arp;

int failure(const char* id, const char* details = "")
{
    std::fprintf(stderr, "%s %s\n", id, details);
    return 1;
}

// Extract a static sign once. The packet holds the sprite handles; the
// resource manager retains the atlas for the entire render session.
int worldText(resource::ResourceManager& resources,
    const std::filesystem::path& assets,
    const core::pmr::String& text,
    bool behind,
    core::pmr::Vector<scene2d::SpriteDrawItem>& items)
{
    project::SceneFont font;
    if (font.load(resources, assets, text))
        return 1;
    scene::Scene world;
    auto& owner = world.createObject("Sign");
    auto& label = owner.addComponent<scene2d::SpriteTextComponent>([&resources] {
        return &resources;
    });
    if (!font.bind(label, text, behind ? -1 : 1))
        return failure("ARP-SIGN-COMPONENT");
    font.center(owner, label, project::viewPixelsPerUnit);
    scene2d::SceneSpriteExtractor extractor(resources, project::SceneFont::budget);
    if (!extractor.extract(world, world.extractTraversalSnapshot({2}))
        || extractor.items().size() != label.layout().glyphCount())
        return failure("ARP-SIGN-EXTRACT");
    items.insert(items.end(), extractor.items().begin(), extractor.items().end());
    return 0;
}

// The presenter borrows Resource PCM. Keep the mixer and its callback inside
// this scope, which ends before the project's ResourceManager.
class FrameCue final {
public:
    const char* start(resource::ResourceManager& resources,
        const std::filesystem::path& assets,
        std::uint32_t event,
        bool device)
    {
        constexpr auto id = "2b730142-349c-4902-b124-6295bffe4ecb";
        resource::ResourceLoadContext limits;
        limits.maxDecodedBytes = 64u * 1024 * 1024;
        const auto loaded =
            resources.load<resource::AudioClipResource>(limits, id, assets / "cue.arpaudio");
        const auto clip = resources.find<resource::AudioClipResource>(id);
        if (!loaded.success || !clip.ready()) {
            std::fprintf(stderr, "%s\n", loaded.diagnostics.c_str());
            return "ARP-SPRITE-CUE";
        }
        const auto view = clip.get()->view();
        if (view.hasLoopPoints)
            return "ARP-SPRITE-CUE-LOOP";
        if (!events_.registerCue(event, {view, 1, false, audio::AudioBus::Sfx}))
            return "ARP-SPRITE-CUE-EVENT";
        clipFrames_ = view.frameCount;
        device_ = device;
        return device && !mixer_.startDevice() ? "ARP-SPRITE-CUE-DEVICE" : nullptr;
    }

    bool trigger(std::uint32_t event)
    {
        last_ = events_.present(event);
        if (!last_.valid())
            return false;
        if (count_ == 0)
            first_ = mixer_.renderedFrames();
        ++count_;
        return true;
    }

    bool step(std::uint32_t frames)
    {
        if (!device_) {
            std::array<float, 512 * audio::kAudioOutputChannels> block;
            while (frames) {
                const auto n = std::min(frames, 512u);
                mixer_.render(block.data(), n);
                for (unsigned i = 0; i < n * audio::kAudioOutputChannels; ++i)
                    peak_ = std::max(peak_, std::abs(block[i]));
                frames -= n;
            }
        }
        const auto stats = mixer_.telemetry();
        return stats.deviceRunning == device_ && !stats.droppedCommands;
    }

    // Only the finite hidden-window device check waits for the last voice.
    bool finish()
    {
        if (device_ && last_.valid()) {
            const auto deadline = std::chrono::steady_clock::now()
                + std::chrono::seconds(8 + clipFrames_ / audio::kAudioSampleRate);
            while (!mixer_.completionObserved(last_)) {
                if (std::chrono::steady_clock::now() >= deadline || !step(0))
                    return false;
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
        }
        const auto stats = mixer_.telemetry();
        if (stats.deviceRunning != device_ || stats.droppedCommands)
            return false;
        mixer_.stopDevice();
        std::printf("\"device\":%s,\"cues\":%u,\"audioFrames\":%llu,",
            device_ ? "true" : "false",
            count_,
            static_cast<unsigned long long>(stats.renderedFrames));
        if (!device_) {
            std::printf("\"cuePeak\":%.9g,", peak_);
            if (count_)
                std::printf("\"firstCueFrame\":%llu,", static_cast<unsigned long long>(first_));
        }
        return true;
    }

private:
    audio::AudioSystem mixer_{{audio::kMaxAudioVoices, false}};
    audio::AudioCuePresenter events_{mixer_};
    audio::VoiceId last_;
    std::uint64_t clipFrames_ = 0, first_ = 0;
    unsigned count_ = 0;
    float peak_ = 0;
    bool device_ = false;
};

// One sprite and one emitter share a scene and an atlas. Preserve the
// simulation through all three frames; only the owner moves after emission.
class ParticleScene final {
public:
    static constexpr std::uint32_t capacity = 256;

    explicit ParticleScene(resource::ResourceManager& resources)
        : extractor_(resources, capacity + 1)
    {}

    bool start(resource::ResourceManager& resources,
        const char* sprite,
        const char* effect,
        unsigned count,
        bool world,
        bool behind)
    {
        scene2d::SpriteRendererComponentDesc base;
        base.spriteResourceId = sprite;
        sprite_ =
            &scene_.createObject("Backdrop").addComponent<scene2d::SpriteRendererComponent>(base);
        owner_ = &scene_.createObject("Emitter");
        emitter_ = &owner_->addComponent<scene2d::ParticleEmitter2DComponent>(resources, capacity);
        if (!emitter_->configureEffect(effect,
                world ? scene2d::ParticleSpace2D::World : scene2d::ParticleSpace2D::OwnerLocal))
            return false;
        if (behind)
            emitter_->set_sorting(-1, 0);
        return !count || emitter_->burst({}, count);
    }

    const char* applyAnimation(
        const scene2d::SpriteAnimator& animator, std::uint32_t matches, std::uint32_t count)
    {
        const auto* id = animator.spriteId();
        if (!id)
            return "ARP-2D-ANIMATION-STALE";
        if (sprite_->desc().spriteResourceId != *id)
            sprite_->setSpriteResource(*id);
        // A single tick can enter multiple frames, including across a loop.
        if (matches) {
            if (matches > std::numeric_limits<std::uint32_t>::max() / count)
                return "ARP-SPRITE-BURST";
            if (!emitter_->burst({}, matches * count))
                return "ARP-SPRITE-EMITTER";
            triggers_ += matches;
        }
        return nullptr;
    }

    const char* step(std::uint64_t frame,
        float dt,
        resource::ResourceManager& resources,
        scene2d::SpriteDrawPlan& plan,
        renderer::SpriteDrawPacket& packet)
    {
        if (frame == 1) {
            auto transform = owner_->local_transform();
            transform.translation.x = .5f;
            owner_->set_local_transform(transform);
        }
        // Scene root, backdrop, emitter: three transforms plus two components.
        if (!scene_.fixedUpdate({dt, frame, 3, 5}).ok())
            return "ARP-SPRITE-FIXED";
        const auto stats = emitter_->telemetry();
        spawned_ += stats.spawnedThisFrame;
        dropped_ += stats.droppedSpawns;
        retired_ += stats.retiredThisFrame;
        if (!extractor_.extract(scene_, scene_.extractTraversalSnapshot({3})))
            return extractor_.diagnostic();
        if (!plan.build(resources, extractor_.items()) || !plan.copyRenderPacket(packet))
            return "ARP-SPRITE-PACKET";
        if (frame == 1 && stats.aliveParticles)
            x_ = extractor_.items().back().world.translation.x;
        return nullptr;
    }

    unsigned spawnedThisFrame() const { return emitter_->telemetry().spawnedThisFrame; }

    void report(const scene2d::SpriteAnimator* animator) const
    {
        if (animator)
            std::printf("\"spriteFrame\":%u,\"triggers\":%u,", animator->frame(), triggers_);
        std::printf("\"spawned\":%u,\"dropped\":%u,\"retired\":%u,"
                    "\"alive\":%zu,\"layer\":%d,\"middleX\":%g}\n",
            spawned_,
            dropped_,
            retired_,
            emitter_->particles().size(),
            emitter_->layer(),
            x_);
    }

private:
    scene::Scene scene_;
    scene2d::SceneSpriteExtractor extractor_;
    scene::GameObject* owner_ = nullptr;
    scene2d::SpriteRendererComponent* sprite_ = nullptr;
    scene2d::ParticleEmitter2DComponent* emitter_ = nullptr;
    unsigned spawned_ = 0, dropped_ = 0, retired_ = 0, triggers_ = 0;
    float x_ = 0;
};

// Separate a complete present interval from CPU packet work and graph submission.
// Completed timestamps can lag the CPU and can repeat across adjacent presents.
class FrameProfile final {
public:
    using Clock = std::chrono::steady_clock;
    static constexpr unsigned warmup = 16;

    explicit FrameProfile(unsigned count) : frame_(count), cpu_(count), gpu_(count) {}

    const char* observe(rhi::GpuDevice& device, std::uint64_t index, unsigned draws, double cpuMs)
    {
        const auto now = Clock::now();
        const auto elapsed = std::chrono::duration<double, std::milli>(now - presented_).count();
        presented_ = now;
        const auto stamp = device.latestGpuTiming();
        if (stamp.availability != rhi::GpuTimingAvailability::Pending
            && stamp.availability != rhi::GpuTimingAvailability::Available)
            return "ARP-PERF-GPU-UNAVAILABLE";
        if (index >= warmup) {
            if (!frame_.add(elapsed) || !cpu_.add(cpuMs) || !draws)
                return "ARP-PERF-FRAME";
            draws_ = std::max(draws_, draws);
            if (stamp.availability == rhi::GpuTimingAvailability::Available
                && stamp.completedFrameSerial > serial_) {
                for (unsigned i = 0; i < stamp.scopeCount; ++i) {
                    const auto& scope = stamp.scopes[i];
                    if (scope.scopeId == 0 && !gpu_.add(scope.elapsedMs))
                        return "ARP-PERF-GPU-SAMPLE";
                }
            }
        }
        if (stamp.availability == rhi::GpuTimingAvailability::Available)
            serial_ = std::max(serial_, stamp.completedFrameSerial);
        return nullptr;
    }

    int report(rhi::GpuDevice& device, unsigned instances, bool rebuild)
    {
        double p95, p99, cpu, gpu;
        if (!frame_.percentile(.95, p95) || !frame_.percentile(.99, p99)
            || !cpu_.percentile(.95, cpu) || !gpu_.percentile(.95, gpu))
            return failure("ARP-PERF-NO-SAMPLES");
        const auto memory = core::defaultCpuAllocator().stats();
        const auto ledger = device.memoryStats();
        if (!ledger.budgetCapacityBytes || !ledger.peakAllocatedBytes)
            return failure("ARP-PERF-LEDGER");
        std::printf("{\"type\":\"arp.sprite-profile/1\",\"mode\":\"%s\",\"instances\":%u,"
                    "\"warmup\":%u,\"samples\":%zu,\"gpuSamples\":%zu,\"frameP95Ms\":%.6f,"
                    "\"frameP99Ms\":%.6f,\"cpuP95Ms\":%.6f,\"gpuP95Ms\":%.6f,\"maxDraws\":%u,"
                    "\"coreLiveBytes\":%llu,\"corePeakBytes\":%llu,\"gpuLiveBytes\":%llu,"
                    "\"gpuPeakBytes\":%llu,\"gpuCapacityBytes\":%llu,\"gpuRejections\":%llu}\n",
            rebuild ? "rebuild" : "reuse",
            instances,
            warmup,
            frame_.count(),
            gpu_.count(),
            p95,
            p99,
            cpu,
            gpu,
            draws_,
            memory.liveBytes,
            memory.peakBytes,
            ledger.allocatedBytes,
            ledger.peakAllocatedBytes,
            ledger.budgetCapacityBytes,
            ledger.budgetRejectionCount);
        return 0;
    }

private:
    Clock::time_point presented_{};
    core::FrameTimeStatistics frame_, cpu_, gpu_;
    std::uint64_t serial_ = 0;
    unsigned draws_ = 0;
};

// The attachment load is the GPU operation. No dummy draw, texture or fence.
void clearFrame(render_graph::FrameGraph& graph,
    rhi::AcquiredSwapchainImage image,
    const rhi::DeviceCapabilities& capabilities)
{
    graph.resetForNextFrame();
    rhi::CommandEncoderDesc recording{"ProjectClear"};
    recording.maxRecordedCommandCount = 8;
    if (capabilities.explicitFeatures.ordinaryResourceOwnerReservation)
        recording.maxResourceOwners = 2;
    graph.setCommandEncoderDesc(std::move(recording));
    const auto target = graph.importSwapchainTexture(std::move(image.texture), image.ref);
    auto pass = graph.addPass("ProjectClear");
    pass.writeAttachment(target,
        rhi::ResourceState::ColorAttachment,
        rhi::LoadOp::Clear,
        rhi::StoreOp::Store,
        {},
        {0.0f, 1.0f, 0.0f, 1.0f});
    pass.executeRenderPass([](render_graph::RenderPassContext&) {});
    graph.execute();
}
} // namespace

int wmain(int argc, wchar_t** argv)
try {
    using namespace arp;
    if (argc == 2 && std::wstring_view(argv[1]) == L"--check-sprites")
        return project::SpriteAssets::checkPackage(
            std::filesystem::absolute(argv[0]).parent_path() / "assets");
    core::Vec2 camera{};
    bool clear = false, show = false;
    bool world = false, behind = false;
    std::uint32_t burst = 0;
    std::optional<std::uint32_t> burstEvent, cueEvent;
    std::optional<core::pmr::String> sign;
    bool audioDevice = false;
    unsigned samples = 0, grid = 0;
    bool rebuild = false;
    bool animate = false, loop = false, timingSet = false, budgetSet = false;
    constexpr double smokeStep = .125;
    constexpr unsigned smokeFrames = 3;
    bool traceEvents = false;
    std::optional<unsigned> captureStep;
    double frameSeconds = 0;
    constexpr std::uint32_t maxEvents = 32;
    std::uint32_t eventBudget = maxEvents;
    core::pmr::String capturePath;
    for (int i = 1; i < argc; ++i) {
        const std::wstring_view arg(argv[i]);
        if (arg == L"--clear")
            clear = true;
        else if (arg == L"--show")
            show = true;
        else if (arg == L"--capture" && i + 1 < argc)
            capturePath = core::FilePath::utf8(std::filesystem::absolute(argv[++i]));
        else if (arg == L"--trace-events" && !traceEvents)
            traceEvents = true;
        else if (arg == L"--capture-step" && i + 1 < argc && !captureStep) {
            const auto value = core::FilePath::utf8(argv[++i]);
            const auto end = value.data() + value.size();
            const auto parsed = std::from_chars(value.data(), end, captureStep.emplace());
            if (parsed.ec != std::errc{} || parsed.ptr != end || *captureStep >= smokeFrames)
                return failure("ARP-SPRITE-CAPTURE-STEP");
        } else if (arg == L"--world")
            world = true;
        else if (arg == L"--world-text" && i + 1 < argc && !sign)
            sign = core::FilePath::utf8(argv[++i]);
        else if (arg == L"--device")
            audioDevice = true;
        else if (arg == L"--behind")
            behind = true;
        else if (arg == L"--rebuild")
            rebuild = true;
        else if ((arg == L"--profile" || arg == L"--instances") && i + 1 < argc) {
            const bool timing = arg == L"--profile";
            unsigned& count = timing ? samples : grid;
            const auto value = core::FilePath::utf8(argv[++i]);
            const auto end = value.data() + value.size();
            const auto parsed = std::from_chars(value.data(), end, count);
            if (parsed.ec != std::errc{} || parsed.ptr != end
                || (timing ? (count < 30 || count > 600) : (!count || count > 1024)))
                return failure(timing ? "ARP-PERF-FRAMES" : "ARP-PERF-INSTANCES");
        } else if ((arg == L"--burst-event" || arg == L"--cue-event") && i + 1 < argc) {
            auto& event = arg == L"--cue-event" ? cueEvent : burstEvent;
            if (event)
                return failure("ARP-SPRITE-ARGS");
            const auto value = core::FilePath::utf8(argv[++i]);
            const auto end = value.data() + value.size();
            const auto parsed = std::from_chars(value.data(), end, event.emplace());
            if (parsed.ec != std::errc{} || parsed.ptr != end)
                return failure(
                    arg == L"--cue-event" ? "ARP-SPRITE-CUE-EVENT" : "ARP-SPRITE-BURST-EVENT");
        } else if (arg == L"--particles" && i + 1 < argc && !burst) {
            const auto value = core::FilePath::utf8(argv[++i]);
            const auto end = value.data() + value.size();
            const auto parsed = std::from_chars(value.data(), end, burst);
            if (parsed.ec != std::errc{} || parsed.ptr != end || !burst)
                return failure("ARP-SPRITE-BURST");
        } else if (arg == L"--animation" && i + 1 < argc && !animate) {
            const std::wstring_view mode(argv[++i]);
            if (mode != L"once" && mode != L"loop")
                return failure("ARP-SPRITE-ANIMATION-MODE");
            animate = true;
            loop = mode == L"loop";
        } else if (arg == L"--event-budget" && i + 1 < argc && !budgetSet) {
            const auto value = core::FilePath::utf8(argv[++i]);
            const auto end = value.data() + value.size();
            const auto parsed = std::from_chars(value.data(), end, eventBudget);
            if (parsed.ec != std::errc{} || parsed.ptr != end || !eventBudget
                || eventBudget > maxEvents)
                return failure("ARP-SPRITE-EVENT-BUDGET");
            budgetSet = true;
        } else if (arg == L"--frame-seconds" && i + 1 < argc && !timingSet) {
            const auto value = core::FilePath::utf8(argv[++i]);
            const auto end = value.data() + value.size();
            const auto parsed = std::from_chars(value.data(), end, frameSeconds);
            if (parsed.ec != std::errc{} || parsed.ptr != end)
                return failure("ARP-SPRITE-FRAME-SECONDS");
            timingSet = true;
        } else if (arg == L"--camera-x" && i + 1 < argc) {
            const auto value = core::FilePath::utf8(argv[++i]);
            const auto end = value.data() + value.size();
            const auto parsed = std::from_chars(value.data(), end, camera.x);
            if (parsed.ec != std::errc{} || parsed.ptr != end || !std::isfinite(camera.x))
                return failure("ARP-SPRITE-CAMERA");
        } else
            return failure("ARP-SPRITE-ARGS");
    }

    if (traceEvents && (!animate || show || audioDevice))
        return failure("ARP-SPRITE-TRACE-MODE");
    if (captureStep && (capturePath.empty() || !animate || show))
        return failure("ARP-SPRITE-CAPTURE-STEP");
    if ((samples && (!grid || !capturePath.empty() || show)) || (rebuild && !grid)
        || (grid && (burst || animate || clear || camera.x != 0)))
        return failure("ARP-PERF-WORKLOAD");
    if ((animate && clear) || (!animate && (timingSet || budgetSet)))
        return failure("ARP-SPRITE-ANIMATION-MODE");
    if (sign && (clear || animate || burst || grid || world))
        return failure("ARP-SIGN-MODE");
    if ((burst && (clear || (show && !animate))) || (!burst && (world || (behind && !sign)))
        || (animate && burst) != burstEvent.has_value())
        return failure("ARP-SPRITE-EFFECT-MODE");
    if ((audioDevice && !cueEvent) || (cueEvent && (!animate || (show && !audioDevice))))
        return failure("ARP-SPRITE-CUE-MODE");
    const auto reachable = [loop](std::uint32_t id) {
        // play() selects the initial sprite without emitting a Frame event.
        for (const auto& frame : project::spriteFrames)
            if ((loop || &frame != &project::spriteFrames[0]) && frame.event == id)
                return true;
        return false;
    };
    if (burstEvent && !reachable(*burstEvent))
        return failure("ARP-SPRITE-BURST-EVENT");
    if (cueEvent && (!*cueEvent || !reachable(*cueEvent)))
        return failure("ARP-SPRITE-CUE-EVENT");
    const auto root = std::filesystem::absolute(argv[0]).parent_path();
    const auto assets = root / "assets";
    constexpr auto spriteId = project::spriteFrames[0].id;
    resource::ResourceManager resources;
    project::SpriteAssets bindings(resources);
    if (!bindings.load(assets, animate, burst != 0))
        return 1;
    const auto atlas = resources.find<scene2d::SpriteAtlasResource>(project::atlasId);
    scene2d::SpriteAnimator animator(animate ? eventBudget : 0);
    core::UniquePtr<ParticleScene> particles;
    if (burst) {
        particles = core::makeUnique<ParticleScene>(resources);
        if (!particles->start(
                resources, spriteId, bindings.effectId, animate ? 0 : burst, world, behind))
            return failure("ARP-SPRITE-EMITTER");
    }
    if (animate) {
        if (!bindings.loadClip(loop, timingSet ? std::optional{frameSeconds} : std::nullopt))
            return 1;
        if (!animator.play(resources.find<scene2d::SpriteAnimationResource>(bindings.clipId)))
            return failure(animator.diagnostic());
    }
    core::UniquePtr<FrameCue> sound;
    if (cueEvent) {
        sound = core::makeUnique<FrameCue>();
        if (const auto* error = sound->start(resources, assets, *cueEvent, audioDevice))
            return failure(error);
    }
    core::pmr::Vector<scene2d::SpriteDrawItem> items(1);
    items.front().sprite =
        animate ? animator.sprite() : resources.find<scene2d::SpriteResource>(spriteId);
    items.front().sorting.objectId = 1;
    constexpr float pixelsPerUnit = project::viewPixelsPerUnit;
    if (grid) {
        items.resize(grid, items.front());
        for (unsigned i = 0; i < grid; ++i) {
            auto& item = items[i];
            item.sorting.objectId = i + 1;
            item.world.translation = {(float(i % 32) - 15.5f) * 18 / pixelsPerUnit,
                (float(i / 32) - 15.5f) * 10 / pixelsPerUnit,
                0};
            item.world.scale = {8 / pixelsPerUnit, 8 / pixelsPerUnit, 1};
        }
    }
    if (sign && worldText(resources, assets, *sign, behind, items))
        return 1;
    const auto instanceBudget =
        particles ? ParticleScene::capacity + 1 : static_cast<unsigned>(items.size());
    scene2d::SpriteDrawPlan plan(instanceBudget);
    renderer::SpriteDrawPacket packet(instanceBudget);
    if (!particles && (!plan.build(resources, items) || !plan.copyRenderPacket(packet)))
        return failure("ARP-SPRITE-PACKET");

    constexpr uint32_t width = 640, height = 360;
    renderer::Viewport2DMapping mapping;
    if (!mapping.configure(width, height, {width, height}, false))
        return failure("ARP-SPRITE-VIEWPORT");
    const auto center = mapping.worldToScreen({}, camera, pixelsPerUnit);
    if (!std::isfinite(center.x))
        return failure("ARP-SPRITE-CAMERA");
    platform::WindowSystem windows;
    if (!windows.initialize().success)
        return failure("ARP-SPRITE-WINDOW-SYSTEM");
    auto window = windows.createWindow({"Sprite Graph", width, height, !show, true, false, false});
    if (!window.valid() || window.pixelWidth() != width || window.pixelHeight() != height)
        return failure("ARP-SPRITE-WINDOW");
    const rhi::semantics::UploadStagingMetadataBudget staging{1, 65536};
    auto rendering = platform::createDefaultRenderSystem(
        windows, window, "Sprite Graph", rhi::PresentationMode::VSync, nullptr, nullptr, &staging);
    if (!rendering.valid() || !rendering.gpuDevice() || !rendering.swapchain())
        return failure("ARP-SPRITE-DEVICE", rendering.diagnostics().c_str());
    // Release graph references before draining the platform's last submission.
    const auto run = [&]() -> int {
        auto& device = *rendering.gpuDevice();
        renderer::Scene2DRendererDesc desc;
        desc.shaderPath = core::FilePath::utf8(root / "shaders" / "scene_2d_sprites.slang");
        desc.maxInstances = instanceBudget;
        desc.maxAtlases = sign ? 2 : 1;
        desc.frameSlots = 2;
        renderer::Scene2DRenderPipeline pipeline(std::move(desc));
        if (!clear) {
            const auto result = pipeline.create(
                {device, rendering.colorFormat(), rhi::TextureFormat::Unknown, {width, height}});
            if (!result.success)
                return failure("ARP-SPRITE-PIPELINE", result.diagnostics.c_str());
            const auto prepared = pipeline.prepareAtlas(atlas.get()->renderImage());
            if (!prepared.success)
                return failure("ARP-SPRITE-UPLOAD", prepared.diagnostics.c_str());
            if (sign) {
                const auto page =
                    resources.find<scene2d::SpriteAtlasResource>(project::SceneFont::fontAtlasId);
                if (!page.ready() || !pipeline.prepareAtlas(page.get()->renderImage()).success)
                    return failure("ARP-SIGN-UPLOAD");
            }
        }
        render_graph::FrameGraph graph(
            device, nullptr, render_graph::FrameGraph::BarrierTracing::Disabled);
        graph.reserveBuildStorage(2, 1, 1);
        platform::RenderDocCaptureScope capture;
        platform::WindowEventBatch events;
        uint64_t frames = 0;
        unsigned frameEvents = 0, lastEventId = 0, loops = 0, completionEvents = 0;
        core::GameClock preview(smokeStep, 1);
        std::uint64_t simulationFrame = 0;
        auto lastTick = std::chrono::steady_clock::now();
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
        FrameProfile profile(samples);
        // Preserve the animator's ordered events until the finite replay succeeds.
        struct FeedbackStep {
            unsigned spriteFrame = 0, count = 0, cues = 0, bursts = 0, spawned = 0;
            std::array<scene2d::SpriteAnimationEvent, maxEvents> events;
        };
        std::array<FeedbackStep, smokeFrames> trace;
        while (show || frames < (samples ? samples + FrameProfile::warmup : smokeFrames)) {
            events.clear();
            windows.pumpEvents(events);
            for (const auto& event : events.windowEvents)
                if (event.type == platform::WindowEventType::CloseRequested)
                    return 0;
            if (!show
                && std::chrono::steady_clock::now()
                    > deadline + std::chrono::milliseconds(100 * samples))
                return failure("ARP-SPRITE-TIMEOUT");
            if (window.pixelWidth() != width || window.pixelHeight() != height)
                return failure("ARP-SPRITE-EXTENT");
            if (!clear && !pipeline.readyForFrame(frames)) {
                std::this_thread::yield();
                continue;
            }
            const auto cpuStart =
                samples ? FrameProfile::Clock::now() : FrameProfile::Clock::time_point{};
            if (rebuild && (!plan.build(resources, items) || !plan.copyRenderPacket(packet)))
                return failure("ARP-SPRITE-PACKET");
            bool simulate = true;
            if (animate) {
                const auto now = std::chrono::steady_clock::now();
                double elapsed =
                    show ? std::chrono::duration<double>(now - lastTick).count() : smokeStep;
                lastTick = now;
                // Keep preview and capture on the same particle simulation ticks.
                if (particles && show && frames) {
                    core::FixedStepFrame step;
                    if (!preview.advance(elapsed, step))
                        return failure("ARP-SPRITE-CLOCK");
                    simulate = step.steps != 0;
                    elapsed = step.gameDeltaSeconds;
                }
                if (!animator.advance(frames ? elapsed : 0))
                    return failure(animator.diagnostic());
                std::uint32_t matches = 0;
                unsigned cues = 0;
                for (const auto& event : animator.events()) {
                    if (traceEvents) {
                        auto& step = trace[frames];
                        if (step.count >= step.events.size())
                            return failure("ARP-SPRITE-TRACE-CAPACITY");
                        step.events[step.count++] = event;
                    }
                    switch (event.kind) {
                    case scene2d::SpriteAnimationEventKind::Frame:
                        ++frameEvents;
                        lastEventId = event.eventId;
                        if (burstEvent == event.eventId)
                            ++matches;
                        if (cueEvent == event.eventId) {
                            if (!sound->trigger(event.eventId))
                                return failure("ARP-SPRITE-CUE-PLAY");
                            ++cues;
                        }
                        break;
                    case scene2d::SpriteAnimationEventKind::Loop:
                        ++loops;
                        break;
                    case scene2d::SpriteAnimationEventKind::Completed:
                        ++completionEvents;
                        break;
                    }
                }
                if (sound
                    && !sound->step(static_cast<unsigned>(smokeStep * audio::kAudioSampleRate)))
                    return failure("ARP-SPRITE-CUE-MIX");
                if (particles) {
                    if (const auto* error = particles->applyAnimation(animator, matches, burst))
                        return failure(error);
                } else if (!animator.events().empty()) {
                    items.front().sprite = animator.sprite();
                    if (!plan.build(resources, items) || !plan.copyRenderPacket(packet))
                        return failure("ARP-SPRITE-PACKET");
                }
                if (traceEvents) {
                    trace[frames].spriteFrame = animator.frame();
                    trace[frames].cues = cues;
                    trace[frames].bursts = matches;
                }
            }
            if (particles && simulate) {
                if (const auto* diagnostic =
                        particles->step(simulationFrame++, smokeStep, resources, plan, packet))
                    return failure(diagnostic);
            }
            if (traceEvents && particles)
                trace[frames].spawned = particles->spawnedThisFrame();
            const bool capturing = frames == captureStep.value_or(1) && !capturePath.empty();
            if (capturing && !capture.begin(capturePath))
                return failure("ARP-SPRITE-CAPTURE-BEGIN");
            const auto prepared = samples ? FrameProfile::Clock::now() : cpuStart;
            const auto frame = rendering.swapchain()->acquireNextFrame();
            if (!frame.success)
                return failure("ARP-SPRITE-ACQUIRE");
            const auto acquired = samples ? FrameProfile::Clock::now() : prepared;
            auto image = rendering.swapchain()->acquiredImage(frame);
            if (!image.success || !image.texture)
                return failure("ARP-SPRITE-IMAGE");
            if (clear)
                clearFrame(graph, std::move(image), device.capabilities());
            else {
                const auto result = pipeline.renderGraphFrame(
                    graph, std::move(image), packet, mapping, camera, pixelsPerUnit, frames);
                if (!result.success)
                    return failure("ARP-SPRITE-GRAPH", result.diagnostics.c_str());
            }
            const auto submitted = samples ? FrameProfile::Clock::now() : acquired;
            if (!graph.submissionCompletion()
                || !rendering.swapchain()->present(frame, {graph.submissionCompletion()}).success)
                return failure("ARP-SPRITE-PRESENT");
            if (samples) {
                const double cpu = std::chrono::duration<double, std::milli>(
                    (prepared - cpuStart) + (submitted - acquired))
                                       .count();
                if (const auto* error =
                        profile.observe(device, frames, pipeline.lastDrawCount(), cpu))
                    return failure(error);
            }
            if (capturing && !capture.end())
                return failure("ARP-SPRITE-CAPTURE-END");
            ++frames;
        }
        if (samples)
            return profile.report(device, grid, rebuild);
        if (sign) {
            std::printf("{\"pass\":\"Scene2D\",\"glyphs\":%zu,\"layer\":%d,\"draws\":%u}\n",
                items.size() - 1,
                behind ? -1 : 1,
                pipeline.lastDrawCount());
            return 0;
        }
        if (particles || animate)
            std::printf("{\"pass\":\"Scene2D\",");
        if (sound && !sound->finish())
            return failure("ARP-SPRITE-CUE-COMPLETION");
        if (traceEvents) {
            std::printf("\"steps\":[");
            for (unsigned i = 0; i < trace.size(); ++i) {
                const auto& step = trace[i];
                std::printf("%s{\"step\":%u,\"seconds\":%g,\"spriteFrame\":%u,"
                            "\"cues\":%u,\"bursts\":%u,\"spawned\":%u,\"events\":[",
                    i ? "," : "",
                    i,
                    i * smokeStep,
                    step.spriteFrame,
                    step.cues,
                    step.bursts,
                    step.spawned);
                for (unsigned j = 0; j < step.count; ++j) {
                    const auto& event = step.events[j];
                    using Kind = scene2d::SpriteAnimationEventKind;
                    const char* name = event.kind == Kind::Frame ? "Frame"
                        : event.kind == Kind::Loop               ? "Loop"
                                                                 : "Completed";
                    std::printf("%s[\"%s\",%u,%u]", j ? "," : "", name, event.frame, event.eventId);
                }
                std::printf("]}");
            }
            std::printf("],");
        }
        if (particles) {
            particles->report(animate ? &animator : nullptr);
            return 0;
        }
        if (animate) {
            std::printf(
                "\"frames\":%llu,\"spriteFrame\":%u,\"frameEvents\":%u,"
                "\"lastEventId\":%u,\"loops\":%u,\"completed\":%s,\"completionEvents\":%u}\n",
                static_cast<unsigned long long>(frames),
                animator.frame(),
                frameEvents,
                lastEventId,
                loops,
                animator.completed() ? "true" : "false",
                completionEvents);
            return 0;
        }
        std::printf(
            "{\"pass\":\"%s\",\"frames\":%llu,\"draws\":%u,\"screenX\":%g,\"screenY\":%g}\n",
            clear ? "ProjectClear" : "Scene2D",
            static_cast<unsigned long long>(frames),
            pipeline.lastDrawCount(),
            center.x,
            center.y);
        return 0;
    };
    int status;
    try {
        status = run();
    } catch (const std::exception& error) {
        status = failure("ARP-SPRITE-GRAPH", error.what());
    }
    rhi::semantics::ShutdownDrainRequest drain;
    drain.deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    const auto drained = rendering.drainGpuForShutdown(drain);
    return drained.completed() ? status : failure("ARP-SPRITE-DRAIN", drained.diagnosticId.c_str());
} catch (const std::exception& error) {
    return failure("ARP-SPRITE-EXCEPTION", error.what());
}
