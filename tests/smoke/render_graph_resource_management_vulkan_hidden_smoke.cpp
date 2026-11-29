#include "../fixtures/renderdoc_capture.h"
#include "../fixtures/vulkan_headless_runtime.h"
#include "../fixtures/vulkan_wsi_failure_retention_fixture.h"
#include "platform/render_system.h"
#include "renderer/render_graph/frame_graph_compile_cache.h"
#include "renderer/render_graph/render_graph.h"
#include "rhi/backends/vulkan/vulkan_device.h"
#include "rhi/frontend/memory/memory_shutdown_drain.h"
#include "tests/fixtures/render_graph_resource_management_smoke.h"

#include <array>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <stdexcept>
#include <thread>

using arp::tests::RenderDocCaptureScope;

namespace {
// Test-only native lowering for RenderPassSections/1. Keep the first recorder
// open until the second has finished to exercise reverse publication order.
int runParallelSecondaryPrototype()
{
    arp::tests::VulkanHeadlessRuntime native;
    const auto& runtime = native.runtime();
    if (!runtime || runtime->timestampQueryDiagnostic()) {
        std::puts("Vulkan parallel secondaries prototype requires a native timestamp queue");
        return 77;
    }
    const auto device = native.device();
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    VkRenderPassCreateInfo passInfo{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    passInfo.subpassCount = 1u;
    passInfo.pSubpasses = &subpass;
    VkRenderPass pass = VK_NULL_HANDLE;
    assert(vkCreateRenderPass(device, &passInfo, nullptr, &pass) == VK_SUCCESS);
    VkFramebufferCreateInfo framebufferInfo{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    framebufferInfo.renderPass = pass;
    framebufferInfo.width = framebufferInfo.height = framebufferInfo.layers = 1u;
    VkFramebuffer framebuffer = VK_NULL_HANDLE;
    assert(vkCreateFramebuffer(device, &framebufferInfo, nullptr, &framebuffer) == VK_SUCCESS);

    VkQueryPoolCreateInfo queryInfo{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
    queryInfo.queryType = VK_QUERY_TYPE_TIMESTAMP;
    queryInfo.queryCount = 2u;
    VkQueryPool queries = VK_NULL_HANDLE;
    assert(vkCreateQueryPool(device, &queryInfo, nullptr, &queries) == VK_SUCCESS);

    std::array<VkCommandPool, 3> pools{};
    std::array<VkCommandBuffer, 2> sections{};
    auto allocate = [&](std::size_t poolIndex, VkCommandBufferLevel level) {
        VkCommandPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        poolInfo.queueFamilyIndex = runtime->graphicsQueueFamilyIndex();
        auto& pool = pools[poolIndex];
        assert(vkCreateCommandPool(device, &poolInfo, nullptr, &pool) == VK_SUCCESS);
        VkCommandBufferAllocateInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        info.commandPool = pool;
        info.level = level;
        info.commandBufferCount = 1u;
        VkCommandBuffer command = VK_NULL_HANDLE;
        assert(vkAllocateCommandBuffers(device, &info, &command) == VK_SUCCESS);
        return command;
    };

    std::mutex coordination;
    std::condition_variable ready;
    bool firstRecording = false;
    bool secondFinished = false;
    const auto record = [&](std::uint32_t i) {
        const auto command = allocate(i + 1u, VK_COMMAND_BUFFER_LEVEL_SECONDARY);
        VkCommandBufferInheritanceInfo inheritance{
            VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO};
        inheritance.renderPass = pass;
        inheritance.framebuffer = framebuffer;
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT
            | VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT;
        begin.pInheritanceInfo = &inheritance;
        assert(vkBeginCommandBuffer(command, &begin) == VK_SUCCESS);
        {
            std::unique_lock lock(coordination);
            if (i == 0u) {
                firstRecording = true;
                ready.notify_one();
                ready.wait(lock, [&] {
                    return secondFinished;
                });
            } else {
                ready.wait(lock, [&] {
                    return firstRecording;
                });
            }
        }
        vkCmdWriteTimestamp(command, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, queries, i);
        assert(vkEndCommandBuffer(command) == VK_SUCCESS);
        sections[i] = command;
        if (i == 1u) {
            std::lock_guard lock(coordination);
            secondFinished = true;
            ready.notify_one();
        }
    };
    std::thread first(record, 0u);
    std::thread second(record, 1u);
    const auto primary = allocate(0u, VK_COMMAND_BUFFER_LEVEL_PRIMARY);
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    assert(vkBeginCommandBuffer(primary, &begin) == VK_SUCCESS);
    vkCmdResetQueryPool(primary, queries, 0u, queryInfo.queryCount);
    VkRenderPassBeginInfo renderBegin{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    renderBegin.renderPass = pass;
    renderBegin.framebuffer = framebuffer;
    renderBegin.renderArea.extent = {1u, 1u};
    vkCmdBeginRenderPass(primary, &renderBegin, VK_SUBPASS_CONTENTS_SECONDARY_COMMAND_BUFFERS);
    first.join();
    second.join();
    vkCmdExecuteCommands(primary, static_cast<std::uint32_t>(sections.size()), sections.data());
    vkCmdEndRenderPass(primary);
    assert(vkEndCommandBuffer(primary) == VK_SUCCESS);

    VkFenceCreateInfo fenceInfo{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkFence fence = VK_NULL_HANDLE;
    assert(vkCreateFence(device, &fenceInfo, nullptr, &fence) == VK_SUCCESS);
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount = 1u;
    submit.pCommandBuffers = &primary;
    assert(vkQueueSubmit(runtime->graphicsQueue(), 1u, &submit, fence) == VK_SUCCESS);
    constexpr std::uint64_t timeoutNs = 5'000'000'000ull;
    assert(vkWaitForFences(device, 1u, &fence, VK_TRUE, timeoutNs) == VK_SUCCESS);
    std::array<std::uint64_t, 2> timestamps{};
    assert(vkGetQueryPoolResults(device,
               queries,
               0u,
               queryInfo.queryCount,
               sizeof(timestamps),
               timestamps.data(),
               sizeof(timestamps[0]),
               VK_QUERY_RESULT_64_BIT)
        == VK_SUCCESS);
    assert(timestamps[0] <= timestamps[1]);
    vkDestroyFence(device, fence, nullptr);
    for (const auto pool : pools)
        vkDestroyCommandPool(device, pool, nullptr);
    vkDestroyQueryPool(device, queries, nullptr);
    vkDestroyFramebuffer(device, framebuffer, nullptr);
    vkDestroyRenderPass(device, pass, nullptr);
    std::puts(
        "Vulkan parallel secondaries: reverse recording completion, ordered GPU execution PASS");
    return 0;
}
} // namespace

int main(int argc, char** argv)
{
    if (argc == 2 && std::strcmp(argv[1], "--parallel-secondary-prototype") == 0)
        return runParallelSecondaryPrototype();
    {
        arp::platform::RenderSystemDesc unsupported;
        unsupported.backendPreference = arp::platform::BackendPreference::WebGL;
        auto refused = arp::platform::createRenderSystem(unsupported);
        assert(!refused.valid() && refused.backend() == arp::rhi::Backend::Null);
        assert(!refused.capabilities().canRender);
        assert(refused.diagnostics() == "RHI-WEBGL1-RENDERSYSTEM-UNAVAILABLE");
        assert(!refused.gpuDevice() && !refused.swapchain());
    }
    if (argc == 2 && std::strcmp(argv[1], "--feature-gate-only") == 0) {
        std::puts("WebGl1Graphics/1 original production factory refusal: PASS");
        return 0;
    }
    if (argc == 2 && std::strcmp(argv[1], "--wsi-failure-retention") == 0)
        return arp::tests::VulkanWsiFailureRetentionFixture::run();
    if (argc == 2 && std::strcmp(argv[1], "--wsi-maintenance-failure-retention") == 0)
        return arp::tests::VulkanWsiFailureRetentionFixture::run(true);
    if (argc == 2 && std::strcmp(argv[1], "--wsi-deferred-acquire") == 0)
        return arp::tests::VulkanWsiFailureRetentionFixture::run(false, true);
    if (argc == 2 && std::strcmp(argv[1], "--wsi-maintenance-deferred-acquire") == 0)
        return arp::tests::VulkanWsiFailureRetentionFixture::run(true, true);
    assert(argc == 1);
    arp::platform::WindowSystem platform;
    assert(!platform.vulkanGetInstanceProcAddr());
    const auto initialized = platform.initialize();
    if (!initialized.success) {
        std::fprintf(
            stderr, "Vulkan hidden smoke unavailable: %s\n", initialized.diagnostics.c_str());
        return 0;
    }
    const auto startupResolver = platform.vulkanGetInstanceProcAddr();
    assert(startupResolver);
    assert(platform.initialize().success);
    assert(platform.vulkanGetInstanceProcAddr() == startupResolver);
    auto window =
        platform.createWindow({"RenderGraphResourceManagementVulkanSmoke", 320, 180, true, true});
    if (!window.valid()) {
        std::fprintf(stderr, "Vulkan hidden smoke unavailable: window creation failed\n");
        return 0;
    }
    auto renderSystem = arp::platform::createDefaultRenderSystem(
        platform, window, "RenderGraphResourceManagementVulkanSmoke");
    if (!renderSystem.valid() || renderSystem.backend() != arp::rhi::Backend::Vulkan) {
        std::fprintf(
            stderr, "Vulkan hidden smoke unavailable: %s\n", renderSystem.diagnostics().c_str());
        return 0;
    }
    auto* device = renderSystem.gpuDevice();
    auto* swapchain = renderSystem.swapchain();
    assert(device);
    assert(swapchain);
    const auto capabilities = device->capabilities();
    assert(capabilities.core.graphics);
    assert(capabilities.explicitFeatures.explicitBarriers);
    assert(capabilities.memory.deviceLocal && capabilities.memory.hostVisible);
    assert(capabilities.swapchain.requestedImageCount > 0u);
    assert(capabilities.swapchain.maxFramesInFlight > 0u);
    assert(!capabilities.features.computeDispatch || capabilities.core.compute);
    assert(capabilities.features.transientAliasing);
    std::fprintf(stderr,
        "[device-capability-seed] graphics=%u compute=%u deviceLocal=%u hostVisible=%u request=%u slots=%u\n",
        unsigned(capabilities.core.graphics),
        unsigned(capabilities.core.compute),
        unsigned(capabilities.memory.deviceLocal),
        unsigned(capabilities.memory.hostVisible),
        capabilities.swapchain.requestedImageCount,
        capabilities.swapchain.maxFramesInFlight);
    RenderDocCaptureScope capture;
    arp::render_graph::RenderGraphResourceManagementSmokeRunner runner(*device, swapchain);
    const auto report = runner.run({2, {64, 64, 1}, arp::rhi::TextureFormat::Rgba8Unorm});
    if (!report.success) {
        std::fprintf(stderr,
            "Vulkan resource-management smoke failed: %s frames=%u handoffs=%llu "
            "premature=%llu barriers=%llu fallbacks=%llu final=%d budget=%d "
            "hits=%llu evictions=%llu pending=%u cached=%llu budgetBytes=%llu\n",
            report.diagnostics.c_str(),
            report.completedFrameCount,
            static_cast<unsigned long long>(report.aliasHandoffCount),
            static_cast<unsigned long long>(report.prematureReuseCount),
            static_cast<unsigned long long>(report.barrierFailureCount),
            static_cast<unsigned long long>(report.fallbackCount),
            report.externalFinalStateCorrect ? 1 : 0,
            report.budgetWithinBounds ? 1 : 0,
            static_cast<unsigned long long>(report.pool.hitCount),
            static_cast<unsigned long long>(report.pool.evictionCount),
            report.pool.pendingResourceCount,
            static_cast<unsigned long long>(report.pool.cachedBytes),
            static_cast<unsigned long long>(report.pool.byteBudget));
        return 1;
    }
    assert(report.aliasHandoffCount == report.requestedFrameCount);
    assert(report.prematureReuseCount == 0);
    assert(report.barrierFailureCount == 0);
    assert(report.fallbackCount == 0);
    assert(report.budgetWithinBounds);
    const auto nativeStats = arp::rhi_vulkan::inspectVulkanRhiNativeResourceStats(*device);
    assert(nativeStats.nativeSwapchainSubmitWaitCount == report.requestedFrameCount);
    assert(nativeStats.nativeSwapchainSubmitSignalCount == report.requestedFrameCount);
    assert(nativeStats.nativeSwapchainPresentCount == report.requestedFrameCount);
    {
        namespace rg = arp::render_graph;
        namespace rhi = arp::rhi;
        rg::FrameGraph graph(*device);
        rhi::CommandEncoderDesc encoder{"SectionedRenderPass"};
        encoder.maxResourceOwners = 4u;
        graph.setCommandEncoderDesc(std::move(encoder));
        rhi::TextureDesc texture;
        texture.label = "SectionedRenderPassColor";
        texture.extent = {16u, 16u, 1u};
        texture.format = rhi::TextureFormat::Rgba8Unorm;
        texture.usage = rhi::TextureUsage::RenderAttachment;
        const auto color = graph.createTexture(texture);
        graph.addPass("SectionedRenderPass")
            .externalSideEffects()
            .writeAttachment(
                color, rhi::ResourceState::ColorAttachment, rhi::LoadOp::Clear, rhi::StoreOp::Store)
            .renderPassSections({2u, 1u, 0u, 4u})
            .executeRenderPass([](rg::RenderPassContext& ctx) {
                auto& pass = ctx.renderPass();
                auto* sections = static_cast<rhi::RenderPassSections*>(
                    pass.queryInterface(rhi::RenderPassSections::extension));
#if defined(__MINGW32__) && !defined(_GLIBCXX_ATOMIC_WORD_BUILTINS)
                assert(!sections);
                return;
#endif
                assert(sections);
                assert(!pass.draw(3u, 1u, 0u, 0u).ok());
                const auto record = [](rhi::RenderPassEncoder&, void*) {};
                assert(!sections->executeSections());
                std::thread worker([&] {
                    sections->recordSection(1u, record, nullptr).requireSuccess();
                });
                worker.join();
                assert(!sections->recordSection(1u, record, nullptr));
                sections->recordSection(0u, record, nullptr).requireSuccess();
                sections->executeSections().requireSuccess();
                assert(!sections->executeSections());
            });
        graph.execute();
        assert(graph.lastExecutionSubmitted());
        graph.resetForNextFrame();
#if !defined(__MINGW32__) || defined(_GLIBCXX_ATOMIC_WORD_BUILTINS)
        struct FailedSection final : std::runtime_error {
            FailedSection() : std::runtime_error("injected section recording failure") {}
        };

        enum class FailurePoint { BeforeRecording, InCallback, InvalidDraw };
        for (const auto failure :
            {FailurePoint::BeforeRecording, FailurePoint::InCallback, FailurePoint::InvalidDraw}) {
            rhi::CommandEncoderDesc failingEncoder{"FailingSectionedRenderPass"};
            failingEncoder.maxResourceOwners = 4u;
            graph.setCommandEncoderDesc(std::move(failingEncoder));
            graph.addPass("FailingSectionedRenderPass")
                .externalSideEffects()
                .writeAttachment(graph.createTexture(texture),
                    rhi::ResourceState::ColorAttachment,
                    rhi::LoadOp::Clear,
                    rhi::StoreOp::Store)
                .renderPassSections({2u, 1u, 0u, 4u})
                .executeRenderPass([failure](rg::RenderPassContext& ctx) {
                    auto& pass = ctx.renderPass();
                    auto* sections = static_cast<rhi::RenderPassSections*>(
                        pass.queryInterface(rhi::RenderPassSections::extension));
                    assert(sections);
                    if (failure == FailurePoint::BeforeRecording)
                        throw FailedSection{};
                    const auto record = [](rhi::RenderPassEncoder&, void*) {};
                    sections->recordSection(0u, record, nullptr).requireSuccess();
                    if (failure == FailurePoint::InvalidDraw) {
                        const auto invalid = sections->recordSection(
                            1u,
                            [](rhi::RenderPassEncoder& child, void*) {
                                assert(!child.draw(3u, 1u, 0u, 0u));
                            },
                            nullptr);
                        assert(invalid.diagnosticIdView() == "RHI-VULKAN-DRAW-REQUIRES-PIPELINE");
                        sections->executeSections().requireSuccess();
                    }
                    try {
                        sections->recordSection(
                            1u,
                            [](rhi::RenderPassEncoder&, void*) {
                                throw FailedSection{};
                            },
                            nullptr);
                        assert(false);
                    } catch (const FailedSection&) {
                        const auto incomplete = sections->executeSections();
                        assert(!incomplete
                            && incomplete.diagnosticIdView() == "RHI-GRAPHICS-SECTION-NOT-SEALED");
                        assert(!sections->recordSection(1u, record, nullptr));
                        throw;
                    }
                });
            try {
                graph.execute();
                assert(false);
            } catch (const FailedSection&) {
                assert(failure != FailurePoint::InvalidDraw);
                assert(!graph.lastExecutionSubmitted());
                assert(!graph.submissionCompletion());
            } catch (const arp::core::DiagnosticError& error) {
                assert(failure == FailurePoint::InvalidDraw);
                assert(std::string_view(error.what()) == "RHI-GRAPHICS-SECTION-NOT-SEALED");
                assert(!graph.lastExecutionSubmitted());
                assert(!graph.submissionCompletion());
            }
            graph.resetForNextFrame();
        }
#endif
        graph.addPass("ReusedInlineRenderPass")
            .externalSideEffects()
            .writeAttachment(graph.createTexture(texture),
                rhi::ResourceState::ColorAttachment,
                rhi::LoadOp::Clear,
                rhi::StoreOp::Store)
            .executeRenderPass([](rg::RenderPassContext& ctx) {
                assert(!ctx.renderPass().queryInterface(rhi::RenderPassSections::extension));
            });
        rhi::CommandEncoderDesc inlineEncoder{"ReusedInlineRenderPass"};
        inlineEncoder.maxResourceOwners = 4u;
        graph.setCommandEncoderDesc(std::move(inlineEncoder));
        graph.execute();
        assert(graph.lastExecutionSubmitted());
        std::puts("RenderGraph Vulkan section admission, reverse publication and abort: PASS");
    }
    if (device->timestampQueriesSupported()) {
        namespace rg = arp::render_graph;
        namespace rhi = arp::rhi;
        rg::FrameGraph graph(*device);
        graph.setPassCullingEnabled(false);
        rhi::CommandEncoderDesc encoder{"DuplicatePassTiming"};
        encoder.maxResourceOwners = 2u;
        graph.setCommandEncoderDesc(std::move(encoder));
        rhi::TextureDesc texture;
        texture.label = "DuplicatePassTimingColor";
        texture.extent = {16u, 16u, 1u};
        texture.format = rhi::TextureFormat::Rgba8Unorm;
        texture.usage = rhi::TextureUsage::RenderAttachment;
        const auto color = graph.createTexture(texture);
        const auto data =
            graph.createBuffer({"DuplicatePassTimingData", 64u, rhi::ResourceUsage::StorageBuffer});
        unsigned recorded = 0;
        for (unsigned i = 0; i < 2; ++i) {
            auto pass = graph.addPass("DuplicatePassTiming");
            if (i == 0u)
                pass.write(data, rhi::ResourceState::ShaderWrite);
            else
                pass.read(data, rhi::ResourceState::ShaderRead);
            pass.writeAttachment(color,
                    rhi::ResourceState::ColorAttachment,
                    rhi::LoadOp::Clear,
                    rhi::StoreOp::Store)
                .executeRenderPass([&](rg::RenderPassContext&) {
                    ++recorded;
                });
        }
        graph.setGpuTimingPassScopes({{"DuplicatePassTiming", 1u}});
        rg::FrameGraphCompileCache cache(*device, 1u, true);
        graph.execute(*cache.compile(graph));
        if (!graph.lastExecutionSubmitted() || recorded != 2u
            || cache.parallelDependencyCompiles() != 1u)
            return 1;
        std::puts("Vulkan GPU timing with repeated FrameGraph pass labels: PASS");
    }
    arp::rhi::semantics::ShutdownDrainRequest drainRequest;
    drainRequest.deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    const auto drain = renderSystem.drainGpuForShutdown(drainRequest);
    if (!drain.completed()) {
        std::fprintf(
            stderr, "Vulkan bounded shutdown drain failed: %s\n", drain.diagnosticId.c_str());
        return 1;
    }
    assert(drain.outcome == arp::rhi::semantics::ShutdownDrainOutcome::Native);
    renderSystem.waitGpuIdle();
    capture.end();

    window.resize(400, 225);
    const auto resized = renderSystem.resize({
        static_cast<std::uint32_t>(window.pixelWidth()),
        static_cast<std::uint32_t>(window.pixelHeight()),
    });
    if (!resized.success) {
        std::fprintf(stderr, "Vulkan bounded resize failed: %s\n", resized.diagnostics.c_str());
        return 1;
    }
    arp::render_graph::RenderGraphResourceManagementSmokeRunner resizedRunner(
        *device, renderSystem.swapchain());
    const auto resizedReport =
        resizedRunner.run({2, {64, 64, 1}, arp::rhi::TextureFormat::Rgba8Unorm});
    if (!resizedReport.success) {
        std::fprintf(
            stderr, "Vulkan post-resize render failed: %s\n", resizedReport.diagnostics.c_str());
        return 1;
    }
    window.resize(480, 270);
    const auto busyResize = renderSystem.resize({
        static_cast<std::uint32_t>(window.pixelWidth()),
        static_cast<std::uint32_t>(window.pixelHeight()),
    });
    if (!busyResize.success) {
        std::fprintf(
            stderr, "Vulkan in-flight resize failed: %s\n", busyResize.diagnostics.c_str());
        return 1;
    }
    arp::render_graph::RenderGraphResourceManagementSmokeRunner finalRunner(
        *device, renderSystem.swapchain());
    const auto finalReport = finalRunner.run({2, {64, 64, 1}, arp::rhi::TextureFormat::Rgba8Unorm});
    if (!finalReport.success) {
        std::fprintf(stderr,
            "Vulkan second post-resize render failed: %s\n",
            finalReport.diagnostics.c_str());
        return 1;
    }
    drainRequest.deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    const auto resizedDrain = renderSystem.drainGpuForShutdown(drainRequest);
    if (!resizedDrain.completed()) {
        std::fprintf(
            stderr, "Vulkan post-resize drain failed: %s\n", resizedDrain.diagnosticId.c_str());
        return 1;
    }
    return 0;
}
