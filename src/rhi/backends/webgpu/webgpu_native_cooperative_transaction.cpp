#include "rhi/backends/webgpu/webgpu_native_cooperative_transaction.h"

#include "rhi/backends/webgpu/webgpu_native_completion_receipt.h"
#include "rhi/backends/webgpu/webgpu_native_payloads.h"

#include <array>
#if defined(__EMSCRIPTEN__)
#include <emscripten.h>
#endif
namespace arp::rhi_webgpu {
namespace {
#if defined(__EMSCRIPTEN__)
// Promise listeners cannot be detached. Keep one JS-only loss monitor per
// physical device, with no C++ callback userdata surviving a cold operation.
EM_JS(int, prepareColdTextureLossMonitor, (uintptr_t devicePtr), {
    // clang-format off
    try {
        const device = WebGPU.getJsObject(devicePtr);
        if (!device || !device.lost || typeof device.lost.then !== 'function') return 0;
        if (device.arpColdTextureLossMonitor) {
            const monitor = device.arpColdTextureLossMonitor;
            return monitor.device === device && monitor.armed() ? 1 : 0;
        }
        let observed = false, armed = false;
        const monitor = Object.freeze({device, observed: () => observed, armed: () => armed});
        Object.defineProperty(device, 'arpColdTextureLossMonitor', {value:monitor});
        device.lost.then(info => {
            observed = true;
            if (device === Module.preinitializedWebGPUDevice)
                Module.webGpuDeviceLostInfo = String(info.reason)+': '+String(info.message || '');
        });
        armed = true;
        return 1;
    } catch (_) {return 0;}
    // clang-format on
});

EM_JS(int, coldTextureLossObserved, (uintptr_t devicePtr), {
    // clang-format off
    const device = WebGPU.getJsObject(devicePtr);
    const monitor = device.arpColdTextureLossMonitor;
    return monitor && monitor.device === device && monitor.observed() ? 1 : 0;
    // clang-format on
});
#endif
} // namespace

WebGpuCooperativeResult runWebGpuCooperativeTransaction(
    void* context, WebGpuCooperativeIssuer issue)
{
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
    using Receipt = WebGpuNativeCompletionReceipt;

    struct State {
        std::uint32_t callbacks = 0;
        bool failed = false;
    } state;

    const auto callback = +[](void* opaque, Receipt::Outcome outcome) noexcept {
        auto& state = *static_cast<State*>(opaque);
        ++state.callbacks;
        state.failed |= outcome != Receipt::Outcome::Success;
    };
    if (!context || !issue || webGpuNativeDeviceLost())
        return WebGpuCooperativeResult::Unavailable;
    auto device = emscripten_webgpu_get_device();
    if (!device)
        return WebGpuCooperativeResult::Unavailable;
    auto queue = wgpuDeviceGetQueue(device);
    if (!queue) {
        wgpuDeviceRelease(device);
        return WebGpuCooperativeResult::Queue;
    }
    const auto releaseQueue = [&] {
        wgpuQueueRelease(queue);
        wgpuDeviceRelease(device);
    };
    if (!Receipt::claimScopeTransaction(device, &state)) {
        releaseQueue();
        return WebGpuCooperativeResult::ScopeBusy;
    }

    struct Transaction {
        WGPUDevice device;
        WGPUQueue queue;
        const void* owner;
        std::array<std::uintptr_t, 4> receipts{};

        ~Transaction()
        {
            for (auto receipt : receipts)
                Receipt::release(receipt);
            Receipt::releaseScopeTransaction(device, owner);
            wgpuQueueRelease(queue);
            wgpuDeviceRelease(device);
        }
    } transaction{device, queue, &state};

    if (!prepareColdTextureLossMonitor(reinterpret_cast<std::uintptr_t>(device)))
        return WebGpuCooperativeResult::LossRegistration;

    for (std::size_t i = 0; i < transaction.receipts.size(); ++i) {
        transaction.receipts[i] = Receipt::prepare(
            device, queue, i ? Receipt::Kind::Scope : Receipt::Kind::Queue, &state, callback)
                                      .release();
        if (!transaction.receipts[i]) {
            return WebGpuCooperativeResult::CallbackCapacity;
        }
    }
    bool uncertain = !Receipt::pushScopes(device);
    if (!uncertain) {
        uncertain = !issue(context,
            reinterpret_cast<std::uintptr_t>(device),
            reinterpret_cast<std::uintptr_t>(queue));
        for (auto receipt : transaction.receipts)
            uncertain |= !Receipt::bind(receipt);
    }
    // The factory owns the original wrapper, native allocation and frozen
    // source throughout this wait. Callback userdata remains on this stack.
    // Unknown native effects retain every owner until actual physical loss.
    const auto lost = [&] {
        return coldTextureLossObserved(reinterpret_cast<std::uintptr_t>(device)) != 0;
    };
    while (!lost() && (uncertain || state.callbacks != transaction.receipts.size()))
        emscripten_sleep(0);
    if (lost())
        return WebGpuCooperativeResult::DeviceLost;
    if (state.failed)
        return WebGpuCooperativeResult::Validation;
    return WebGpuCooperativeResult::Success;
#else
    (void)context;
    (void)issue;
    return WebGpuCooperativeResult::Unavailable;
#endif
}
} // namespace arp::rhi_webgpu
