#include "core/memory/cpu_allocator.h"
#include "platform/render_system.h"
#include "platform/window.h"
#include "rhi/backends/metal/metal_backend_objects.h"
#include "rhi/backends/metal/metal_native_commands.h"
#include "rhi/gpu_device.h"

#include <cstdlib>
#include <fstream>
#include <iostream>
#include <thread>

namespace {

struct Report {
    bool initialized = false;
    bool lowDensityWindow = false;
    bool highDensityWindow = false;
    bool renderSystemCreated = false;
    bool backendMetal = false;
    bool surfaceBacked = false;
    bool baseFrames = false;
    bool resize = false;
    bool minimizeRestore = false;
    bool focus = false;
    bool surfaceLoss = false;
    bool destroyRecreate = false;
    bool presentReuseRejected = false;
    bool presentRefusalRetained = false;
    bool explicitVulkanRejected = false;
    bool explicitWebGpuRejected = false;
    bool emptySurfaceRejected = false;
    bool missingSurfaceRejected = false;
    bool retina1xObserved = false;
    bool retina2xObserved = false;
    std::uint32_t acquireCount = 0;
    std::uint32_t presentCount = 0;
    std::uint32_t notReadyCount = 0;
    std::uint32_t resizeCount = 0;
    std::uint32_t focusLostEvents = 0;
    std::uint32_t focusGainedEvents = 0;
    int lowDensityPixelWidth = 0;
    int lowDensityPixelHeight = 0;
    int highDensityPixelWidth = 0;
    int highDensityPixelHeight = 0;
    float lowDensityScale = 0.0f;
    float highDensityScale = 0.0f;
    std::pmr::string diagnosticId;
};

void setFailure(Report& report, const char* diagnostic)
{
    if (report.diagnosticId.empty()) {
        report.diagnosticId = diagnostic;
    }
}

void drainEvents(Report& report,
    arp::platform::WindowSystem& platform,
    const arp::platform::PlatformWindow& window)
{
    arp::platform::WindowEventBatch batch;
    platform.pumpEvents(batch);
    for (const auto& event : batch.windowEvents) {
        if (event.windowId != window.id())
            continue;
        if (event.type == arp::platform::WindowEventType::FocusLost) {
            ++report.focusLostEvents;
        } else if (event.type == arp::platform::WindowEventType::FocusGained) {
            ++report.focusGainedEvents;
        }
    }
}

bool runFrames(arp::platform::RenderSystem& renderSystem,
    arp::platform::WindowSystem& platform,
    const arp::platform::PlatformWindow& window,
    Report& report,
    const std::uint32_t frameCount,
    arp::rhi::AcquiredFrame* lastPresented = nullptr)
{
    constexpr std::uint32_t kMaxNotReadyEventWaits = 120u;
    std::uint32_t completedFrames = 0u;
    std::uint32_t notReadyEventWaits = 0u;
    while (completedFrames < frameCount) {
        drainEvents(report, platform, window);
        const auto frame = renderSystem.acquireFrame();
        if (!frame.success) {
            if (frame.status == arp::rhi::AcquireStatus::NotReady
                && notReadyEventWaits < kMaxNotReadyEventWaits) {
                ++report.notReadyCount;
                ++notReadyEventWaits;
                arp::platform::WindowEventBatch batch;
                platform.waitForEvents(16, batch);
                continue;
            }
            std::cerr << "surface acquire failed: status=" << static_cast<int>(frame.status)
                      << " diagnostic=" << frame.diagnostics.c_str() << '\n';
            setFailure(report, "RHI-METAL-SURFACE-ACQUIRE-FAILED");
            return false;
        }
        ++report.acquireCount;
        auto& device = *renderSystem.gpuDevice();
        auto image = renderSystem.swapchain()->acquiredImage(frame);
        if (!image.success || !image.texture) {
            setFailure(report, "RHI-METAL-SURFACE-IMAGE-FAILED");
            return false;
        }
        const bool parallel = (report.presentCount & 1u) != 0;
        arp::rhi::CommandEncoderDesc recording{"SurfaceSmokeClear"};
        recording.maxResourceOwners = 1u;
        recording.maxDescriptorStorageBytes = 0u;
        auto creation = device.createCommandEncoder(recording);
        if (!creation) {
            setFailure(report, creation.status().diagnosticId());
            return false;
        }
        auto encoder = std::move(creation).takeValue();
        arp::rhi::RenderPassDesc pass;
        arp::rhi::RenderPassColorAttachmentDesc color;
        color.target = image.ref.image;
        color.format = image.ref.format;
        color.loadOp = arp::rhi::LoadOp::Clear;
        color.storeOp = arp::rhi::StoreOp::Store;
        color.clearColor = {0.125f, 0.5f, 0.75f, 1.0f};
        pass.colorAttachments.push_back(color);
        if (!encoder
                ->transition(*image.texture,
                    image.texture->state(),
                    arp::rhi::ResourceState::ColorAttachment)
                .ok()) {
            setFailure(report, "RHI-METAL-SURFACE-TRANSITION-FAILED");
            return false;
        }
        auto* sectionEncoding = static_cast<arp::rhi::RenderPassSectionEncoding*>(
            encoder->queryInterface(arp::rhi::RenderPassSectionEncoding::extension));
        if (parallel && !sectionEncoding) {
            setFailure(report, "RHI-METAL-SURFACE-PARALLEL-EXTENSION");
            return false;
        }
        auto render = parallel ? sectionEncoding->beginRenderPassSections(pass, {2u, 1u, 0u, 4u})
                               : encoder->beginRenderPass(pass);
        if (parallel && render) {
            auto* sections = static_cast<arp::rhi::RenderPassSections*>(
                render.value()->queryInterface(arp::rhi::RenderPassSections::extension));
            const auto empty = [](arp::rhi::RenderPassEncoder&, void*) {};
            if (!sections || sections->executeSections()) {
                setFailure(report, "RHI-METAL-SURFACE-PARALLEL-ADMISSION");
                return false;
            }
            auto workerResult = arp::rhi::Status::failure("RHI-METAL-SURFACE-WORKER");
            std::thread worker([&] {
                workerResult = sections->recordSection(1u, empty, nullptr);
            });
            worker.join();
            if (!workerResult || !sections->recordSection(0u, empty, nullptr)
                || !sections->executeSections() || sections->executeSections()) {
                setFailure(report, "RHI-METAL-SURFACE-PARALLEL-ASSEMBLY");
                return false;
            }
        }
        if (!render || !render.value()->end().ok()
            || !encoder
                ->transition(*image.texture,
                    arp::rhi::ResourceState::ColorAttachment,
                    arp::rhi::ResourceState::Present)
                .ok()) {
            setFailure(report, "RHI-METAL-SURFACE-CLEAR-FAILED");
            return false;
        }
        auto commands = encoder->finish();
        if (!commands) {
            setFailure(report, commands.status().diagnosticId());
            return false;
        }
        if (arp::rhi_metal::inspectMetalRhiNativeCommandStats(*commands.value())
                .nativeParallelRenderSectionCount
            != (parallel ? 2u : 0u)) {
            setFailure(report, "RHI-METAL-SURFACE-PARALLEL-NATIVE-ENCODERS");
            return false;
        }
        const auto submitted = device.queue().submit(*commands.value());
        if (!submitted.ok() || !submitted.completion() || !submitted.completion()->wait()) {
            setFailure(report, "RHI-METAL-SURFACE-SUBMISSION-FAILED");
            return false;
        }
        const auto presented = renderSystem.presentFrame(frame, {submitted.completion()});
        if (!presented.success) {
            setFailure(report, "RHI-METAL-SURFACE-PRESENT-FAILED");
            return false;
        }
        ++report.presentCount;
        ++completedFrames;
        if (lastPresented)
            *lastPresented = frame;
    }
    drainEvents(report, platform, window);
    return true;
}

bool verifyPresentRefusal(arp::platform::RenderSystem& renderSystem)
{
    using namespace arp;
    auto& device = *renderSystem.gpuDevice();
    auto& swapchain = *renderSystem.swapchain();
    const auto frame = swapchain.acquireNextFrame();
    if (!frame.success)
        return false;
    auto image = swapchain.acquiredImage(frame);
    if (!image.success || !image.texture)
        return false;
    if (swapchain.present(frame).diagnostics != "RHI-FRAME-PRESENT-STATE")
        return false;
    core::SharedPtr<const rhi::GpuCompletion> completion;
    {
        rhi::CommandEncoderDesc recording{"PresentRefusalClear"};
        recording.maxResourceOwners = 1u; // The acquired swapchain image.
        auto creation = device.createCommandEncoder(recording);
        if (!creation)
            return false;
        auto encoder = std::move(creation).takeValue();
        rhi::RenderPassDesc pass;
        rhi::RenderPassColorAttachmentDesc color;
        color.target = image.ref.image;
        color.format = image.ref.format;
        color.loadOp = rhi::LoadOp::Clear;
        color.storeOp = rhi::StoreOp::Store;
        color.clearColor = {0.125f, 0.5f, 0.75f, 1.0f};
        pass.colorAttachments.push_back(color);
        if (!encoder
                ->transition(*image.texture,
                    rhi::ResourceState::Undefined,
                    rhi::ResourceState::ColorAttachment)
                .ok())
            return false;
        auto render = encoder->beginRenderPass(pass);
        if (!render || !render.value()->end().ok()
            || !encoder
                ->transition(*image.texture,
                    rhi::ResourceState::ColorAttachment,
                    rhi::ResourceState::Present)
                .ok())
            return false;
        auto commands = encoder->finish();
        if (!commands)
            return false;
        if (swapchain.present(frame).diagnostics != "RHI-FRAME-PRESENT-STATE-PENDING")
            return false;
        const auto submitted = device.queue().submit(*commands.value());
        if (!submitted.accepted())
            return false;
        completion = submitted.completion();
        if (!submitted.ok() || !completion || !completion->wait())
            return false;
    }
    // Exhaust the existing native command capacity; the real drawable-present
    // implementation must refuse before creating/committing its command buffer.
    core::pmr::String diagnostic;
    image.texture.reset();
    device.waitIdle();
    const auto capacity = rhi_metal::inspectSharedMetalRhiCommandCapacity();
    if (capacity.charged >= capacity.capacity)
        return false;
    auto pressure = rhi_metal::reserveSharedMetalRhiCommandCapacity(
        capacity.capacity - capacity.charged, diagnostic);
    if (!pressure)
        return false;
    const auto refused = swapchain.present(frame, {completion});
    if (refused.success || refused.diagnostics != "RHI-METAL-COMMAND-CAPACITY-EXHAUSTED"
        || !swapchain.isFrameAcquired(frame)
        || swapchain.discardFrame(frame).diagnostics != "RHI-METAL-DRAWABLE-WORK-RETAINED")
        return false;
    auto unrelatedOwner = core::makeShared<unsigned>(0u);
    const core::SharedPtr<const rhi::GpuCompletion> alias(unrelatedOwner, completion.get());
    if (swapchain.present(frame).diagnostics != "RHI-FRAME-PRESENT-COMPLETION-MISMATCH"
        || swapchain.present(frame, {alias}).diagnostics != "RHI-FRAME-PRESENT-COMPLETION-MISMATCH")
        return false;
    const auto other = swapchain.acquireNextFrame();
    if (!other.success || other.frameIndex == frame.frameIndex
        || swapchain.acquireNextFrame().status != rhi::AcquireStatus::NotReady
        || !swapchain.discardFrame(other).success)
        return false;
    pressure.reset();
    if (!swapchain.present(frame, {completion}).success || swapchain.isFrameAcquired(frame))
        return false;
    device.waitIdle();
    const auto reused = swapchain.acquireNextFrame();
    return reused.success && reused.frameIndex == frame.frameIndex
        && reused.frameSerial != frame.frameSerial && swapchain.discardFrame(reused).success;
}

bool runWindowScenario(
    arp::platform::WindowSystem& platform, const bool highDensity, Report& report)
{
    auto window = platform.createWindow({
        highDensity ? "arp-macos-metal-surface-2x" : "arp-macos-metal-surface-1x",
        128,
        72,
        false,
        true,
        false,
        highDensity,
    });
    if (!window.valid()) {
        setFailure(report, "RHI-METAL-WINDOW-CREATE-FAILED");
        return false;
    }
    // CTest launches the bundle without Finder activation. Explicitly flush the
    // newly-created Cocoa window before its CAMetalLayer is asked for a drawable.
    window.show();
    window.raise();
    window.sync();
    drainEvents(report, platform, window);
    const auto pixelWidth = window.pixelWidth();
    const auto pixelHeight = window.pixelHeight();
    const auto scale = window.pixelDensity();
    if (highDensity) {
        report.highDensityWindow = true;
        report.highDensityPixelWidth = pixelWidth;
        report.highDensityPixelHeight = pixelHeight;
        report.highDensityScale = scale;
        report.retina2xObserved = scale >= 1.8f;
    } else {
        report.lowDensityWindow = true;
        report.lowDensityPixelWidth = pixelWidth;
        report.lowDensityPixelHeight = pixelHeight;
        report.lowDensityScale = scale;
        report.retina1xObserved = scale <= 1.2f;
    }

    auto renderSystem =
        arp::platform::createDefaultRenderSystem(platform, window, "arp-macos-metal-surface-smoke");
    if (!renderSystem.valid()) {
        setFailure(report, "RHI-METAL-RENDER-SYSTEM-CREATE-FAILED");
        return false;
    }
    report.renderSystemCreated = true;
    report.backendMetal = renderSystem.backend() == arp::rhi::Backend::Metal;
    report.surfaceBacked = renderSystem.capabilities().surfaceBacked;
    if (!report.backendMetal || !report.surfaceBacked) {
        setFailure(report, "RHI-METAL-SURFACE-BACKEND-MISMATCH");
        return false;
    }

    report.presentRefusalRetained = verifyPresentRefusal(renderSystem);
    if (!report.presentRefusalRetained) {
        setFailure(report, "RHI-METAL-PRESENT-REFUSAL-CUSTODY-FAILED");
        return false;
    }
    if (!runFrames(renderSystem, platform, window, report, 120u)) {
        return false;
    }
    report.baseFrames = true;

    for (const arp::rhi::Extent2D extent : {
             arp::rhi::Extent2D{640u, 360u},
             arp::rhi::Extent2D{1u, 1u},
             arp::rhi::Extent2D{128u, 72u},
         }) {
        window.resize(static_cast<int>(extent.width), static_cast<int>(extent.height));
        const auto resized = renderSystem.resize({
            static_cast<std::uint32_t>(window.pixelWidth()),
            static_cast<std::uint32_t>(window.pixelHeight()),
        });
        if (!resized.success || renderSystem.extent().width == 0u
            || renderSystem.extent().height == 0u) {
            setFailure(report, "RHI-METAL-RESIZE-FAILED");
            return false;
        }
        ++report.resizeCount;
        if (!runFrames(renderSystem, platform, window, report, 8u)) {
            return false;
        }
    }
    report.resize = report.resizeCount >= 3u;

    window.minimize();
    window.sync();
    drainEvents(report, platform, window);
    const auto paused = renderSystem.swapchain()->setSurfaceAvailable(false);
    const auto pausedFrame = renderSystem.acquireFrame();
    window.restore();
    window.show();
    window.raise();
    window.sync();
    drainEvents(report, platform, window);
    const auto resumed = renderSystem.swapchain()->setSurfaceAvailable(true);
    const bool pausedCorrectly =
        paused.success && !paused.acquireAllowed && !pausedFrame.success && pausedFrame.surfaceLost;
    const bool resumedCorrectly = resumed.success && resumed.acquireAllowed
        && runFrames(renderSystem, platform, window, report, 8u);
    report.minimizeRestore = pausedCorrectly && resumedCorrectly;
    if (!report.minimizeRestore) {
        setFailure(report, "RHI-METAL-MINIMIZE-RESTORE-FAILED");
        return false;
    }

    window.hide();
    window.sync();
    drainEvents(report, platform, window);
    window.show();
    window.raise();
    window.sync();
    drainEvents(report, platform, window);
    report.focus = report.focusLostEvents > 0u && report.focusGainedEvents > 0u;
    if (!report.focus) {
        // Preserve the focus gap while exercising the independent loss and
        // duplicate-present checks in the current graphical session.
        setFailure(report, "RHI-METAL-FOCUS-TRANSITION-NOT-OBSERVED");
    }

    const auto lost = renderSystem.swapchain()->setSurfaceAvailable(false);
    const auto lostFrame = renderSystem.acquireFrame();
    const auto restored = renderSystem.swapchain()->setSurfaceAvailable(true);
    const bool lossCorrectly = lost.success && lost.releaseSurfaceResources && !lost.acquireAllowed
        && !lostFrame.success && lostFrame.surfaceLost && restored.success
        && restored.acquireAllowed;
    report.surfaceLoss = lossCorrectly;
    if (!lossCorrectly || !runFrames(renderSystem, platform, window, report, 8u)) {
        setFailure(report, "RHI-METAL-SURFACE-LOSS-RECOVERY-FAILED");
        return false;
    }

    arp::rhi::AcquiredFrame reuseFrame;
    if (!runFrames(renderSystem, platform, window, report, 1u, &reuseFrame)) {
        setFailure(report, "RHI-METAL-PRESENT-REUSE-SETUP-FAILED");
        return false;
    }
    const auto secondPresent = renderSystem.presentFrame(reuseFrame);
    report.presentReuseRejected = !secondPresent.success;
    if (!report.presentReuseRejected) {
        setFailure(report, "RHI-METAL-PRESENT-REUSE-NOT-REJECTED");
        return false;
    }
    return report.focus;
}

void writeReport(const Report& report, const bool success)
{
    const auto emit = [&](std::ostream& output) {
        output
            << "{\"success\":" << (success ? "true" : "false") << ",\"runtime\":true"
            << ",\"lowDensityScale\":" << report.lowDensityScale
            << ",\"highDensityScale\":" << report.highDensityScale << ",\"lowDensityPixelExtent\":["
            << report.lowDensityPixelWidth << "," << report.lowDensityPixelHeight << "]"
            << ",\"highDensityPixelExtent\":[" << report.highDensityPixelWidth << ","
            << report.highDensityPixelHeight << "]"
            << ",\"acquireCount\":" << report.acquireCount
            << ",\"presentCount\":" << report.presentCount
            << ",\"notReadyCount\":" << report.notReadyCount
            << ",\"resizeCount\":" << report.resizeCount
            << ",\"focusLostEvents\":" << report.focusLostEvents
            << ",\"focusGainedEvents\":" << report.focusGainedEvents
            << ",\"retina1xObserved\":" << (report.retina1xObserved ? "true" : "false")
            << ",\"retina2xObserved\":" << (report.retina2xObserved ? "true" : "false")
            << ",\"baseFrames\":" << (report.baseFrames ? "true" : "false")
            << ",\"resize\":" << (report.resize ? "true" : "false")
            << ",\"minimizeRestore\":" << (report.minimizeRestore ? "true" : "false")
            << ",\"focus\":" << (report.focus ? "true" : "false")
            << ",\"surfaceLoss\":" << (report.surfaceLoss ? "true" : "false")
            << ",\"destroyRecreate\":" << (report.destroyRecreate ? "true" : "false")
            << ",\"presentReuseRejected\":" << (report.presentReuseRejected ? "true" : "false")
            << ",\"presentRefusalRetained\":" << (report.presentRefusalRetained ? "true" : "false")
            << ",\"explicitVulkanRejected\":" << (report.explicitVulkanRejected ? "true" : "false")
            << ",\"explicitWebGpuRejected\":" << (report.explicitWebGpuRejected ? "true" : "false")
            << ",\"emptySurfaceRejected\":" << (report.emptySurfaceRejected ? "true" : "false")
            << ",\"missingSurfaceRejected\":" << (report.missingSurfaceRejected ? "true" : "false")
            << ",\"diagnosticId\":\"" << report.diagnosticId.c_str() << "\"}\n";
    };
    emit(std::cout);
    if (const char* path = std::getenv("ARP_MACOS_SURFACE_REPORT")) {
        std::ofstream file(path);
        if (file) {
            emit(file);
        }
    }
}

} // namespace

