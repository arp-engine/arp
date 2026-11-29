#pragma once

#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>

namespace arp::rhi_vulkan {

// Keep diagnostic I/O off the render thread's measured frame. Each recording
// thread drains its own bounded buffer at exit, after its final submission.
class VulkanSlowQueueCalls final {
public:
    void append(const char* name, std::uint64_t serial, double ms) noexcept
    {
        if (count_ < calls_.size())
            calls_[count_++] = {name, serial, ms};
        else
            ++dropped_;
    }

    ~VulkanSlowQueueCalls()
    {
        for (std::size_t i = 0; i < count_; ++i) {
            const auto& call = calls_[i];
            std::fprintf(stderr, "[vulkan-queue-call] name=%s serial=%llu ms=%.3f\n",
                call.name, static_cast<unsigned long long>(call.serial), call.ms);
        }
        if (dropped_)
            std::fprintf(stderr, "[vulkan-queue-call] dropped=%zu\n", dropped_);
    }

private:
    struct Call {
        const char* name;
        std::uint64_t serial;
        double ms;
    };
    std::array<Call, 512> calls_;
    std::size_t count_ = 0, dropped_ = 0;
};

// Opt-in timing around the native driver entry point. A display serial lets
// the capture join a slow present to the following present-start interval.
template <typename Call>
auto timeVulkanQueueCall(const char* name, std::uint64_t frameSerial, Call call)
{
    static const bool enabled = std::getenv("ARP_VULKAN_QUEUE_CALL_TIMING") != nullptr;
    if (!enabled)
        return call();
    const auto start = std::chrono::steady_clock::now();
    const auto result = call();
    const auto ms = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - start).count();
    if (ms >= 8.0) {
        static thread_local VulkanSlowQueueCalls slowCalls;
        slowCalls.append(name, frameSerial, ms);
    }
    return result;
}

} // namespace arp::rhi_vulkan
