#pragma once

#include "rhi/gpu_device.h"

namespace arp::tests {

// Test-only outcome injection around the original queue. Accepted failure
// preserves the real submission/fence; it never manufactures acceptance.
class SubmissionOutcomeQueue final : public rhi::GpuQueue {
public:
    explicit SubmissionOutcomeQueue(rhi::GpuQueue& inner) : inner_(inner) {}

    rhi::GpuQueueRole role() const override { return inner_.role(); }

    rhi::SubmitResult executeSubmit(const rhi::CommandBuffer& commands) override
    {
        return executeSubmit(commands, nullptr);
    }

    rhi::SubmitResult executeSubmit(
        const rhi::CommandBuffer& commands, rhi::GpuFence* fence) override
    {
        ++attempts;
        lastCommandCount = commands.commandCount();
        if (reject)
            return rhi::SubmitResult::rejected(rhi::Status::failure("test-submit-rejected"), 0u);
        return report(inner_.submit(commands, fence));
    }

    rhi::SubmitResult executeSubmit(const rhi::CommandBuffer& commands,
        rhi::GpuTimelineSemaphore* wait,
        std::uint64_t waitValue,
        rhi::GpuTimelineSemaphore* signal,
        std::uint64_t signalValue,
        rhi::GpuFence* fence) override
    {
        ++attempts;
        lastCommandCount = commands.commandCount();
        if (reject)
            return rhi::SubmitResult::rejected(rhi::Status::failure("test-submit-rejected"), 0u);
        return report(inner_.submit(commands, wait, waitValue, signal, signalValue, fence));
    }

    std::uint32_t submitCount() const override { return inner_.submitCount(); }

    bool reject = false;
    bool failAfterAcceptance = false;
    std::uint32_t attempts = 0u;
    std::uint32_t lastCommandCount = 0u;

private:
    rhi::SubmitResult report(rhi::SubmitResult result) const
    {
        if (failAfterAcceptance && result.accepted())
            return result.withFailure(rhi::Status::failure("test-post-submit-report-failed"));
        return result;
    }

    rhi::GpuQueue& inner_;
};

} // namespace arp::tests
