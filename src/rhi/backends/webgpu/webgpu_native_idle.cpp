#include "rhi/backends/webgpu/webgpu_native_idle.h"

#if defined(__EMSCRIPTEN__)
#include <emscripten.h>
#include <emscripten/val.h>
#include <webgpu/webgpu.h>

EM_JS_DEPS(arpWebGpuNativeIdle, "$Emval");
#endif

namespace arp::rhi_webgpu {

WebGpuNativeIdle::Result WebGpuNativeIdle::wait(std::chrono::steady_clock::time_point deadline)
{
    const bool bounded = deadline != std::chrono::steady_clock::time_point{};
    if (bounded && std::chrono::steady_clock::now() >= deadline)
        return Result::DeadlineExpired;
#if defined(__EMSCRIPTEN__)
    const auto device = emscripten_webgpu_get_device();
    if (!device)
        return Result::Unavailable;
    const auto handle = EM_ASM_PTR(
        {
            // clang-format off
            const device = WebGPU.getJsObject($0);
            if (typeof Asyncify === 'undefined' || !device || !device.queue ||
                typeof device.queue.onSubmittedWorkDone !== 'function' ||
                device.arpColdQueueDrainPending || Module.webGpuDeviceLostInfo)
                return 0;
            const state = ({device, queue: device.queue, outcome: 0});
            device.arpColdQueueDrainPending = state;
            const complete = outcome => {
                state.outcome = outcome;
                if (device.arpColdQueueDrainPending === state)
                    delete device.arpColdQueueDrainPending;
            };
            try {
                state.queue.onSubmittedWorkDone().then(() => complete(1), () => complete(-1));
            } catch (_) {
                complete(-1);
            }
            return Emval.toHandle(state);
            // clang-format on
        },
        device);
    wgpuDeviceRelease(device);
    if (!handle)
        return Result::Unavailable;
    const auto state =
        emscripten::val::take_ownership(reinterpret_cast<emscripten::EM_VAL>(handle));
    for (;;) {
        const auto outcome = EM_ASM_INT(
            {
                // clang-format off
                return Emval.toValue($0).outcome;
                // clang-format on
            },
            state.as_handle());
        if (bounded && std::chrono::steady_clock::now() >= deadline)
            return Result::DeadlineExpired;
        if (outcome)
            return outcome > 0 ? Result::Completed : Result::Failed;
        emscripten_sleep(0);
    }
#else
    return Result::Unavailable;
#endif
}
} // namespace arp::rhi_webgpu
