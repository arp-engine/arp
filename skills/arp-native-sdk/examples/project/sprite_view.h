#pragma once
#include "2d/sprite_draw_plan.h"
#include "core/concurrency/callback.h"
#include "core/io/filesystem_path.h"
#include "platform/render_system.h"
#include "platform/renderdoc_capture_scope.h"
#include "renderer/scene_2d_pipeline.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>

namespace project {
// Borrow the extracted scene and its single atlas for the duration of the window.
struct SpriteView {
    static constexpr unsigned width = 640, height = 360;
    arp::resource::ResourceManager& resources;
    arp::resource::ResourceHandle<arp::scene2d::SpriteAtlasResource> atlas;
    const arp::core::pmr::Vector<arp::scene2d::SpriteDrawItem>& items;
    arp::core::Rect2<float> area;
    const char* title;
    const char* diagnosticPrefix;
    unsigned draws = 0;

    int render(const std::filesystem::path& root,
        bool show,
        const arp::core::pmr::String& capturePath,
        const arp::core::SharedCallback<const char*(double)>& sample = {})
    {
        using namespace arp;
        const auto failure = [&](const char* code, const char* details = "") {
            std::fprintf(stderr, "%s%s %s\n", diagnosticPrefix, code, details);
            return 1;
        };
        if (!atlas.ready() || items.empty())
            return failure("NO-SPRITES");
        // Static maps and fixed-time captures reuse the packet. Live animation resamples below.
        const auto count = static_cast<unsigned>(items.size());
        scene2d::SpriteDrawPlan plan(count);
        renderer::SpriteDrawPacket packet(count);
        if (!plan.build(resources, items) || !plan.copyRenderPacket(packet))
            return failure("PACKET");
        const core::Vec2 camera{area.x + area.width / 2, area.y + area.height / 2};
        const float pixelsPerUnit = std::min(width / area.width, height / area.height);
        renderer::Viewport2DMapping mapping;
        if (!mapping.configure(width, height, {width, height}, false)
            || !std::isfinite(pixelsPerUnit) || !std::isfinite(camera.x)
            || !std::isfinite(camera.y))
            return failure("CAMERA");

        platform::WindowSystem windows;
        if (!windows.initialize().success)
            return failure("WINDOW-SYSTEM");
        auto window = windows.createWindow({title, width, height, !show, true, false, false});
        if (!window.valid() || window.pixelWidth() != width || window.pixelHeight() != height)
            return failure("WINDOW");
        const rhi::semantics::UploadStagingMetadataBudget staging{1, 65536};
        auto rendering = platform::createDefaultRenderSystem(
            windows, window, title, rhi::PresentationMode::VSync, nullptr, nullptr, &staging);
        if (!rendering.valid() || !rendering.gpuDevice() || !rendering.swapchain())
            return failure("DEVICE", rendering.diagnostics().c_str());

        const auto draw = [&]() -> int {
            auto& device = *rendering.gpuDevice();
            renderer::Scene2DRendererDesc desc;
            desc.shaderPath = core::FilePath::utf8(root / "shaders" / "scene_2d_sprites.slang");
            desc.maxInstances = count;
            desc.maxAtlases = 1;
            desc.frameSlots = 2;
            renderer::Scene2DRenderPipeline pipeline(std::move(desc));
            const auto created = pipeline.create(
                {device, rendering.colorFormat(), rhi::TextureFormat::Unknown, {width, height}});
            if (!created.success)
                return failure("PIPELINE", created.diagnostics.c_str());
            const auto uploaded = pipeline.prepareAtlas(atlas.get()->renderImage());
            if (!uploaded.success)
                return failure("ATLAS", uploaded.diagnostics.c_str());
            render_graph::FrameGraph graph(
                device, nullptr, render_graph::FrameGraph::BarrierTracing::Disabled);
            graph.reserveBuildStorage(2, 1, 1);
            platform::RenderDocCaptureScope capture;
            platform::WindowEventBatch events;
            const auto start = std::chrono::steady_clock::now();
            for (std::uint64_t index = 0; show || index < 3; ++index) {
                events.clear();
                windows.pumpEvents(events);
                for (const auto& event : events.windowEvents)
                    if (event.type == platform::WindowEventType::CloseRequested)
                        return show ? 0 : failure("CLOSED");
                if (window.pixelWidth() != width || window.pixelHeight() != height)
                    return failure("WINDOW");
                if (show && sample) {
                    const double seconds =
                        std::chrono::duration<double>(std::chrono::steady_clock::now() - start)
                            .count();
                    if (const auto* issue = sample(seconds)) {
                        std::fprintf(stderr, "%s\n", issue);
                        return 1;
                    }
                    if (!plan.build(resources, items) || !plan.copyRenderPacket(packet))
                        return failure("PACKET");
                }
                const bool capturing = index == 1 && !capturePath.empty();
                if (capturing && !capture.begin(capturePath))
                    return failure("CAPTURE-BEGIN");
                const auto frame = rendering.swapchain()->acquireNextFrame();
                if (!frame.success)
                    return failure("ACQUIRE");
                auto image = rendering.swapchain()->acquiredImage(frame);
                if (!image.success || !image.texture)
                    return failure("IMAGE");
                const auto rendered = pipeline.renderGraphFrame(
                    graph, std::move(image), packet, mapping, camera, pixelsPerUnit, index);
                if (!rendered.success)
                    return failure("GRAPH", rendered.diagnostics.c_str());
                if (!graph.submissionCompletion()
                    || !rendering.swapchain()
                        ->present(frame, {graph.submissionCompletion()})
                        .success)
                    return failure("PRESENT");
                if (capturing && !capture.end())
                    return failure("CAPTURE-END");
            }
            draws = pipeline.lastDrawCount();
            return 0;
        };
        int status;
        try {
            status = draw();
        } catch (const std::exception& e) {
            status = failure("GRAPH", e.what());
        }
        rhi::semantics::ShutdownDrainRequest drain;
        drain.deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        const auto drained = rendering.drainGpuForShutdown(drain);
        return drained.completed() ? status : failure("DRAIN", drained.diagnosticId.c_str());
    }
};
} // namespace project
