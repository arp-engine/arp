#pragma once

#include "core/memory/cpu_allocator.h"
#include "rhi/gpu_completion.h"

#include <memory>
#include <utility>

namespace arp::rhi {
// Acceptance is irreversible and independent of post-acceptance bookkeeping.
// A rejected result has no completion. Every accepted result preserves one.
class SubmitResult final {
    Status status_;

public:
    // Immutable projections of the one canonical result record. Diagnostics are
    // bounded by Status::maxDiagnosticIdBytes; no independent mutable channel.
    const bool success;
    const std::string_view diagnostics;
    const std::uint32_t submittedCommandCount;

    SubmitResult(const SubmitResult& other) noexcept
        : status_(other.status_), success(other.success), diagnostics(status_.diagnosticIdView()),
          submittedCommandCount(other.submittedCommandCount), disposition_(other.disposition_),
          completion_(other.completion_)
    {}

    SubmitResult(SubmitResult&& other) noexcept
        : SubmitResult(static_cast<const SubmitResult&>(other))
    {}

    static SubmitResult rejected(Status status, std::uint32_t commands = 0u)
    {
        if (status)
            throw core::DiagnosticError("RHI-SUBMIT-REJECTION-STATUS-REQUIRED");
        return SubmitResult(SubmissionDisposition::Rejected, std::move(status), {}, commands);
    }

    static SubmitResult accepted(std::shared_ptr<const GpuCompletion> completion,
        std::uint32_t commands,
        Status status = Status::success())
    {
        if (!completion)
            throw core::DiagnosticError("RHI-SUBMIT-ACCEPTED-COMPLETION-REQUIRED");
        return SubmitResult(
            SubmissionDisposition::Accepted, std::move(status), std::move(completion), commands);
    }

    bool ok() const noexcept { return success; }

    explicit operator bool() const noexcept { return ok(); }

    bool accepted() const noexcept { return disposition_ == SubmissionDisposition::Accepted; }

    SubmissionDisposition disposition() const noexcept { return disposition_; }

    const Status& status() const noexcept { return status_; }

    const std::shared_ptr<const GpuCompletion>& completion() const noexcept { return completion_; }

    SubmitResult withFailure(Status status) const
    {
        if (status)
            throw core::DiagnosticError("RHI-SUBMIT-FAILURE-STATUS-REQUIRED");
        return SubmitResult(disposition_, std::move(status), completion_, submittedCommandCount);
    }

private:
    SubmitResult(SubmissionDisposition disposition,
        Status status,
        std::shared_ptr<const GpuCompletion> completion,
        std::uint32_t commands) noexcept
        : status_(std::move(status)),
          success(disposition == SubmissionDisposition::Accepted && status_.ok()),
          diagnostics(status_.diagnosticIdView()), submittedCommandCount(commands),
          disposition_(disposition), completion_(std::move(completion))
    {}

    SubmissionDisposition disposition_;
    std::shared_ptr<const GpuCompletion> completion_;
};
} // namespace arp::rhi
