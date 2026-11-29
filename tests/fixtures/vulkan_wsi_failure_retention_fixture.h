#pragma once

#include "platform/native/vulkan_runtime_bootstrap.h"
#include "rhi/backends/vulkan/vulkan_native_commands.h"
#include "rhi/backends/vulkan/vulkan_swapchain_retirement.h"
#include "rhi/frontend/memory/memory_shutdown_drain.h"
#include "tests/fixtures/render_graph_resource_management_smoke.h"
#include "tests/fixtures/vulkan_heap_owner_fixture.h"

#include <algorithm>
#include <cassert>
#include <cstdio>
#include <cstring>

namespace arp::tests {

// Original platform bootstrap and backend factories, actual surface/device and
// native acquire/submit/present. Interception only withholds completion or returns
// errors; it never manufactures a successful native payload or completion.
class VulkanWsiFailureRetentionFixture final {
    inline static PFN_vkGetDeviceProcAddr resolver_ = nullptr;
    inline static VkDevice nativeDevice_ = VK_NULL_HANDLE;
    inline static bool failWait_ = false, failIdle_ = false, failPresent_ = false;
    inline static VkResult createSwapchainFailure_ = VK_SUCCESS;
    inline static unsigned acquireCalls_ = 0, presentCalls_ = 0, idleCalls_ = 0;
    inline static bool observeDeferredAcquire_ = false, hideAcquireFence_ = false;
    inline static VkSemaphore deferredSemaphore_ = VK_NULL_HANDLE;
    inline static std::array<VkFence, 2> deferredFences_{};
    inline static unsigned acquireFenceWaits_ = 0, deferredSubmits_ = 0;
    inline static unsigned createdFences_ = 0;
    inline static unsigned destroyedSwapchains_ = 0, destroyedSemaphores_ = 0, destroyedFences_ = 0;
    inline static bool watchCreations_ = false;
    inline static std::array<VkSemaphore, 4> watchedSemaphores_{};
    inline static std::array<VkFence, 2> watchedFences_{};
    inline static VkSwapchainKHR watchedSwapchain_ = VK_NULL_HANDLE;
    inline static unsigned watchedSemaphoreCount_ = 0, watchedFenceCount_ = 0;
    inline static unsigned watchedSemaphoreDestruction_ = 0, watchedFenceDestruction_ = 0,
                           watchedSwapchainDestruction_ = 0;

    template <typename T> static T original(const char* name)
    {
        return reinterpret_cast<T>(resolver_(nativeDevice_, name));
    }

    static VKAPI_ATTR VkResult VKAPI_CALL acquire(VkDevice device,
        VkSwapchainKHR swapchain,
        std::uint64_t timeout,
        VkSemaphore semaphore,
        VkFence fence,
        std::uint32_t* index)
    {
        ++acquireCalls_;
        const auto result = original<PFN_vkAcquireNextImageKHR>("vkAcquireNextImageKHR")(
            device, swapchain, timeout, semaphore, fence, index);
        if (observeDeferredAcquire_ && (result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR)) {
            deferredSemaphore_ = semaphore;
            if (std::find(deferredFences_.begin(), deferredFences_.end(), fence)
                == deferredFences_.end()) {
                const auto free =
                    std::find(deferredFences_.begin(), deferredFences_.end(), VkFence{});
                assert(free != deferredFences_.end());
                *free = fence;
            }
        }
        return result;
    }

    static VKAPI_ATTR VkResult VKAPI_CALL wait(VkDevice device,
        std::uint32_t count,
        const VkFence* fences,
        VkBool32 all,
        std::uint64_t timeout)
    {
        if (failWait_)
            return VK_TIMEOUT;
        if (observeDeferredAcquire_ && count == 1u
            && std::find(deferredFences_.begin(), deferredFences_.end(), fences[0])
                != deferredFences_.end()) {
            if (timeout)
                ++acquireFenceWaits_;
            else if (hideAcquireFence_)
                return VK_TIMEOUT;
        }
        return original<PFN_vkWaitForFences>("vkWaitForFences")(
            device, count, fences, all, timeout);
    }

