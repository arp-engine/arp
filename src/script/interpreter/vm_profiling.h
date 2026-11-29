#pragma once

#include <string_view>

namespace arp::script {

// The scope covers synchronous VM calls on the current thread, including host
// reentry. A worker thread that executes scripts opts in independently.
class VmProfilingScope final {
public:
    explicit VmProfilingScope(bool enabled, std::string_view rootFilter = {}) noexcept;
    ~VmProfilingScope();

    VmProfilingScope(const VmProfilingScope&) = delete;
    VmProfilingScope& operator=(const VmProfilingScope&) = delete;

    static bool available() noexcept;
    static bool active() noexcept;

private:
    bool previous_ = false;
    std::string_view previousFilter_;
};

} // namespace arp::script
