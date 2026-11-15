#include "../fixtures/conformance_clear_fixture.h"
#include "../fixtures/renderdoc_capture.h"
#include "core/io/file_io.h"
#include "platform/render_system.h"
#include "renderer/render_graph/compiled_frame_graph.h"
#include "renderer/render_graph/render_graph.h"
#include "rhi/backends/null/null_backend.h"
#include "rhi/backends/vulkan/vulkan_device.h"
#include "rhi/conformance/clear_workload.h"
#include "rhi/frontend/memory/memory_shutdown_drain.h"

#include <cassert>
#include <chrono>
#include <cstdio>
#include <cstring>

namespace {
void render(arp::rhi::GpuDevice& device,
    arp::rhi::Swapchain& surface,
    const arp::rhi::ConformanceClearFrame& frame)
{
    using namespace arp;
    const auto acquired = surface.acquireNextFrame();
    assert(acquired.success);
    auto image = surface.acquiredImage(acquired);
    assert(image.success && image.texture);
    const auto& shape = image.texture->desc();
    std::fprintf(stderr,
        "[conformance-extent] requested=%ux%u actual=%ux%u\n",
        frame.extent.width,
        frame.extent.height,
        shape.extent.width,
        shape.extent.height);
    assert(shape.extent.width == frame.extent.width && shape.extent.height == frame.extent.height);
    assert(shape.format == rhi::TextureFormat::Rgba8Unorm
        || shape.format == rhi::TextureFormat::Bgra8Unorm);
    render_graph::FrameGraph graph(device);
    rhi::CommandEncoderDesc recording{"Conformance.Clear"};
    recording.maxResourceOwners = 1u; // Acquired color texture.
    graph.setCommandEncoderDesc(std::move(recording));
    const auto target = graph.importSwapchainTexture(std::move(image.texture), image.ref);
    graph.addPass("ConformanceClearWorkload/1")
        .writeAttachment(target,
            rhi::ResourceState::ColorAttachment,
            rhi::LoadOp::Clear,
            rhi::StoreOp::Store,
            {},
            frame.clearColor())
        .executeRenderPass([](render_graph::RenderPassContext&) {});
    graph.execute();
    assert(graph.texture(target).state() == rhi::ResourceState::Present);
    assert(surface.present(acquired).success);
}
} // namespace

int main(int argc, char** argv)
{
    using namespace arp;
    assert(argc == 3 || argc == 4);
    const bool negatives = argc == 4 && std::strcmp(argv[3], "--negatives") == 0;
    assert(argc == 3 || negatives);
    const bool validator = std::strcmp(argv[1], "--null") == 0;
    assert(validator || std::strcmp(argv[1], "--vulkan") == 0);
    constexpr rhi::ConformanceWorkloadBudget budget{8192, 4096, 3};
    const auto source = core::readTextFile(argv[2], budget.maxYamlBytes);
    assert(source.success);
    const char* id = nullptr;
    const auto workload = rhi::ConformanceClearWorkload::parse(source.text, budget, id);
    assert(workload && !id);
    if (validator) {
        auto device = rhi::createNullDevice();
        assert(device);
        for (const auto& frame : workload->frames()) {
            auto surface = device
                               ->createSwapchain({"ConformanceClearWorkload/1",
                                   frame.extent,
                                   rhi::TextureFormat::Rgba8Unorm,
                                   2})
                               .takeValue();
            assert(surface);
            render(*device, *surface, frame);
        }
    } else {
        platform::WindowSystem windows;
        if (!windows.initialize().success)
            return 77;
        const auto first = workload->frames()[0].extent;
        auto window = windows.createWindow({"ConformanceClearWorkload/1",
            int(first.width),
            int(first.height),
            true,
            true,
            true,
            false});
        if (!window.valid())
            return 77;
        auto system =
            platform::createDefaultRenderSystem(windows, window, "ConformanceClearWorkload/1");
        if (!system.valid() || system.backend() != rhi::Backend::Vulkan)
            return 77;
        if (negatives) {
            tests::ConformanceClearFixture::verify(
                *system.gpuDevice(), *system.swapchain(), *workload);
            std::puts("readinessPromoted: false");
            return 0;
        }
        tests::RenderDocCaptureScope capture;
        for (const auto& frame : workload->frames()) {
            window.resize(int(frame.extent.width), int(frame.extent.height));
            const auto resized = system.resize(frame.extent);
            assert(resized.success);
            render(*system.gpuDevice(), *system.swapchain(), frame);
            const auto native =
                rhi_vulkan::inspectVulkanRhiNativeResourceStats(*system.gpuDevice());
            assert(native.nativeSwapchainPresentCount > 0u);
            assert(native.nativeRenderPassBeginRecordCount > 0u);
            assert(!native.hiddenWindowRenderOutputHashCaptured);
            assert(native.deterministicRenderOutputHash == 0u);
            assert(native.renderOutputHashCaptureCount == 0u);
            assert(!native.renderOutputHashIncludesNativePresent);
            assert(std::strcmp(native.renderOutputEvidenceDiagnostic,
                       rhi::semantics::RenderOutputObservationContract::unavailableDiagnostic)
                == 0);
            rhi::semantics::ShutdownDrainRequest drain;
            drain.deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
            assert(system.drainGpuForShutdown(drain).completed());
        }
    }
    std::printf(
        "type: ConformanceClearExecution\ncontractVersion: 2\nworkloadSha256: %.*s\nframes: %zu\nvalidatorOnly: %s\noutputEvidenceClaimed: false\nsealedNativeReceipt: false\nvisualEvidenceSource: %s\nreadinessPromoted: false\n",
        int(workload->sourceSha256().size()),
        workload->sourceSha256().data(),
        workload->frames().size(),
        validator ? "true" : "false",
        validator ? "UnavailableValidatorOnly" : "ExternalRenderDoc");
}
