#pragma once

#include <chrono>

namespace arp::rhi_webgpu {

// Cold completion only. No command/resource state or NativeSync is promoted.
class WebGpuNativeIdle final {
public:
    enum class Result { Completed, DeadlineExpired, Unavailable, Failed };

    // An absent deadline is the DeviceIdle boundary. An authored deadline is
    // ShutdownDrain/1. Calls must be serialized against new queue submissions.
    static Result wait(std::chrono::steady_clock::time_point deadline = {});
};
} // namespace arp::rhi_webgpu
