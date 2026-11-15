#pragma once
#include "core/memory/cpu_allocator.h"

#include <cstdint>

namespace arp::rhi {
// Frontend-projected values. These carry no resource identity or execution authority.
struct PipelineLoweringValidation {
    static constexpr std::uint32_t currentVersion = 1u;
    std::uint32_t contractVersion = 0u;
    bool validated = false;
    std::uint64_t pipelineCacheKey = 0u;
    core::pmr::String diagnostics{&core::defaultCpuMemoryResource()};
};

struct ComputePipelineLoweringInput : PipelineLoweringValidation {};

struct RenderPipelineLoweringInput : PipelineLoweringValidation {
    std::uint32_t colorTargetCount = 0u;
    std::uint32_t sampleCount = 0u;
    std::uint64_t sampleMask = 0u;
    bool depthOnly = false;
    bool vertexInput = false;
    bool resolve = false;
    bool patchList = false;
    bool metalTessellationAbi = false;
    bool componentColorBlendFactors = false;
    bool dynamicViewportScissor = false;
    bool stencilEnabled = false;
    bool depthBiasEnabled = false;
    float depthBiasClamp = 0.0f;
};
} // namespace arp::rhi