    static VKAPI_ATTR VkResult VKAPI_CALL submit(
        VkQueue queue, std::uint32_t count, const VkSubmitInfo* submissions, VkFence fence)
    {
        if (observeDeferredAcquire_ && deferredSemaphore_) {
            for (std::uint32_t n = 0; n < count; ++n) {
                const auto& submission = submissions[n];
                for (std::uint32_t slot = 0; slot < submission.waitSemaphoreCount; ++slot) {
                    if (submission.pWaitSemaphores[slot] != deferredSemaphore_)
                        continue;
                    assert(
                        submission.pWaitDstStageMask[slot] == VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
                    assert(acquireFenceWaits_ == 0u);
                    ++deferredSubmits_;
                }
            }
        }
        return original<PFN_vkQueueSubmit>("vkQueueSubmit")(queue, count, submissions, fence);
    }

    static VKAPI_ATTR VkResult VKAPI_CALL idle(VkDevice device)
    {
        ++idleCalls_;
        if (failIdle_)
            return VK_ERROR_OUT_OF_HOST_MEMORY;
        return original<PFN_vkDeviceWaitIdle>("vkDeviceWaitIdle")(device);
    }

    static VKAPI_ATTR VkResult VKAPI_CALL present(VkQueue queue, const VkPresentInfoKHR* info)
    {
        ++presentCalls_;
        const auto actual = original<PFN_vkQueuePresentKHR>("vkQueuePresentKHR")(queue, info);
        // Native work really occurred; hide its successful return to test the
        // pessimistic unknown-result path without issuing an invalid present.
        return failPresent_ && (actual == VK_SUCCESS || actual == VK_SUBOPTIMAL_KHR)
            ? VK_ERROR_OUT_OF_DATE_KHR
            : actual;
    }

    static VKAPI_ATTR void VKAPI_CALL destroySwapchain(
        VkDevice device, VkSwapchainKHR handle, const VkAllocationCallbacks* callbacks)
    {
        ++destroyedSwapchains_;
        if (handle == watchedSwapchain_)
            ++watchedSwapchainDestruction_;
        original<PFN_vkDestroySwapchainKHR>("vkDestroySwapchainKHR")(device, handle, callbacks);
    }

    static VKAPI_ATTR void VKAPI_CALL destroySemaphore(
        VkDevice device, VkSemaphore handle, const VkAllocationCallbacks* callbacks)
    {
        ++destroyedSemaphores_;
        if (std::find(watchedSemaphores_.begin(), watchedSemaphores_.end(), handle)
            != watchedSemaphores_.end())
            ++watchedSemaphoreDestruction_;
        original<PFN_vkDestroySemaphore>("vkDestroySemaphore")(device, handle, callbacks);
    }

    static VKAPI_ATTR void VKAPI_CALL destroyFence(
        VkDevice device, VkFence handle, const VkAllocationCallbacks* callbacks)
    {
        ++destroyedFences_;
        if (std::find(watchedFences_.begin(), watchedFences_.end(), handle) != watchedFences_.end())
            ++watchedFenceDestruction_;
        original<PFN_vkDestroyFence>("vkDestroyFence")(device, handle, callbacks);
    }

    static VKAPI_ATTR VkResult VKAPI_CALL createSwapchain(VkDevice device,
        const VkSwapchainCreateInfoKHR* info,
        const VkAllocationCallbacks* callbacks,
        VkSwapchainKHR* output)
    {
        if (createSwapchainFailure_ != VK_SUCCESS)
            return createSwapchainFailure_;
        const auto result = original<PFN_vkCreateSwapchainKHR>("vkCreateSwapchainKHR")(
            device, info, callbacks, output);
        if (watchCreations_ && result == VK_SUCCESS)
            watchedSwapchain_ = *output;
        return result;
    }

    static VKAPI_ATTR VkResult VKAPI_CALL createSemaphore(VkDevice device,
        const VkSemaphoreCreateInfo* info,
        const VkAllocationCallbacks* callbacks,
        VkSemaphore* output)
    {
        const auto result =
            original<PFN_vkCreateSemaphore>("vkCreateSemaphore")(device, info, callbacks, output);
        if (watchCreations_ && result == VK_SUCCESS) {
            assert(watchedSemaphoreCount_ < watchedSemaphores_.size());
            watchedSemaphores_[watchedSemaphoreCount_++] = *output;
        }
        return result;
    }

    static VKAPI_ATTR VkResult VKAPI_CALL createFence(VkDevice device,
        const VkFenceCreateInfo* info,
        const VkAllocationCallbacks* callbacks,
        VkFence* output)
    {
        const auto result =
            original<PFN_vkCreateFence>("vkCreateFence")(device, info, callbacks, output);
        if (result == VK_SUCCESS)
            ++createdFences_;
        if (watchCreations_ && result == VK_SUCCESS) {
            assert(watchedFenceCount_ < watchedFences_.size());
            watchedFences_[watchedFenceCount_++] = *output;
        }
        return result;
    }

    static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL resolve(VkDevice device, const char* name)
    {
        if (std::strcmp(name, "vkCreateSwapchainKHR") == 0)
            return reinterpret_cast<PFN_vkVoidFunction>(createSwapchain);
        if (std::strcmp(name, "vkCreateSemaphore") == 0)
            return reinterpret_cast<PFN_vkVoidFunction>(createSemaphore);
        if (std::strcmp(name, "vkCreateFence") == 0)
            return reinterpret_cast<PFN_vkVoidFunction>(createFence);
        if (std::strcmp(name, "vkAcquireNextImageKHR") == 0)
            return reinterpret_cast<PFN_vkVoidFunction>(acquire);
        if (std::strcmp(name, "vkWaitForFences") == 0)
            return reinterpret_cast<PFN_vkVoidFunction>(wait);
        if (std::strcmp(name, "vkDeviceWaitIdle") == 0)
            return reinterpret_cast<PFN_vkVoidFunction>(idle);
        if (std::strcmp(name, "vkQueuePresentKHR") == 0)
            return reinterpret_cast<PFN_vkVoidFunction>(present);
        if (std::strcmp(name, "vkQueueSubmit") == 0)
            return reinterpret_cast<PFN_vkVoidFunction>(submit);
        if (std::strcmp(name, "vkDestroySwapchainKHR") == 0)
            return reinterpret_cast<PFN_vkVoidFunction>(destroySwapchain);
        if (std::strcmp(name, "vkDestroySemaphore") == 0)
            return reinterpret_cast<PFN_vkVoidFunction>(destroySemaphore);
        if (std::strcmp(name, "vkDestroyFence") == 0)
            return reinterpret_cast<PFN_vkVoidFunction>(destroyFence);
        return resolver_(device, name);
    }

public:
    static int run(bool maintenance = false, bool deferredAcquire = false)
    {
        using namespace rhi_vulkan;
        platform::WindowSystem windowSystem;
        auto initialized = windowSystem.initialize();
        if (!initialized.success)
            return 77;
        auto window =
            windowSystem.createWindow({"OriginalWsiFailureRetention", 320, 180, true, true});
        if (!window.valid())
            return 77;
        core::pmr::String diagnostic;
        auto desc = platform::VulkanSurfaceRuntimeBootstrap::create(
            windowSystem, window, "OriginalWsiFailureRetention", diagnostic);
        if (!desc.nativeOwner) {
            std::fprintf(stderr, "native WSI unavailable: %s\n", diagnostic.c_str());
            return 77;
        }
        if (maintenance && !desc.swapchainMaintenance1Enabled) {
            std::puts("Native swapchain maintenance1 unavailable");
            return 77;
        }
        const std::weak_ptr<VulkanRhiNativeRuntimeOwner> originalOwner = desc.nativeOwner;
        resolver_ = desc.getDeviceProcAddr;
        nativeDevice_ = desc.logicalDevice;
        desc.getDeviceProcAddr = resolve;
        // Exercise both legacy and actually enabled maintenance contracts.
        // No enabled feature is inferred from the backend or platform name.
        desc.swapchainMaintenance1Enabled = maintenance;
        auto runtime = createVulkanRhiRuntime(desc).takeValue();
        assert(runtime && runtime->valid() && runtime->surface());
        assert(runtime->presentFenceEnabled() == maintenance);
        if (maintenance) {
            const auto createdBefore = createdFences_;
            const auto destroyedBefore = destroyedFences_;
            VkFence previous = VK_NULL_HANDLE;
            std::uint64_t previousToken = 0;
            for (unsigned n = 0; n < 32; ++n) {
                VkFence fence = VK_NULL_HANDLE;
                std::uint64_t token = 0;
                assert(runtime->reservePresentFence(fence, token, diagnostic));
                assert(token > previousToken && (!previous || fence == previous));
                assert(!runtime->presentFenceCompleted(token));
                assert(!runtime->presentFenceCompleted(previousToken));
                assert(original<PFN_vkQueueSubmit>("vkQueueSubmit")(
                    runtime->graphicsQueue(), 0, nullptr, fence) == VK_SUCCESS);
                assert(runtime->waitPresentFenceUntil(token,
                    std::chrono::steady_clock::now() + std::chrono::seconds(2), diagnostic));
                previous = fence;
                previousToken = token;
            }
            assert(createdFences_ == createdBefore + 1 && destroyedFences_ == destroyedBefore);
        }
        const std::weak_ptr<VulkanRhiRuntime> observedRuntime = runtime;
        desc.nativeOwner.reset();
        auto device = VulkanHeapOwnerFixture::makeDevice(runtime);
        assert(device);
        const rhi::SwapchainDesc swapchainDesc{
            "OriginalWsiFailureRetention", {320, 180}, rhi::TextureFormat::Bgra8Unorm, 2u};
        const auto makeSwapchain = [&] {
            // Independent scenarios share one window. Retire genuinely
            // completed command owners and their retired swapchain lifetimes
            // before creating another native swapchain for that window.
            retireCompletedVulkanRhiSubmittedCommands(*device);
            const char* retiredDiagnostic = "";
            assert(retireVulkanRhiSwapchainLifetimes(runtime, retiredDiagnostic) == 0u);
            auto result = device->createSwapchain(swapchainDesc);
            result.status().requireSuccess();
            return std::move(result).takeValue();
        };

        if (deferredAcquire) {
            auto swapchain = makeSwapchain();
            observeDeferredAcquire_ = true;
            const auto render = [&](std::uint32_t slots) {
                render_graph::RenderGraphResourceManagementSmokeRunner runner(
                    *device, swapchain.get());
                const auto report =
                    runner.run({slots, {64, 64, 1}, rhi::TextureFormat::Rgba8Unorm});
                const bool presented = report.completedFrameCount == slots + 2u
                    && report.externalFinalStateCorrect && report.budgetWithinBounds
                    && report.prematureReuseCount == 0u && report.barrierFailureCount == 0u
                    && report.fallbackCount == 0u;
                if (!presented)
                    std::fprintf(
                        stderr, "deferred acquire smoke: %s\n", report.diagnostics.c_str());
                // The resource pool can retain all eligible resources in flight
                // across this short run. WSI correctness does not require a hit.
                assert(presented);
            };
            render(4);
            assert(deferredSubmits_ == 6u && acquireFenceWaits_ == 0u);
            device->waitIdle();
            const auto nativeAcquires = acquireCalls_;
            hideAcquireFence_ = true;
            const auto pending = swapchain->acquireNextFrame();
            hideAcquireFence_ = false;
            assert(!pending.success && pending.status == rhi::AcquireStatus::NotReady
                && pending.diagnostics == "RHI-VULKAN-SWAPCHAIN-ACQUIRE-FENCE-PENDING"
                && acquireCalls_ == nativeAcquires);
            render(1);
            device->waitIdle();
            assert(swapchain->resize({400, 225}).success);
            acquireFenceWaits_ = 0;
            render(2);
            assert(deferredSubmits_ == 13u && acquireFenceWaits_ == 0u);
            observeDeferredAcquire_ = false;
            std::puts(
                "deferred acquire: native queue wait, pending slot retry, resize and replay PASS");
            return 0;
        }

        // Native creation refusal reaches the public Result intact. No success
        // payload is fabricated; the following acquisition cases prove retry.
        const auto swapchainDestructions = destroyedSwapchains_;
        for (const auto failure : {VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY}) {
            createSwapchainFailure_ = failure;
            const auto failed = device->createSwapchain(swapchainDesc);
            createSwapchainFailure_ = VK_SUCCESS;
            assert(!failed
                && failed.status().diagnosticIdView()
                    == (failure == VK_ERROR_OUT_OF_HOST_MEMORY
                            ? "vkCreateSwapchainKHR failed: -1"
                            : "vkCreateSwapchainKHR failed: -2"));
            assert(destroyedSwapchains_ == swapchainDestructions);
        }

        // Unsubmitted discard/present and surface notifications cannot erase a
        // real acquisition or silently consume its binary semaphore.
        {
            auto swapchain = makeSwapchain();
            assert(swapchain);
            const auto frame = swapchain->acquireNextFrame();
            assert(frame.success);
            const auto before = presentCalls_;
            const auto discard = swapchain->discardFrame(frame);
            const auto unsubmittedPresent = swapchain->present(frame);
            const auto surface = swapchain->setSurfaceAvailable(false);
            assert(!discard.success && !unsubmittedPresent.success && !surface.success);
            assert(unsubmittedPresent.diagnostics
                == "RHI-VULKAN-SWAPCHAIN-UNSUBMITTED-FRAME-RETAINED");
            assert(surface.diagnostics == "RHI-VULKAN-SURFACE-FRAMES-RETAINED");
            assert(swapchain->isFrameAcquired(frame) && presentCalls_ == before);
            assert(!swapchain->resize({400, 225}).success);
        }

        // Missing or overwritten final transitions must never reach native
        // presentation. A valid pending state is authorized by the exact
        // submitted command, without waiting for its fence on the host.
        for (const unsigned finalState : {0u, 1u, 2u}) {
            auto swapchain = makeSwapchain();
            const auto frame = swapchain->acquireNextFrame();
            assert(frame.success);
            auto image = swapchain->acquiredImage(frame);
            assert(image.success && image.texture);
            auto alias = swapchain->acquiredImage(frame);
            assert(alias.success && alias.texture && alias.texture->id() != image.texture->id());
            rhi::CommandEncoderDesc recording{"WsiPresentState"};
            recording.maxResourceOwners = 2u; // Image and acquired alias.
            auto encoderResult = device->createCommandEncoder(recording);
            encoderResult.status().requireSuccess();
            auto encoder = std::move(encoderResult).takeValue();
            encoder
                ->transition(*image.texture,
                    rhi::ResourceState::Undefined,
                    rhi::ResourceState::ColorAttachment)
                .status()
                .requireSuccess();
            rhi::RenderPassDesc passDesc;
            rhi::RenderPassColorAttachmentDesc color;
            color.target = image.texture->id();
            color.format = image.texture->desc().format;
            color.loadOp = rhi::LoadOp::Clear;
            color.storeOp = rhi::StoreOp::Store;
            color.clearColor = {0.0f, 0.0f, 0.0f, 1.0f};
            passDesc.colorAttachments.push_back(color);
            auto passResult = encoder->beginRenderPass(passDesc);
            passResult.status().requireSuccess();
            auto pass = std::move(passResult).takeValue();
            pass->end().status().requireSuccess();
            if (finalState != 0u)
                encoder
                    ->transition(*image.texture,
                        rhi::ResourceState::ColorAttachment,
                        rhi::ResourceState::Present)
                    .status()
                    .requireSuccess();
            if (finalState == 1u)
                encoder
                    ->transition(*image.texture,
                        rhi::ResourceState::Present,
                        rhi::ResourceState::ColorAttachment)
                    .status()
                    .requireSuccess();
            auto finished = encoder->finish();
            finished.status().requireSuccess();
            auto commands = std::move(finished).takeValue();
            const auto before = presentCalls_;
            assert(!swapchain->present(frame).success && presentCalls_ == before);
            const auto submitted = device->queue().submit(*commands);
            assert(submitted.accepted() && submitted.completion());
            submitted.status().requireSuccess();
            assert(alias.texture->state() == image.texture->state());
            image.texture.reset();
            alias.texture.reset();
            const auto presented = swapchain->present(frame, {submitted.completion()});
            if (finalState != 2u) {
                assert(!presented.success && presented.diagnostics == "RHI-FRAME-PRESENT-STATE");
                assert(presentCalls_ == before && swapchain->isFrameAcquired(frame));
                assert(!swapchain->resize({400u, 225u}).success);
            } else {
                assert(presented.success && presentCalls_ == before + 1u);
            }
            submitted.completion()->wait().requireSuccess();
        }

        // A native acquire succeeds BEFORE the injected host wait timeout.
        // The failed public acquire cannot free the backend slot or semaphores.
        bool forgedFrameRejected = false;
        {
            auto swapchain = makeSwapchain();
            assert(swapchain);
            failWait_ = true;
            const auto frame = swapchain->acquireNextFrame();
            failWait_ = false;
            assert(!frame.success
                && frame.diagnostics == "RHI-VULKAN-SWAPCHAIN-ACQUIRE-COMPLETION-UNPROVEN");
            const auto before = acquireCalls_;
            const auto retry = swapchain->acquireNextFrame();
            assert(
                !retry.success && retry.diagnostics == "RHI-VULKAN-SWAPCHAIN-REPLACEMENT-REQUIRED");
            assert(acquireCalls_ == before && !swapchain->resize({400, 225}).success);
            const auto surfaceAfterFailure = swapchain->setSurfaceAvailable(false);
            const auto resizeAfterFailure = swapchain->resize({400, 225});
            assert(!surfaceAfterFailure.success && !surfaceAfterFailure.acquireAllowed
                && !surfaceAfterFailure.presentAllowed
                && surfaceAfterFailure.swapchainRebuildRequired);
            assert(!resizeAfterFailure.success && !resizeAfterFailure.acquireAllowed
                && !resizeAfterFailure.presentAllowed
                && resizeAfterFailure.swapchainRebuildRequired);
            assert(pendingVulkanRhiSwapchainLifetimes(runtime) == 1u);
            const char* retainedDiagnostic = "";
            assert(retireVulkanRhiSwapchainLifetimes(runtime, retainedDiagnostic) == 1u
                && std::strcmp(retainedDiagnostic, "RHI-VULKAN-SWAPCHAIN-ACTIVE-OWNER-RETAINED")
                    == 0);
            rhi::semantics::ShutdownDrainRequest request;
            request.deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
            const auto drain = device->drainForShutdown(request);
            assert(!drain.completed());
            if (maintenance)
                assert(drain.diagnosticId == "RHI-VULKAN-SHUTDOWN-SWAPCHAIN-RETIREMENT-PENDING");
            auto forged = frame;
            forged.success = true;
            auto forgedImage = swapchain->acquiredImage(forged);
            forgedFrameRejected =
                !swapchain->isFrameAcquired(forged) && !forgedImage.success && !forgedImage.texture;
        }
        // Assert after safe original fence/idle cleanup, even on the red path.
        assert(forgedFrameRejected);

        // Real submission and present, followed by a pessimistic error return.
        {
            auto swapchain = makeSwapchain();
            assert(swapchain);
            failPresent_ = true;
            {
                render_graph::RenderGraphResourceManagementSmokeRunner runner(
                    *device, swapchain.get());
                const auto report = runner.run({2, {64, 64, 1}, rhi::TextureFormat::Rgba8Unorm});
                assert(!report.success && presentCalls_ > 0u);
                assert(report.diagnostics.find("vkQueuePresentKHR") != core::pmr::String::npos);
            }
            failPresent_ = false;
            const auto before = acquireCalls_;
            const auto retry = swapchain->acquireNextFrame();
            assert(
                !retry.success && retry.diagnostics == "RHI-VULKAN-SWAPCHAIN-REPLACEMENT-REQUIRED");
            assert(acquireCalls_ == before);
            assert(!swapchain->setSurfaceAvailable(false).success);
            device->waitIdle();
        }

        // Retained external image owners must outlive their destroyed facade.
        {
            auto swapchain = makeSwapchain();
            assert(swapchain);
            const auto frame = swapchain->acquireNextFrame();
            assert(frame.success);
            auto image = swapchain->acquiredImage(frame);
            assert(image.success && image.texture);
            const auto before = destroyedSwapchains_;
            swapchain.reset();
            assert(destroyedSwapchains_ == before);
            image.texture.reset();
            const char* retirementDiagnostic = "";
            assert(retireVulkanRhiSwapchainLifetimes(runtime, retirementDiagnostic) == 0u);
            assert(destroyedSwapchains_ == before + 1u);
        }

        // Failed final idle retains every original native handle and owner.
        watchCreations_ = true;
        auto swapchain = makeSwapchain();
        watchCreations_ = false;
        assert(swapchain && swapchain->acquireNextFrame().success);
        assert(watchedSemaphoreCount_ == 4u && watchedFenceCount_ == 2u && watchedSwapchain_);
        failIdle_ = true;
        swapchain.reset();
        device.reset();
        runtime.reset();
        const bool retained = !originalOwner.expired() && watchedSemaphoreDestruction_ == 0u
            && watchedFenceDestruction_ == 0u && watchedSwapchainDestruction_ == 0u;
        const char* pendingDiagnostic = "";
        const auto pending =
            retireVulkanRhiSwapchainLifetimes(observedRuntime.lock(), pendingDiagnostic);
        const bool pendingCorrect = pending == 1u
            && std::strcmp(pendingDiagnostic, "RHI-VULKAN-SWAPCHAIN-RETIREMENT-IDLE-FAILED") == 0;
        VulkanHeadlessRuntime unrelated;
        assert(unrelated.runtime());
        const auto idleBeforeUnrelated = idleCalls_;
        const bool unrelatedCannotRetire =
            retireVulkanRhiSwapchainLifetimes(unrelated.runtime(), pendingDiagnostic) == 0u
            && idleCalls_ == idleBeforeUnrelated && !originalOwner.expired();
        failIdle_ = false;
        const auto remaining =
            retireVulkanRhiSwapchainLifetimes(observedRuntime.lock(), pendingDiagnostic);
        assert(retained && pendingCorrect && unrelatedCannotRetire && remaining == 0u
            && !*pendingDiagnostic);
        assert(watchedSemaphoreDestruction_ == 4u && watchedFenceDestruction_ == 2u
            && watchedSwapchainDestruction_ == 1u && originalOwner.expired()
            && observedRuntime.expired());
        std::printf(
            "original-wsi: acquire=%u present=%u idle=%u unsubmitted/surface/acquire-wait/present-error/image-owner/idle-quarantine/retry=PASS\n",
            acquireCalls_,
            presentCalls_,
            idleCalls_);
        return 0;
    }
};

} // namespace arp::tests
