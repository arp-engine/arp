#include "rhi/backends/webgpu/webgpu_native_idle.h"

#include <chrono>
#include <cstdio>
#include <emscripten.h>
#include <webgpu/webgpu.h>

int main()
{
    using Idle = arp::rhi_webgpu::WebGpuNativeIdle;
    using Clock = std::chrono::steady_clock;
    const auto device = emscripten_webgpu_get_device();
    if (!device)
        return 1;
    const auto issued = EM_ASM_INT(
        {
            // clang-format off
            const d = WebGPU.getJsObject($0);
            const buffer = d.createBuffer({size: 4, usage: GPUBufferUsage.COPY_DST});
            const encoder = d.createCommandEncoder();
            encoder.clearBuffer(buffer);
            d.queue.submit([encoder.finish()]);
            Module.idleFixture = ({device: d, buffer, original: d.queue.onSubmittedWorkDone});
            return 1;
            // clang-format on
        },
        device);
    wgpuDeviceRelease(device);
    if (!issued || Idle::wait() != Idle::Result::Completed)
        return 2;
    EM_ASM({
        // clang-format off
        const f = Module.idleFixture;
        f.buffer.destroy();
        f.device.queue.onSubmittedWorkDone = function () {
            return f.original.call(this).then(() => new Promise(resolve => setTimeout(resolve, 1000)));
        };
        // clang-format on
    });
    if (Idle::wait(Clock::now() + std::chrono::milliseconds(200)) != Idle::Result::DeadlineExpired)
        return 3;
    if (Idle::wait() != Idle::Result::Unavailable)
        return 4;
    const auto drainDeadline = Clock::now() + std::chrono::seconds(5);
    while (EM_ASM_INT({
        // clang-format off
 return !!Module.idleFixture.device.arpColdQueueDrainPending;
        // clang-format on
    })) {
        if (Clock::now() >= drainDeadline)
            return 5;
        emscripten_sleep(1);
    }
    EM_ASM({
        // clang-format off
        const f = Module.idleFixture;
        f.device.queue.onSubmittedWorkDone = f.original;
        // clang-format on
    });
    if (Idle::wait() != Idle::Result::Completed)
        return 6;
    if (Idle::wait(Clock::now() - std::chrono::milliseconds(1)) != Idle::Result::DeadlineExpired)
        return 7;
    EM_ASM({
        // clang-format off
        const d = Module.idleFixture.device;
        d.lost.then(info => {Module.webGpuDeviceLostInfo = info;});
        d.destroy();
        // clang-format on
    });
    const auto lossDeadline = Clock::now() + std::chrono::seconds(5);
    while (!EM_ASM_INT({
        // clang-format off
 return !!Module.webGpuDeviceLostInfo;
        // clang-format on
    })) {
        if (Clock::now() >= lossDeadline)
            return 8;
        emscripten_sleep(1);
    }
    if (Idle::wait() == Idle::Result::Completed)
        return 9;
    std::puts("IMBA web runtime: native queue completion, timeout retention and loss passed");
    return 0;
}
