#include "core/memory/cpu_allocator.h"
#include "rhi/backends/null/null_backend.h"
#include "rhi/frontend/command/recording_lifecycle.h"
#include "rhi/frontend/device/device_runtime.h"
#include "rhi/frontend/submission/submit_result.h"
#include "rhi/semantics/compute_dispatch_recording.h"
#include "tests/fixtures/capability_override_device.h"
#include "tests/fixtures/validator_completion.h"

#include <cassert>
#include <optional>
#include <type_traits>

namespace {
using namespace arp;
using namespace arp::rhi;

void validationModesPreserveAdmission()
{
    auto device = createNullDevice();
    for (const auto mode : {CommandValidationMode::Runtime, CommandValidationMode::Full}) {
        CommandEncoderDesc desc;
        desc.validationMode = mode;
        desc.maxRecordedCommandCount = 2u;
        auto encoder = device->createCommandEncoder(desc).takeValue();
        assert(encoder);
        auto pass = encoder->beginTransferPass({}).takeValue();
        assert(pass && pass->end());
        assert(!encoder->beginTransferPass({}));
        assert(encoder->finish());
    }
    CommandEncoderDesc invalid;
    invalid.validationMode = static_cast<CommandValidationMode>(255);
    const auto rejected = device->createCommandEncoder(invalid);
    assert(!rejected && rejected.status().diagnosticIdView() == "RHI-RECORDING-VALIDATION-MODE");
}

void dispatchGroupFacts()
{
    using semantics::computeDispatchGroupCountDiagnostic;
    constexpr Extent3D limits{7u, 11u, 13u};
    static_assert(!computeDispatchGroupCountDiagnostic(limits, limits));
    static_assert(!computeDispatchGroupCountDiagnostic({1u, 1u, 1u}, limits));
    for (unsigned axis = 0u; axis < 3u; ++axis) {
        auto count = limits;
        auto unavailable = limits;
        if (axis == 0u) {
            ++count.width;
            unavailable.width = 0u;
        }
        if (axis == 1u) {
            ++count.height;
            unavailable.height = 0u;
        }
        if (axis == 2u) {
            ++count.depth;
            unavailable.depth = 0u;
        }
        assert(std::string_view(computeDispatchGroupCountDiagnostic(count, limits))
            == "RHI-COMPUTE-DISPATCH-LIMIT");
        assert(std::string_view(computeDispatchGroupCountDiagnostic({1u, 1u, 1u}, unavailable))
            == "RHI-COMPUTE-DISPATCH-LIMIT-UNAVAILABLE");
        if (axis == 0u)
            count.width = 0u;
        if (axis == 1u)
            count.height = 0u;
        if (axis == 2u)
            count.depth = 0u;
        assert(std::string_view(computeDispatchGroupCountDiagnostic(count, limits))
            == "RHI-COMPUTE-DISPATCH-GROUPS");
    }
    // An inclusive UINT32_MAX ceiling has no overflowing one-past arithmetic.
    static_assert(!computeDispatchGroupCountDiagnostic(
        {UINT32_MAX, UINT32_MAX, UINT32_MAX}, {UINT32_MAX, UINT32_MAX, UINT32_MAX}));
}

void passPublicationTransactions()
{
    RecordingLifecycle recording;
    std::uint32_t commands = 3u;
    {
        auto pending = recording.reservePass(&commands);
        assert(pending && !recording.reservePass());
        ++commands;
        // Fault before native begin: abandoning publication restores the count.
    }
    assert(recording.state() == CommandRecordingState::Recording && commands == 3u);
    {
        auto pending = recording.reservePass(&commands);
        assert(pending);
        pending.nativeOperation();
        ++commands;
        // Native begin succeeded, but wrapper publication failed or threw.
    }
    assert(recording.state() == CommandRecordingState::Failed && commands == 4u);
    assert(!recording.reservePass() && !recording.beginFinish() && !recording.finish());
}

void passAndFinishTransitions()
{
    RecordingLifecycle recording;
    auto pending = recording.reservePass();
    assert(pending && pending.commit() && !pending.commit());
    assert(recording.active() && !recording.reservePass() && !recording.beginFinish());
    assert(recording.endPass() && !recording.endPass());
    assert(recording.beginFinish() && recording.terminal());
    assert(!recording.reservePass() && !recording.beginFinish());
    assert(recording.finish() && recording.state() == CommandRecordingState::Finished);
    assert(!recording.finish() && !recording.beginFinish() && !recording.reservePass());

    RecordingLifecycle failed;
    assert(failed.beginFinish());
    failed.fail();
    assert(!failed.finish() && failed.state() == CommandRecordingState::Failed);

    failed.fail(); // Repeated failure cannot reopen or advance the encoder.
    assert(!failed.reservePass() && !failed.beginFinish());
    assert(failed.state() == CommandRecordingState::Failed);
}

void stalePassAndFailedEnd()
{
    RecordingLifecycle recording;
    RecordingPassScope oldPass(recording);
    auto first = recording.reservePass();
    assert(first.commit());
    {
        auto end = oldPass.beginEnd();
        assert(end);
        end.commit();
    }
    assert(!oldPass.active());
    RecordingPassScope newPass(recording);
    auto second = recording.reservePass();
    assert(second.commit());
    assert(!oldPass.beginEnd() && newPass.active());
    // Native end/bookkeeping failure poisons the parent permanently.
    {
        auto end = newPass.beginEnd();
        assert(end);
    }
    assert(recording.state() == CommandRecordingState::Failed);
    assert(!newPass.active() && !recording.reservePass());
}

void ordinaryCommandCountAdmission()
{
    auto device = createNullDevice();
    for (const auto limit : {0u, 1u, 2u}) {
        CommandEncoderDesc desc{"OrdinaryCountCapacity"};
        desc.maxRecordedCommandCount = limit;
        auto created = device->createCommandEncoder(desc);
        assert(created);
        auto encoder = std::move(created).takeValue();
        auto pass = encoder->beginTransferPass({"CapacityPass"});
        if (!limit) {
            assert(!pass && pass.status().diagnosticIdView() == "RHI-RECORDING-COMMAND-CAPACITY"
                && encoder->recordedCommandCount() == 0u);
            auto empty = encoder->finish();
            assert(empty && empty.value()->commandCount() == 0u);
            continue;
        }
        assert(pass && encoder->recordedCommandCount() == 1u);
        // Null's existing zero-byte validator no-op must not need a command slot.
        assert(pass.value()->copyBufferToBuffer(0u).ok() && encoder->recordedCommandCount() == 1u);
        const auto ended = pass.value()->end();
        if (limit == 1u) {
            assert(!ended.ok()
                && ended.status().diagnosticIdView() == "RHI-RECORDING-COMMAND-CAPACITY"
                && encoder->recordedCommandCount() == 1u);
            assert(!encoder->finish()); // Refusal did not falsely end the pass.
            continue;
        }
        assert(ended.ok() && encoder->recordedCommandCount() == 2u);
        auto refused = encoder->beginTransferPass({"NoCapacity"});
        assert(!refused && refused.status().diagnosticIdView() == "RHI-RECORDING-COMMAND-CAPACITY"
            && encoder->recordedCommandCount() == 2u);
        assert(encoder->pushDebugGroup("BalancedAtCapacity") && encoder->popDebugGroup()
            && encoder->insertDebugMarker("NoCountedUnit"));
        auto complete = encoder->finish();
        assert(complete && complete.value()->commandCount() == 2u && !encoder->finish());
    }
    CommandEncoderDesc desc{"RefusalDoesNotConsumeCount"};
    desc.maxRecordedCommandCount = 3u;
    auto encoder = device->createCommandEncoder(desc).takeValue();
    auto pass = encoder->beginTransferPass({"RejectedThenValid"}).takeValue();
    assert(
        !pass->copyBufferToBuffer(BufferCopyDesc{}).ok() && encoder->recordedCommandCount() == 1u);
    assert(pass->copyBufferToBuffer(8u).ok() && pass->end().ok());
    auto complete = encoder->finish();
    assert(complete && complete.value()->commandCount() == 3u);

    for (const bool prototype : {false, true}) {
        CommandEncoderDesc mixed{"NoProfileInterchange"};
        mixed.maxRecordedCommandCount = 0u;
        if (prototype)
            mixed.prototypeBatch = PrototypeCommandBatchBudget{};
        else
            mixed.retentionBudget = CommandRetentionBudget{};
        const auto rejected = device->createCommandEncoder(mixed);
        assert(!rejected
            && rejected.status().diagnosticIdView() == "RHI-RECORDING-COMMAND-CAPACITY-PROFILE");
    }
    // Storage-range overflow is independent of a caller-supplied capacity.
    RecordingLifecycle countRange;
    std::uint32_t used = UINT32_MAX - 1u;
    countRange.observeCommandCount(used);
    const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
    assert(countRange.commandCapacity(1u));
    assert(!countRange.commandCapacity(2u)
        && countRange.commandCapacity(2u).diagnosticIdView()
            == "RHI-RECORDING-COMMAND-COUNT-OVERFLOW");
    ++used;
    assert(countRange.commandCapacity(0u) && !countRange.commandCapacity(1u));
    assert(core::defaultCpuAllocator().stats().allocationCount == allocations);

    // Result-injection wrappers keep the real encoder's budget. They may not
    // replace a later injected failure with an unsupported-observer rejection.
    tests::CapabilityOverrideDevice forwarding(*device, nullptr);
    CommandEncoderDesc forwardedDesc{"ForwardedCountCapacity"};
    forwardedDesc.maxRecordedCommandCount = 2u;
    auto forwarded = forwarding.createCommandEncoder(forwardedDesc).takeValue();
    auto forwardedPass = forwarded->beginTransferPass({}).takeValue();
    assert(forwardedPass->end().ok() && forwarded->recordedCommandCount() == 2u);
    const auto forwardedFull = forwarded->beginTransferPass({});
    assert(!forwardedFull
        && forwardedFull.status().diagnosticIdView() == "RHI-RECORDING-COMMAND-CAPACITY");
    assert(forwarded->finish());
    // All pass domains, including non-target labels, must refresh the outer
    // observer. A full inner budget must win before a later injected begin.
    for (unsigned domain = 0u; domain != 3u; ++domain) {
        auto inner = device->createCommandEncoder(forwardedDesc).takeValue();
        tests::CommandRecordFailure wrapper(
            *device, *inner, tests::CommandRecordFailure::Point::Begin, "AtCapacity");
        assert(DeviceRuntime::bindRecording(wrapper, *device, 2u));
        if (domain == 0u) {
            auto untargeted = wrapper.beginComputePass({"OtherLabel"}).takeValue();
            assert(untargeted->end().ok());
        } else if (domain == 1u) {
            auto untargeted = wrapper.beginTransferPass({"OtherLabel"}).takeValue();
            assert(untargeted->end().ok());
        } else {
            auto untargeted = wrapper.beginRenderPass({"OtherLabel"}).takeValue();
            assert(untargeted->end().ok());
        }
        const auto refused = wrapper.beginComputePass({"AtCapacity"});
        assert(!refused && refused.status().diagnosticIdView() == "RHI-RECORDING-COMMAND-CAPACITY");
        assert(!wrapper.failed && wrapper.attempts == 0u && wrapper.recordedCommandCount() == 2u);
        assert(wrapper.finish());
    }
    auto failedInner = device->createCommandEncoder(forwardedDesc).takeValue();
    tests::CommandRecordFailure failedFinish(
        *device, *failedInner, tests::CommandRecordFailure::Point::Finish);
    assert(DeviceRuntime::bindRecording(failedFinish, *device, 2u));
    auto beforeFailure = failedFinish.beginTransferPass({}).takeValue();
    assert(beforeFailure->end().ok());
    const auto injected = failedFinish.finish();
    assert(!injected && injected.status().diagnosticIdView() == "TEST-COMMAND-FINISH-FAILED");

    CommandEncoderDesc fixed{"ImmutableCommandCapacity"};
    fixed.maxRecordedCommandCount = 2u;
    auto bound = device->createCommandEncoder(fixed).takeValue();
    assert(DeviceRuntime::bindRecording(*bound, *device));
    assert(DeviceRuntime::bindRecording(*bound, *device, 2u));
    const auto replacement = DeviceRuntime::bindRecording(*bound, *device, 3u);
    assert(!replacement
        && replacement.diagnosticIdView() == "RHI-RECORDING-COMMAND-CAPACITY-ALREADY-BOUND");
    auto exactPass = bound->beginTransferPass({"FixedCapacity"}).takeValue();
    assert(exactPass->end().ok() && bound->recordedCommandCount() == 2u);
    assert(!bound->beginTransferPass({"CannotGrowCapacity"}));
    // Device retirement wins over capacity exhaustion, including zero-cost
    // finalization. A cached budget never authorizes work after loss/retirement.
    device->retireOriginalDeviceLifetime();
    const auto beforeRetired = core::defaultCpuAllocator().stats().allocationCount;
    const auto retiredPass = bound->beginTransferPass({});
    assert(!retiredPass && retiredPass.status().diagnosticIdView() == "RHI-DEVICE-RETIRED");
    const auto retiredFinish = bound->finish();
    assert(!retiredFinish && retiredFinish.status().diagnosticIdView() == "RHI-DEVICE-RETIRED");
    assert(bound->recordedCommandCount() == 2u
        && core::defaultCpuAllocator().stats().allocationCount == beforeRetired);
}

void sharedSubmissionAdmission()
{
    class Queue final : public GpuQueue {
    public:
        Queue() : completion(core::makeShared<tests::ValidatorCompletion>()) {}

        bool* lose = nullptr;
        unsigned calls = 0u, rejections = 0u;
        DeviceAvailability rejectedAvailability;
        std::shared_ptr<tests::ValidatorCompletion> completion;

        GpuQueueRole role() const override { return GpuQueueRole::Graphics; }

        std::uint32_t submitCount() const override { return calls; }

    private:
        void observeRejectedSubmission(const DeviceAvailability& current) noexcept override
        {
            ++rejections;
            rejectedAvailability = current;
        }

        SubmitResult executeSubmit(const CommandBuffer& commands) override
        {
            ++calls;
            if (lose)
                *lose = true;
            return SubmitResult::accepted(completion, commands.commandCount());
        }

        SubmitResult executeSubmit(const CommandBuffer& c, GpuFence*) override
        {
            return executeSubmit(c);
        }

        SubmitResult executeSubmit(const CommandBuffer& c,
            GpuTimelineSemaphore*,
            std::uint64_t,
            GpuTimelineSemaphore*,
            std::uint64_t,
            GpuFence*) override
        {
            return executeSubmit(c);
        }
    } queue;

    class Device final : public tests::CapabilityOverrideDevice {
    public:
        explicit Device(GpuDevice& inner) : CapabilityOverrideDevice(inner, nullptr) {}

        void bind(GpuQueue& value) { bindSubmissionQueue(value); }

        bool lost = false;

    private:
        bool backendDeviceLost() const noexcept override { return lost; }
    };

    auto null = createNullDevice();
    Device device(*null), foreign(*null);
    auto encoder = null->createCommandEncoder({"QueueAdmissionFixture"}).takeValue();
    auto commands = encoder->finish();
    auto unbound = queue.submit(*commands.value());
    assert(!unbound.accepted() && !queue.calls);
    assert(unbound.status().diagnosticIdView() == "RHI-QUEUE-DEVICE-DOMAIN-REQUIRED");
    device.bind(queue);
    bool rejected = false;
    try {
        foreign.bind(queue);
    } catch (const core::DiagnosticError& error) {
        rejected = std::string_view(error.what()) == "RHI-QUEUE-FOREIGN-DEVICE-DOMAIN";
    }
    assert(rejected);
    queue.lose = &device.lost;
    const auto accepted = queue.submit(*commands.value());
    assert(accepted.accepted() && !accepted.ok() && queue.calls == 1u);
    assert(accepted.completion() == queue.completion);
    assert(accepted.status().diagnosticIdView() == "RHI-DEVICE-LOST");
    assert(!queue.rejections);
    assert(accepted.completion()->poll().state == GpuCompletionState::Pending);
    auto refused = queue.submit(*commands.value());
    assert(!refused.accepted() && !refused.completion() && queue.calls == 1u);
    assert(queue.rejections == 1u
        && queue.rejectedAvailability.state == DeviceAvailabilityState::Lost);
    const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
    assert(!queue.submit(*commands.value(), nullptr).accepted());
    assert(!queue.submit(*commands.value(), nullptr, 0u, nullptr, 0u).accepted());
    assert(queue.rejections == 3u && queue.calls == 1u
        && core::defaultCpuAllocator().stats().allocationCount == allocations);
    queue.completion->fail("RHI-TEST-SUBMITTED-DEVICE-LOST");
    queue.completion->signal(); // Late success cannot erase terminal failure.
    assert(accepted.completion()->poll().state == GpuCompletionState::Failed);
    assert(!accepted.completion()->completed());
}

void nativeHostSyncDoesNotAuthorizeReuse()
{
    auto device = createNullDevice();
    auto host = device->createFence().takeValue();
    host->signal();
    auto pending = core::makeShared<tests::ValidatorCompletion>();
    assert(!pending->completed());
    auto result = SubmitResult::accepted(pending, 1u);
    const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
    for (unsigned i = 0; i < 1000u; ++i) {
        auto copy = result.withFailure(Status::failure("RHI-TEST-ACCEPTED-REPORT"));
        assert(copy.accepted() && copy.completion() == pending);
        assert(copy.diagnostics == copy.status().diagnosticIdView());
    }
    assert(core::defaultCpuAllocator().stats().allocationCount == allocations);
    pending->signal();
    assert(result.completion()->completed());
}

void retiredRecordingHasNoSideEffects()
{
    // Real Null objects validate the gates; this is no native loss evidence.
    auto device = createNullDevice();
    auto buffer = device
                      ->createBuffer({"RetiredIndex",
                          16u,
                          ResourceUsage::IndexBuffer,
                          MemoryUsage::CpuToGpu,
                          ResourceState::ShaderRead})
                      .takeValue();
    auto texture = device
                       ->createTexture({"RetiredColor",
                           {4u, 4u, 1u},
                           TextureFormat::Rgba8Unorm,
                           TextureUsage::RenderAttachment,
                           MemoryUsage::GpuOnly,
                           ResourceState::ColorAttachment})
                       .takeValue();
    RenderPassDesc renderDesc;
    RenderPassColorAttachmentDesc color;
    color.target = texture->id();
    color.format = texture->desc().format;
    color.loadOp = LoadOp::Clear;
    renderDesc.colorAttachments.push_back(color);
    auto renderEncoder = device->createCommandEncoder({}).takeValue();
    auto computeEncoder = device->createCommandEncoder({}).takeValue();
    auto transferEncoder = device->createCommandEncoder({}).takeValue();
    auto barriers = device->createCommandEncoder({}).takeValue();
    auto secondary = device->createSecondaryCommandEncoder({}).takeValue();
    auto bundle = device->createRenderBundleEncoder({}).takeValue();
    auto render = renderEncoder->beginRenderPass(renderDesc);
    auto compute = computeEncoder->beginComputePass({});
    auto transfer = transferEncoder->beginTransferPass({});
    assert(render && compute && transfer);
    const auto renderCount = renderEncoder->recordedCommandCount();
    const auto computeCount = computeEncoder->recordedCommandCount();
    const auto transferCount = transferEncoder->recordedCommandCount();
    device->retireOriginalDeviceLifetime();
    const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
    const auto rejected = [](const auto& result) {
        assert(result.status().diagnosticIdView() == "RHI-DEVICE-RETIRED");
    };
    for (unsigned i = 0u; i < 1000u; ++i) {
        rejected(render.value()->setViewport({0.0f, 0.0f, 4.0f, 4.0f, 0.0f, 1.0f}));
        rejected(render.value()->setScissor({0u, 0u, 4u, 4u}));
        rejected(compute.value()->dispatch(1u, 1u, 1u));
        rejected(transfer.value()->copyBufferToBuffer(4u));
        rejected(render.value()->end());
        rejected(compute.value()->end());
        rejected(transfer.value()->end());
        rejected(barriers->transition(*buffer, ResourceState::ShaderRead, ResourceState::CopyDst));
        rejected(
            barriers->transition(*texture, ResourceState::ColorAttachment, ResourceState::CopySrc));
        assert(barriers->pushDebugGroup("Retired").diagnosticIdView() == "RHI-DEVICE-RETIRED");
        assert(barriers->popDebugGroup().diagnosticIdView() == "RHI-DEVICE-RETIRED");
        assert(barriers->insertDebugMarker("Retired").diagnosticIdView() == "RHI-DEVICE-RETIRED");
        rejected(secondary->bindIndexBuffer(*buffer, IndexFormat::Uint16, 0u));
        rejected(secondary->drawIndexed(3u, 1u, 0u, 0, 0u));
        rejected(bundle->bindIndexBuffer(*buffer, IndexFormat::Uint16));
        rejected(bundle->drawIndexed(3u, 1u, 0u, 0, 0u));
    }
    assert(core::defaultCpuAllocator().stats().allocationCount == allocations);
    assert(renderEncoder->recordedCommandCount() == renderCount
        && computeEncoder->recordedCommandCount() == computeCount
        && transferEncoder->recordedCommandCount() == transferCount
        && barriers->recordedCommandCount() == 0u);
    assert(buffer->state() == ResourceState::ShaderRead
        && texture->state() == ResourceState::ColorAttachment);
    rejected(renderEncoder->finish());
    rejected(computeEncoder->finish());
    rejected(transferEncoder->finish());
    rejected(barriers->finish());
    rejected(secondary->finish());
    rejected(bundle->finish());
    assert(!device->queue().submitCount());
}

void acceptedFailureKeepsCompletion()
{
    auto owner = core::makeShared<tests::ValidatorCompletion>();
    std::weak_ptr<tests::ValidatorCompletion> retained = owner;
    std::optional<SubmitResult> result{
        SubmitResult::accepted(owner, 7u, Status::failure("RHI-TEST-POST-ACCEPTANCE-BOOKKEEPING"))};
    owner.reset();
    assert(!retained.expired());
    assert(!result->ok() && result->accepted() && result->submittedCommandCount == 7u);
    assert(result->completion()->poll().state == GpuCompletionState::Pending);
    assert(result->status().diagnosticIdView() == "RHI-TEST-POST-ACCEPTANCE-BOOKKEEPING");
    auto backend = retained.lock();
    backend->fail("RHI-TEST-SUBMITTED-DEVICE-LOST");
    assert(result->completion()->poll().state == GpuCompletionState::Failed);
    assert(!result->completion()->wait());
    backend.reset();
    result.reset();
    assert(retained.expired());
    auto rejected = SubmitResult::rejected(Status::failure("RHI-TEST-SUBMIT-REFUSED"));
    assert(!rejected && !rejected.accepted() && !rejected.completion());
}
} // namespace

int main()
{
    validationModesPreserveAdmission();
    dispatchGroupFacts();
    passPublicationTransactions();
    passAndFinishTransitions();
    acceptedFailureKeepsCompletion();
    stalePassAndFailedEnd();
    ordinaryCommandCountAdmission();
    sharedSubmissionAdmission();
    nativeHostSyncDoesNotAuthorizeReuse();
    retiredRecordingHasNoSideEffects();
}
