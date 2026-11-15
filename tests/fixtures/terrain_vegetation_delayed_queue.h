#include "tests/fixtures/validator_completion.h"
#pragma once

#include "rhi/gpu_device.h"

#include <cassert>

namespace arp::tests {

// Explicit Null-only lifecycle fixture; signaling below is never native evidence.
class DelayedValidatorQueue final : public rhi::GpuQueue {
public:
    DelayedValidatorQueue() = default;

    bool rejected = false, acceptedError = false, throws = false;
    std::shared_ptr<ValidatorCompletion> pending;

    rhi::GpuQueueRole role() const override { return rhi::GpuQueueRole::Graphics; }

    std::uint32_t submitCount() const override { return pending ? 1u : 0u; }

    rhi::SubmitResult executeSubmit(const rhi::CommandBuffer& c) override
    {
        return executeSubmit(c, nullptr);
    }

    rhi::SubmitResult executeSubmit(const rhi::CommandBuffer&, rhi::GpuFence* fence) override
    {
        assert(!pending);
        (void)fence;
        if (rejected)
            return rhi::SubmitResult::rejected(rhi::Status::failure("FIXTURE-REJECTED"), 0u);
        pending = core::makeShared<ValidatorCompletion>();
        if (throws)
            throw core::DiagnosticError("FIXTURE-SUBMIT-THREW");
        return rhi::SubmitResult::accepted(pending,
            1u,
            acceptedError ? rhi::Status::failure("FIXTURE-ACCEPTED-ERROR")
                          : rhi::Status::success());
    }

    rhi::SubmitResult executeSubmit(const rhi::CommandBuffer& c,
        rhi::GpuTimelineSemaphore*,
        std::uint64_t,
        rhi::GpuTimelineSemaphore*,
        std::uint64_t,
        rhi::GpuFence* fence) override
    {
        return executeSubmit(c, fence);
    }

    void complete()
    {
        assert(pending);
        pending->signal();
        pending.reset();
    }
};

} // namespace arp::tests
