#pragma once

#include "core/memory/cpu_allocator.h"
#include "rhi/gpu_completion.h"

namespace arp::tests {
// Explicit validator-only scheduling fixture. Never native execution evidence.
class ValidatorCompletion final : public rhi::GpuCompletion {
public:
    rhi::GpuCompletionKind kind() const noexcept override
    {
        return rhi::GpuCompletionKind::Validator;
    }

    rhi::GpuCompletionObservation poll() const noexcept override
    {
        ++polls_;
        return {state_, status_};
    }

    std::uint32_t pollCount() const noexcept { return polls_; }

    rhi::Status wait() const override
    {
        return completed() ? rhi::Status::success()
            : state_ == rhi::GpuCompletionState::Failed
            ? status_
            : rhi::Status::failure("RHI-TEST-VALIDATOR-COMPLETION-PENDING");
    }

    void signal() noexcept
    {
        if (state_ == rhi::GpuCompletionState::Pending)
            state_ = rhi::GpuCompletionState::Completed;
    }

    void fail(const char* id)
    {
        state_ = rhi::GpuCompletionState::Failed;
        status_ = rhi::Status::failure(id);
    }

private:
    rhi::GpuCompletionState state_ = rhi::GpuCompletionState::Pending;
    rhi::Status status_ = rhi::Status::success();
    mutable std::uint32_t polls_ = 0u;
};
} // namespace arp::tests
