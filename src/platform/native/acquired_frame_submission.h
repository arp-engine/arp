#pragma once

#include "core/ownership/shared_owner_projection.h"
#include "renderer/render_graph/render_graph.h"
#include "rhi/gpu_swapchain.h"

#include <cstdio>

namespace arp::platform {

// One owner for pre-submit cancellation and accepted-frame observation. Graph
// observers run at acceptance, before a later reporting failure can unwind.
class AcquiredFrameSubmission final : public render_graph::PassSubmissionObserver {
public:
    AcquiredFrameSubmission(rhi::Swapchain& swapchain,
        rhi::AcquiredFrame& currentFrame,
        const rhi::AcquiredFrame& frame,
        core::SharedPtr<const rhi::GpuCompletion>& completion) noexcept
        : swapchain_(swapchain), currentFrame_(currentFrame), frame_(frame), completion_(completion)
    {}

    AcquiredFrameSubmission(const AcquiredFrameSubmission&) = delete;
    AcquiredFrameSubmission& operator=(const AcquiredFrameSubmission&) = delete;

    ~AcquiredFrameSubmission() noexcept override
    {
        if (completion_)
            return;
        const auto discarded = swapchain_.discardFrame(frame_);
        if (discarded.success)
            currentFrame_ = {};
        else
            std::fprintf(stderr,
                "[render-system] failed to discard unsubmitted frame: %s\n",
                discarded.diagnostics.c_str());
    }

    void onSubmitted(render_graph::PassSubmissionToken,
        const core::SharedPtr<const rhi::GpuCompletion>& completion) noexcept override
    {
        completion_ = completion;
    }

    // External graph execution can throw after acceptance. Capture its exact
    // receipt on both exits, before this scope considers unsubmitted discard.
    void executeGraph(
        render_graph::FrameGraph& graph, const render_graph::CompiledFrameGraph& compiled)
    {
        try {
            graph.execute(compiled);
        } catch (...) {
            if (const auto accepted = graph.submissionCompletion())
                completion_ = accepted;
            throw;
        }
        completion_ = graph.submissionCompletion();
    }

    static rhi::PresentResult presentFrame(rhi::Swapchain& swapchain,
        rhi::AcquiredFrame& currentFrame,
        core::SharedPtr<const rhi::GpuCompletion>& completion,
        const rhi::FramePresentationCompletion& external = {})
    {
        if (external.renderCompletion) {
            if (completion
                && !core::SharedOwnerProjection::sameOwner(completion, external.renderCompletion))
                return rhi::makePresentFailureResult("RHI-FRAME-PRESENT-COMPLETION-MISMATCH",
                    currentFrame.frameSerial,
                    currentFrame.frameIndex);
            completion = external.renderCompletion;
        }
        auto result = swapchain.present(currentFrame, {completion});
        if (result.success) {
            currentFrame = {};
            completion.reset();
        } else if (!completion && !(result.recoverable && result.swapchainRebuildRequired)) {
            const auto discarded = swapchain.discardFrame(currentFrame);
            if (discarded.success)
                currentFrame = {};
            else if (!discarded.diagnostics.empty()) {
                result.diagnostics += "; frame discard after present failure failed: ";
                result.diagnostics += discarded.diagnostics;
            }
        }
        // Accepted work keeps its frame and credential even after terminal
        // failure; completion observation cannot authorize unsubmitted discard.
        return result;
    }

private:
    rhi::Swapchain& swapchain_;
    rhi::AcquiredFrame& currentFrame_;
    const rhi::AcquiredFrame& frame_;
    core::SharedPtr<const rhi::GpuCompletion>& completion_;
};

} // namespace arp::platform