int main()
{
#if !defined(__APPLE__)
    return 0;
#else
    Report report;
    arp::platform::WindowSystem platform;
    const auto initialized = platform.initialize();
    if (!initialized.success) {
        report.diagnosticId = "RHI-METAL-VIDEO-INIT-NOT-RUN";
        writeReport(report, false);
        return 2;
    }
    report.initialized = true;

    const bool lowDensity = runWindowScenario(platform, false, report);
    const bool highDensity = runWindowScenario(platform, true, report);

    // Recreate the complete window/system pair after the first pair has gone
    // out of scope. This checks ownership teardown order independently from
    // the detailed lifecycle sequence above.
    {
        auto window = platform.createWindow(
            {"arp-macos-metal-surface-recreate", 128, 72, false, true, false, true});
        auto renderSystem = window.valid()
            ? arp::platform::createDefaultRenderSystem(
                  platform, window, "arp-macos-metal-surface-recreate")
            : arp::platform::RenderSystem{};
        report.destroyRecreate = window.valid() && renderSystem.valid()
            && runFrames(renderSystem, platform, window, report, 8u);
    }

    auto negativeWindow = platform.createWindow(
        {"arp-macos-metal-surface-negative", 64, 64, true, false, false, false});
    if (negativeWindow.valid()) {
        arp::platform::RenderSystemDesc desc;
        desc.surface.windowSystem = &platform;
        desc.surface.window = &negativeWindow;
        desc.applicationName = "arp-macos-metal-negative";
        desc.backendPreference = arp::platform::BackendPreference::Vulkan;
        const auto vulkan = arp::platform::createRenderSystem(desc);
        report.explicitVulkanRejected = !vulkan.valid() && !vulkan.diagnostics().empty();
        desc.backendPreference = arp::platform::BackendPreference::WebGPU;
        const auto webGpu = arp::platform::createRenderSystem(desc);
        report.explicitWebGpuRejected = !webGpu.valid() && !webGpu.diagnostics().empty();
        desc.backendPreference = arp::platform::BackendPreference::Default;
        const auto emptySurface = arp::platform::createRenderSystem(desc);
        report.emptySurfaceRejected = !emptySurface.valid()
            && emptySurface.diagnostics() == "RHI-METAL-SURFACE-TOKEN-MISSING";
    }
    arp::platform::RenderSystemDesc missingSurface;
    missingSurface.backendPreference = arp::platform::BackendPreference::Default;
    const auto missing = arp::platform::createRenderSystem(missingSurface);
    report.missingSurfaceRejected =
        !missing.valid() && missing.diagnostics() == "RHI-PLATFORM-SURFACE-MISSING";

    const bool lifecycleComplete = lowDensity && highDensity && report.destroyRecreate
        && report.explicitVulkanRejected && report.explicitWebGpuRejected
        && report.emptySurfaceRejected && report.missingSurfaceRejected;
    const bool retinaCoverageComplete = report.retina1xObserved && report.retina2xObserved;
    const bool success = lifecycleComplete && retinaCoverageComplete;
    if (!lifecycleComplete && report.diagnosticId.empty()) {
        report.diagnosticId = "RHI-METAL-SURFACE-LIFECYCLE-INCOMPLETE";
    }
    if (lifecycleComplete && !retinaCoverageComplete) {
        report.diagnosticId = "RHI-METAL-RETINA-DENSITY-NOT-AVAILABLE";
    }
    writeReport(report, success);
    return success ? 0 : lifecycleComplete ? 125 : 1;
#endif
}
