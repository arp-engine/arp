#pragma once

namespace arp::rhi_webgpu {
// Foreign JS exceptions cannot cross C++ shared-owner destructors. Thunks must
// contain only borrowed/POD locals; strong ownership stays at their caller.
// Foreign-invocation thunks must permit unwinding to the outer JS catch; a
// noexcept thunk would terminate before that catch under Wasm exceptions.
class WebGpuNativeInvocation final {
public:
    static bool guarded(void (*)(void*), void*) noexcept;
};
} // namespace arp::rhi_webgpu
