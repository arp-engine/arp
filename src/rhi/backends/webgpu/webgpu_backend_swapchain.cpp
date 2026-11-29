#include "core/memory/cpu_allocator.h"
#include "core/ownership/shared_owner_projection.h"
#include "rhi/backends/webgpu/webgpu_backend_objects.h"
#include "rhi/backends/webgpu/webgpu_native_payloads.h"
#include "rhi/frontend/frame/frame_slot_state_machine.h"

#include <array>
#include <cstdio>
#include <memory>
#include <string>
#include <utility>

namespace arp::rhi_webgpu {

namespace {

const char* presentationRequestName(rhi::PresentationMode mode)
{
    switch (mode) {
    case rhi::PresentationMode::VSync:
        return "vsync";
    case rhi::PresentationMode::LowLatency:
        return "low-latency";
    case rhi::PresentationMode::Immediate:
        return "immediate";
    case rhi::PresentationMode::Auto:
    default:
        return "auto";
    }
}

} // namespace

class WebGpuRhiSwapchain final : public rhi::Swapchain {
public:
    WebGpuRhiSwapchain(rhi::SwapchainDesc desc,
        std::shared_ptr<WebGpuNativeSwapchainPayload> nativePayload,
        std::shared_ptr<WebGpuNativeSwapchainStats> swapchainStats,
        std::shared_ptr<WebGpuRhiResourceRegistry> registry)
        : desc_(std::move(desc)), nativePayload_(std::move(nativePayload)),
          swapchainStats_(std::move(swapchainStats)), registry_(std::move(registry))
    {
        if (desc_.imageCount < 2) {
            desc_.imageCount = 2;
        }
        if (swapchainStats_) {
            swapchainStats_->boundedFrameSlotCount = maxFramesInFlight();
        }
    }

    std::uint32_t imageCount() const override { return desc_.imageCount; }

    std::uint32_t maxFramesInFlight() const override { return 2; }

    bool setDeferredImageAcquisition(bool enabled) override
    {
        recycleCompletedFrameSlots();
        if (slots_.anySlotInFlight())
            return false;
        deferredImageAcquisition_ = enabled;
        return true;
    }

    rhi::AcquiredFrame acquireNextFrame() override
    {
        recycleCompletedFrameSlots();
        if (!surfaceAvailable_) {
            std::pmr::string diagnostics = "WebGPU RHI canvas surface is unavailable";
            if (nativePayload_) {
                nativePayload_->hiddenTabFrameSkip(diagnostics);
            }
            return rhi::makeAcquireFailureResult(
                diagnostics, slots_.frameSerial(), 0, rhi::AcquireStatus::SurfaceLost);
        }
        const auto acquired = slots_.acquireSlot();
        if (!acquired.success) {
            return rhi::makeAcquireFailureResult(
                "WebGPU RHI canvas has no free double-buffer frame slot",
                slots_.frameSerial(),
                0,
                rhi::AcquireStatus::NotReady);
        }
        if (nativePayload_ && !deferredImageAcquisition_) {
            std::pmr::string diagnostics;
            if (!nativePayload_->acquireCanvas(acquired.slot, diagnostics)) {
                slots_.clearSlot(acquired.slot);
                return rhi::makeAcquireFailureResult(diagnostics,
                    slots_.frameSerial(),
                    acquired.slot,
                    rhi::AcquireStatus::SurfaceLost);
            }
        }
        return rhi::makeAcquireSuccessResult(acquired.serial, acquired.slot);
    }

    bool isFrameAcquired(const rhi::AcquiredFrame& frame) const noexcept override
    {
        return frame.success && slots_.slotInFlight(frame.frameIndex, frame.frameSerial)
            && slots_.slotAcquired(frame.frameIndex, frame.frameSerial);
    }

    rhi::AcquiredSwapchainImage acquiredImage(const rhi::AcquiredFrame& frame) override
    {
        if (!isFrameAcquired(frame)) {
            return {
                false,
                "WebGPU RHI acquired canvas image requires a live acquired frame",
                {},
                nullptr,
            };
        }
        if (!nativePayload_) {
            return {
                false,
                "WebGPU RHI swapchain image requires native payload",
                {},
                nullptr,
            };
        }

        if (deferredImageAcquisition_ && !frameSlotImages_[frame.frameIndex]) {
            std::pmr::string diagnostics;
            if (!nativePayload_->acquireCanvas(frame.frameIndex, diagnostics))
                return {false, std::move(diagnostics), {}, nullptr};
        }

        // The wrapper and frame slot share native ownership. The slot must
        // observe final state even if the public wrapper is released first.
        auto canvasPayload = nativePayload_->takeCanvasTexture(frame.frameIndex);
        if (!canvasPayload) {
            return {
                false,
                "WebGPU RHI canvas texture unavailable for acquired frame",
                {},
                nullptr,
            };
        }

        // Wrap the canvas WGPUTexture in a GpuTexture the FrameGraph can
        // render to.  This mirrors the Vulkan path: the acquired swapchain
        // image IS the backbuffer.
        if (!registry_) {
            return {
                false,
                "WebGPU RHI swapchain image requires backend resource ID ownership",
                {},
                nullptr,
            };
        }
        const auto imageId = rhi::allocateGpuResourceId();

        const auto textureDesc = WebGpuNativeSwapchainPayload::describeTexture(desc_);

        WebGpuRhiAllocation allocation;
        allocation.success = true;
        allocation.sizeBytes = 0;

        auto texture =
            createWebGpuRhiTexture(imageId, textureDesc, allocation, canvasPayload, registry_);
        if (!texture) {
            return {
                false,
                "WebGPU RHI swapchain image texture wrapping failed",
                {},
                nullptr,
            };
        }
        // The acquired canvas texture is an ordinary L2 GpuTexture for the
        // duration of this frame. Register it before command encoding so the
        // public RenderPassDesc resource id lowers to the native attachment.
        registry_->registerTexture(*texture);
        frameSlotImages_[frame.frameIndex] = std::move(canvasPayload);

        return {
            true,
            "",
            rhi::SwapchainImageRef{
                imageId,
                frame.frameIndex,
                frame.frameSerial,
                desc_.extent,
                textureDesc.format,
                rhi::ResourceState::Present,
            },
            std::move(texture),
        };
    }

