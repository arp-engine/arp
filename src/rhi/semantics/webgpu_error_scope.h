#pragma once

#include "rhi/frontend/model/pipeline_creation_requirements.h"

#include <array>
#include <cstdint>

// region webgpu_error_scope
namespace arp::rhi_webgpu {
// WebGpuErrorScopeBatch/1. Pure versioned scope-stack contract usable by cold
// planners and Null tests without importing the platform callback ABI.
class WebGpuErrorScopeContract final {
public:
    enum class Filter { Internal, OutOfMemory, Validation };
    static constexpr std::uint32_t contractVersion = 1u;
    static constexpr std::array filters{Filter::Internal, Filter::OutOfMemory, Filter::Validation};
    static constexpr std::uint32_t count = static_cast<std::uint32_t>(filters.size());

    static constexpr rhi::PipelineCreationRequirements artifactCreationRequirements() noexcept
    {
        return {contractVersion, count};
    }
};
} // namespace arp::rhi_webgpu

// endregion webgpu_error_scope
