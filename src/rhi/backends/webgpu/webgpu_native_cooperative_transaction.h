#pragma once
#include <cstdint>

namespace arp::rhi_webgpu {
enum class WebGpuCooperativeResult {
    Success,
    Unavailable,
    Queue,
    ScopeBusy,
    LossRegistration,
    CallbackCapacity,
    DeviceLost,
    Validation
};
// The issuer must not suspend or throw. False means native invocation effects
// are unknown: all caller-owned originals remain retained until physical loss.
using WebGpuCooperativeIssuer = bool (*)(void*, std::uintptr_t, std::uintptr_t) noexcept;
WebGpuCooperativeResult runWebGpuCooperativeTransaction(void*, WebGpuCooperativeIssuer);
} // namespace arp::rhi_webgpu
