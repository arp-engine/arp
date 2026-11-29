#pragma once

#include "rhi/gpu_commands.h"

namespace arp::rhi {

// RenderPassBoundaryTiming/1 is an opt-in extension on a graphics command
// encoder. A sample is published after actual completion and native readback.
class RenderPassBoundaryTimingEncoding {
public:
    static constexpr std::string_view extension = "RenderPassBoundaryTiming/1";
    virtual Result<core::UniquePtr<RenderPassEncoder>> beginTimedRenderPass(
        const RenderPassDesc&, std::uint64_t scopeId) = 0;

protected:
    ~RenderPassBoundaryTimingEncoding() = default;
};

} // namespace arp::rhi
