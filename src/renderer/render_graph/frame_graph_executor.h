#pragma once

#include "renderer/render_graph/compiled_frame_graph.h"
#include "renderer/render_graph/ordered_graphics_measurements.h"
#include "rhi/frontend/command/ordered_graphics_execution.h"

namespace arp::render_graph {

class FrameGraph;

class FrameGraphExecutor {
public:
    explicit FrameGraphExecutor(FrameGraph& graph);
    void execute(const CompiledFrameGraph& compiled);

private:
    friend class FrameGraph;
    friend class OriginalFrameGraphExecution;
    void executeImpl(const CompiledFrameGraph& compiled,
        core::UniquePtr<rhi::CommandEncoder> encoder,
        rhi::OriginalOrderedGraphicsExecution* ordered,
        OrderedGraphicsMeasurements* measurements = nullptr,
        bool preparedTrace = false);
    FrameGraph& graph_;
};

} // namespace arp::render_graph