    rhi::FrameDiscardResult discardFrame(const rhi::AcquiredFrame& frame) override
    {
        if (!isFrameAcquired(frame)) {
            return rhi::makeFrameDiscardFailureResult(
                "WebGPU RHI canvas discard frame does not match a live acquired frame",
                frame.frameSerial,
                frame.frameIndex);
        }
        if (frameSlotRenderCompletions_[frame.frameIndex])
            return rhi::makeFrameDiscardFailureResult(
                "RHI-WEBGPU-ORIGINAL-CANVAS-WORK-RETAINED", frame.frameSerial, frame.frameIndex);
        if (nativePayload_) {
            std::pmr::string diagnostics;
            if (!nativePayload_->discardCanvasFrame(frame.frameIndex, diagnostics)) {
                return rhi::makeFrameDiscardFailureResult(diagnostics,
                    frame.frameSerial,
                    frame.frameIndex,
                    rhi::FrameDiscardStatus::SurfaceLost);
            }
        }
        slots_.clearSlot(frame.frameIndex);
        frameSlotRenderCompletions_[frame.frameIndex].reset();
        frameSlotImages_[frame.frameIndex].reset();
        return rhi::makeFrameDiscardSuccessResult(frame.frameSerial, frame.frameIndex);
    }

    rhi::PresentResult present(const rhi::AcquiredFrame& frame,
        const rhi::FramePresentationCompletion& completion = {}) override
    {
        if (!surfaceAvailable_) {
            return rhi::makePresentFailureResult(
                "WebGPU RHI canvas present blocked by unavailable surface",
                frame.frameSerial,
                frame.frameIndex,
                rhi::PresentStatus::SurfaceLost);
        }
        if (!isFrameAcquired(frame)) {
            return rhi::makePresentFailureResult(
                "WebGPU RHI canvas present frame does not match a live acquired frame",
                frame.frameSerial,
                frame.frameIndex);
        }
        auto& retained = frameSlotRenderCompletions_[frame.frameIndex];
        if (retained
            && !core::SharedOwnerProjection::sameOwner(retained, completion.renderCompletion))
            return rhi::makePresentFailureResult(
                "RHI-FRAME-PRESENT-COMPLETION-MISMATCH", frame.frameSerial, frame.frameIndex);
        retained = completion.renderCompletion;
        const auto& image = frameSlotImages_[frame.frameIndex];
        if (!image || !image->hasNormalizedRecordedState())
            return rhi::makePresentFailureResult(
                "RHI-FRAME-PRESENT-IMAGE-MISSING", frame.frameSerial, frame.frameIndex);
        if (const auto* id = image->normalizedRecordedState().presentationDiagnostic())
            return rhi::makePresentFailureResult(id, frame.frameSerial, frame.frameIndex);
        if (nativePayload_) {
            std::pmr::string diagnostics;
            if (!nativePayload_->browserManagedPresent(frame.frameIndex, diagnostics)) {
                return rhi::makePresentFailureResult(diagnostics,
                    frame.frameSerial,
                    frame.frameIndex,
                    rhi::PresentStatus::SurfaceLost);
            }
        }
        slots_.markPresented(frame.frameIndex, frame.frameSerial);
        if (!retained) {
            slots_.clearSlot(frame.frameIndex);
            frameSlotImages_[frame.frameIndex].reset();
        }
        return rhi::makePresentSuccessResult(frame.frameSerial, frame.frameIndex);
    }

    rhi::SwapchainLifecycleResult setSurfaceAvailable(bool available) override
    {
        recycleCompletedFrameSlots();
        if (slots_.anySlotInFlight())
            return {false,
                "RHI-WEBGPU-SURFACE-MUTATION-IN-FLIGHT",
                false,
                false,
                true,
                false,
                desc_.extent};

        if (nativePayload_) {
            std::pmr::string diagnostics;
            if (!nativePayload_->surfaceLoss(available, diagnostics)) {
                return {
                    false,
                    diagnostics,
                    false,
                    false,
                    available,
                    !available,
                    desc_.extent,
                };
            }
        }
        surfaceAvailable_ = available;
        clearFrameSlots();
        return {true, "", available, available, available, !available, desc_.extent};
    }

