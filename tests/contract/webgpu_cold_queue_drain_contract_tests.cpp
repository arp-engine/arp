#include "rhi/backends/webgpu/webgpu_native_idle.h"
#include "rhi/semantics/device_idle_lowering.h"

#include <cassert>
#include <chrono>

int main()
{
    using namespace arp::rhi;
    using Lowering = semantics::DeviceIdleLowering;
    using Idle = arp::rhi_webgpu::WebGpuNativeIdle;
    for (const auto backend :
        {Backend::Null, Backend::Vulkan, Backend::Metal, Backend::WebGPU, Backend::WebGL}) {
        const auto original = Lowering::lower(backend, 1);
        const auto cooperative = Lowering::lower(backend, 2);
        if (backend == Backend::WebGPU) {
            assert(original.diagnostic);
            assert(!cooperative.diagnostic);
            assert(cooperative.disposition == Lowering::Disposition::NativeCompletionRequired);
        } else {
            assert(cooperative.disposition == original.disposition);
        }
        assert(Lowering::lower(backend, 0).diagnostic);
        assert(Lowering::lower(backend, 3).diagnostic);
    }
    assert(Idle::wait(std::chrono::steady_clock::now() - std::chrono::seconds(1))
        == Idle::Result::DeadlineExpired);
#if !defined(__EMSCRIPTEN__)
    assert(Idle::wait() == Idle::Result::Unavailable);
#endif
}
