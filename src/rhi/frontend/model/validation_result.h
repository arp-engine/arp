#pragma once
#include "core/memory/cpu_allocator.h"

#include <string_view>

namespace arp::rhi {
struct ValidationResult {
    ValidationResult() = default;

    ValidationResult(bool valid, std::string_view message)
        : success(valid), diagnostics(message.empty() ? "" : message.data(),
                              message.size(),
                              &core::defaultCpuMemoryResource())
    {}

    ValidationResult(const ValidationResult& other)
        : success(other.success), diagnostics(other.diagnostics, &core::defaultCpuMemoryResource())
    {}

    ValidationResult(ValidationResult&&) noexcept = default;
    ValidationResult& operator=(const ValidationResult&) = default;
    ValidationResult& operator=(ValidationResult&&) noexcept = default;
    bool success = false;
    core::pmr::String diagnostics{&core::defaultCpuMemoryResource()};
};

} // namespace arp::rhi
