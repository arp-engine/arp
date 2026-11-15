#pragma once

#include "core/api.h"
#include "rhi/frontend/model/completion_observation.h"

namespace arp::rhi {
// SubmissionCompletion/1. Backend-issued observation of one exact submission.
// There is no host signal/reset operation. Retaining this credential retains
// its original completion state even when submission reports an accepted error.
class ARP_API GpuCompletion {
public:
    virtual ~GpuCompletion() = default;
    virtual GpuCompletionKind kind() const noexcept = 0;
    virtual GpuCompletionObservation poll() const noexcept = 0;

    bool completed() const noexcept { return poll().state == GpuCompletionState::Completed; }

    // Explicit cold path. A failed wait never authorizes resource reuse.
    virtual Status wait() const = 0;
};
} // namespace arp::rhi