    rhi::SwapchainLifecycleResult resize(const rhi::Extent2D& extent) override
    {
        recycleCompletedFrameSlots();
        if (slots_.anySlotInFlight())
            return {false,
                "RHI-WEBGPU-SURFACE-MUTATION-IN-FLIGHT",
                false,
                false,
                true,
                false,
                desc_.extent};

        const bool valid = extent.width > 0 && extent.height > 0;
        if (!valid) {
            return {
                false,
                "WebGPU RHI canvas resize extent is invalid",
                surfaceAvailable_,
                surfaceAvailable_,
                false,
                false,
                desc_.extent,
            };
        }
        if (nativePayload_) {
            std::pmr::string diagnostics;
            if (!nativePayload_->resizeCanvas(extent, diagnostics)) {
                return {
                    false,
                    diagnostics,
                    surfaceAvailable_,
                    surfaceAvailable_,
                    true,
                    false,
                    desc_.extent,
                };
            }
        }
        desc_.extent = extent;
        clearFrameSlots();
        return {
            true,
            "",
            surfaceAvailable_,
            surfaceAvailable_,
            true,
            true,
            desc_.extent,
        };
    }

    rhi::SwapchainLifecycleResult reconfigure(
        const rhi::SwapchainReconfigureRequest& request) override
    {
        // Browser compositors own WebGPU pacing. The generic request still
        // takes the normal canvas lifecycle path and is recorded in desc_.
        const auto resized = resize(request.desc.extent);
        if (!resized.success)
            return resized;
        desc_ = request.desc;
        return resized;
    }

    rhi::SwapchainPresentationStatus presentationStatus() const override
    {
        return {desc_.presentationMode,
            rhi::PresentationMode::Auto,
            desc_.presentationMode != rhi::PresentationMode::Auto,
            "browser-managed"};
    }

private:
    bool deferredImageAcquisition_ = false;

    void recycleCompletedFrameSlots()
    {
        for (std::uint32_t slot = 0u; slot < frameSlotRenderCompletions_.size(); ++slot) {
            if (slots_.slotPresented(slot) && frameSlotRenderCompletions_[slot]
                && frameSlotRenderCompletions_[slot]->completed()) {
                slots_.clearSlot(slot);
                frameSlotRenderCompletions_[slot].reset();
                frameSlotImages_[slot].reset();
            }
        }
    }

    void clearFrameSlots()
    {
        slots_.clearAllSlots();
        for (auto& completion : frameSlotRenderCompletions_) {
            completion.reset();
        }
        for (auto& image : frameSlotImages_)
            image.reset();
    }

    rhi::SwapchainDesc desc_;
    std::shared_ptr<WebGpuNativeSwapchainPayload> nativePayload_;
    std::shared_ptr<WebGpuNativeSwapchainStats> swapchainStats_;
    std::shared_ptr<WebGpuRhiResourceRegistry> registry_;
    bool surfaceAvailable_ = true;
    rhi::FrameSlotStateMachine<2> slots_;
    std::array<std::shared_ptr<const rhi::GpuCompletion>, 2> frameSlotRenderCompletions_;
    std::array<std::shared_ptr<WebGpuNativeTexturePayload>, 2> frameSlotImages_;
};

arp::core::UniquePtr<rhi::Swapchain> createWebGpuRhiSwapchain(const rhi::SwapchainDesc& desc,
    WebGpuRhiNativePayloadPolicy nativePayloadPolicy,
    std::shared_ptr<WebGpuNativeSwapchainStats> swapchainStats,
    std::shared_ptr<WebGpuRhiResourceRegistry> registry)
{
    if (desc.extent.width == 0 || desc.extent.height == 0) {
        return nullptr;
    }
    if (desc.presentationMode != rhi::PresentationMode::Auto) {
        std::fprintf(stderr,
            "[wgpu-swap] request=%s selected=browser-managed (WebGPU presentation timing is "
            "browser-controlled)\n",
            presentationRequestName(desc.presentationMode));
    }
    std::shared_ptr<WebGpuNativeSwapchainPayload> nativePayload;
    if (nativePayloadPolicy.enabled) {
        std::pmr::string diagnostics;
        nativePayload = createWebGpuNativeSwapchainPayload(desc, swapchainStats, diagnostics);
        if (!nativePayload) {
            std::fprintf(
                stderr, "[wgpu-swap] native payload unavailable: %s\n", diagnostics.c_str());
        }
        if (nativePayloadPolicy.required && !nativePayload) {
            std::fprintf(stderr, "[wgpu-swap] FAIL diag='%s'\n", diagnostics.c_str());
            return nullptr;
        }
    }
    return arp::core::makeUnique<WebGpuRhiSwapchain>(
        desc, std::move(nativePayload), std::move(swapchainStats), std::move(registry));
}

} // namespace arp::rhi_webgpu
