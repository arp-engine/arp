#pragma once

#include "rhi/gpu_commands.h"

namespace arp::rhi {

// Optional ordinary render-pass operation. A successful switch can preserve
// descriptor sets within this pass. Push constants are outside this contract.
// A false result in preserved requires the caller to rebind its sets normally.
class CompatiblePipelineBinding {
public:
    static constexpr std::string_view extension = "arp.rhi.compatible-pipeline-binding/1";
    virtual CommandValidationResult bindCompatiblePipeline(
        const RenderPipeline& pipeline, bool& preserved) = 0;

protected:
    ~CompatiblePipelineBinding() = default;
};
} // namespace arp::rhi
