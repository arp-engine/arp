#pragma once
#include "core/api.h"
#include "rhi/frontend/model/pipeline_lowering_input.h"

namespace arp::rhi {
struct RenderPipelineDesc;
struct ComputePipelineDesc;
ARP_API RenderPipelineLoweringInput buildRenderPipelineLoweringInput(const RenderPipelineDesc&);
ARP_API ComputePipelineLoweringInput buildComputePipelineLoweringInput(const ComputePipelineDesc&);
} // namespace arp::rhi
