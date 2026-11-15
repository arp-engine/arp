#include "../fixtures/frame_input_lifecycle_checks.h"
#include "core/memory/cpu_allocator.h"
#include "platform/frame_input_admission.h"
#include "platform/native/acquired_frame_submission.h"
#include "renderer/render_graph/compiled_frame_graph.h"
#include "rhi/backends/null/null_backend.h"
#include "rhi/frontend/resource/resource_texture_state_control.h"
#include "rhi/gpu_swapchain.h"
#include "tests/fixtures/capability_override_device.h"
#include "tests/fixtures/render_graph_resource_management_smoke.h"
#include "tests/fixtures/submission_outcome_queue.h"
#include "tests/fixtures/validator_completion.h"

#include <atomic>
#include <cassert>
#include <cstdio>
#include <string_view>

namespace {
class DiscardFailureSwapchain final : public arp::rhi::Swapchain {
public:
    explicit DiscardFailureSwapchain(arp::rhi::Swapchain& wrapped) : wrapped_(wrapped) {}

    std::uint32_t imageCount() const override { return wrapped_.imageCount(); }

    std::uint32_t maxFramesInFlight() const override { return wrapped_.maxFramesInFlight(); }

    arp::rhi::AcquiredFrame acquireNextFrame() override
    {
        ++acquireCalls;
        lastAcquired = wrapped_.acquireNextFrame();
        return lastAcquired;
    }

    bool isFrameAcquired(const arp::rhi::AcquiredFrame& frame) const noexcept override
    {
        return wrapped_.isFrameAcquired(frame);
    }

    arp::rhi::AcquiredSwapchainImage acquiredImage(const arp::rhi::AcquiredFrame& frame) override
    {
        return wrapped_.acquiredImage(frame);
    }

    arp::rhi::FrameDiscardResult discardFrame(const arp::rhi::AcquiredFrame& frame) override
    {
        ++discardCalls;
        if (failDiscard) {
            if (invalidateOnFailure)
                assert(wrapped_.discardFrame(frame).success);
            return arp::rhi::makeFrameDiscardFailureResult(
                "TEST-NATIVE-DISCARD-FAILED", frame.frameSerial, frame.frameIndex);
        }
        return wrapped_.discardFrame(frame);
    }

    arp::rhi::PresentResult present(const arp::rhi::AcquiredFrame& frame,
        const arp::rhi::FramePresentationCompletion& completion = {}) override
    {
        ++presentCalls;
        lastPresentedCompletion = completion.renderCompletion;
        if (failPresent)
            return arp::rhi::makePresentFailureResult(
                "TEST-PRESENT-REFUSED", frame.frameSerial, frame.frameIndex);
        return wrapped_.present(frame, completion);
    }

    arp::rhi::SwapchainLifecycleResult setSurfaceAvailable(bool available) override
    {
        return wrapped_.setSurfaceAvailable(available);
    }

    arp::rhi::SwapchainLifecycleResult resize(const arp::rhi::Extent2D& extent) override
    {
        return wrapped_.resize(extent);
    }

    arp::rhi::SwapchainLifecycleResult reconfigure(
        const arp::rhi::SwapchainReconfigureRequest& request) override
    {
        return wrapped_.reconfigure(request);
    }

    arp::rhi::SwapchainPresentationStatus presentationStatus() const override
    {
        return wrapped_.presentationStatus();
    }

    bool failDiscard = true;
    bool failPresent = false;
    bool invalidateOnFailure = false;
    unsigned discardCalls = 0u;
    unsigned acquireCalls = 0u;
    unsigned presentCalls = 0u;
    arp::rhi::AcquiredFrame lastAcquired;
    std::weak_ptr<const arp::rhi::GpuCompletion> lastPresentedCompletion;

private:
    arp::rhi::Swapchain& wrapped_;
};

using ControlledCompletionFence = arp::tests::ValidatorCompletion;

void verifyPresentationStateObservation()
{
    using namespace arp;
    const rhi::TextureDesc desc{"PresentObservation",
        {16u, 16u, 1u},
        rhi::TextureFormat::Bgra8Unorm,
        rhi::TextureUsage::RenderAttachment,
        rhi::MemoryUsage::GpuOnly,
        rhi::ResourceState::Undefined};
    rhi::common::RecordedTextureStateControl state(desc, desc.initialState);
    const auto range = rhi::defaultTextureSubresourceRange(desc);
    core::MutationJournal submitted, unrelated;
    assert(!state.write(range, desc.initialState, rhi::ResourceState::Present, &submitted));
    assert(std::string_view(state.presentationDiagnostic()) == "RHI-FRAME-PRESENT-STATE-PENDING");
    assert(std::string_view(state.presentationDiagnostic(&unrelated))
        == "RHI-FRAME-PRESENT-STATE-PENDING");
    // Pure ownership rule only: a backend must independently prove acceptance
    // before supplying this journal. No native completion is manufactured here.
    assert(!state.presentationDiagnostic(&submitted) && state.pending());
    assert(!state.write(
        range, rhi::ResourceState::Present, rhi::ResourceState::ColorAttachment, &submitted));
    assert(std::string_view(state.presentationDiagnostic(&submitted)) == "RHI-FRAME-PRESENT-STATE");
    submitted.rollback();
    assert(state.uniformWholeState() == desc.initialState);
    assert(std::string_view(state.presentationDiagnostic()) == "RHI-FRAME-PRESENT-STATE");
    core::MutationJournal accepted;
    assert(!state.write(range, desc.initialState, rhi::ResourceState::Present, &accepted));
    accepted.commit();
    assert(!state.presentationDiagnostic());
    state.invalidate();
    assert(std::string_view(state.presentationDiagnostic()) == "RHI-FRAME-PRESENT-STATE-INACTIVE");
}

void verifyAcquiredImagePresentState()
{
    using namespace arp;
    auto device = rhi::createNullDevice();
    auto swapchain =
        device->createSwapchain({"PresentState", {16u, 16u}, rhi::TextureFormat::Bgra8Unorm, 2u})
            .takeValue();
    auto frame = swapchain->acquireNextFrame();
    auto image = swapchain->acquiredImage(frame);
    assert(image.success && image.texture);
    auto alias = swapchain->acquiredImage(frame);
    assert(alias.success && alias.texture && alias.texture->id() != image.texture->id());
    assert(swapchain->present(frame).diagnostics == "RHI-FRAME-PRESENT-STATE");

    // Finishing does not submit, and destroying the command restores state.
    {
        auto encoder = device->createCommandEncoder({"AbandonedPresent"}).takeValue();
        encoder
            ->transition(*image.texture, rhi::ResourceState::Undefined, rhi::ResourceState::Present)
            .status()
            .requireSuccess();
        auto commands = encoder->finish().takeValue();
        assert(swapchain->present(frame).diagnostics == "RHI-FRAME-PRESENT-STATE-PENDING");
        assert(swapchain->isFrameAcquired(frame));
    }
    assert(image.texture->state() == rhi::ResourceState::Undefined);
    assert(alias.texture->state() == image.texture->state());
    assert(swapchain->present(frame).diagnostics == "RHI-FRAME-PRESENT-STATE");

    // A previous Present transition cannot authorize a different final state.
    {
        auto encoder = device->createCommandEncoder({"OverwrittenPresent"}).takeValue();
        encoder
            ->transition(*image.texture, rhi::ResourceState::Undefined, rhi::ResourceState::Present)
            .status()
            .requireSuccess();
        encoder
            ->transition(
                *image.texture, rhi::ResourceState::Present, rhi::ResourceState::ColorAttachment)
            .status()
            .requireSuccess();
        auto commands = encoder->finish().takeValue();
        auto submitted = device->queue().submit(*commands);
        assert(submitted.accepted());
        assert(swapchain->present(frame, {submitted.completion()}).diagnostics
            == "RHI-FRAME-PRESENT-STATE");
        assert(swapchain->isFrameAcquired(frame));
        assert(!swapchain->discardFrame(frame).success);
    }

    // The failed accepted frame cannot be replaced by an unrelated completion.
    // End that validator surface, then acquire an independent frame for success.
    image.texture.reset();
    alias.texture.reset();
    swapchain = device
                    ->createSwapchain(
                        {"AcceptedPresentState", {16u, 16u}, rhi::TextureFormat::Bgra8Unorm, 2u})
                    .takeValue();
    frame = swapchain->acquireNextFrame();
    image = swapchain->acquiredImage(frame);
    assert(image.success && image.texture);
    auto encoder = device->createCommandEncoder({"AcceptedPresent"}).takeValue();
    encoder->transition(*image.texture, rhi::ResourceState::Undefined, rhi::ResourceState::Present)
        .status()
        .requireSuccess();
    auto commands = encoder->finish().takeValue();
    auto submitted = device->queue().submit(*commands);
    assert(submitted.accepted());
    // Frame custody observes the same state even after facade destruction.
    image.texture.reset();
    assert(swapchain->present(frame, {submitted.completion()}).success);
    const auto next = swapchain->acquireNextFrame();
    auto nextImage = swapchain->acquiredImage(next);
    assert(nextImage.success && nextImage.texture->state() == rhi::ResourceState::Undefined);
    assert(swapchain->present(next).diagnostics == "RHI-FRAME-PRESENT-STATE");
    assert(swapchain->discardFrame(next).success);
}

void verifyResourceSmokeSubmissionCustody()
{
    using namespace arp;
    enum class Failure { Record, Rejected, AcceptedError, Present };
    for (const auto failure :
        {Failure::Record, Failure::Rejected, Failure::AcceptedError, Failure::Present}) {
        auto device = rhi::createNullDevice();
        tests::CapabilityOverrideDevice failing(*device, nullptr);
        tests::SubmissionOutcomeQueue queue(device->queue());
        failing.overrideQueue(&queue);
        queue.reject = failure == Failure::Rejected;
        queue.failAfterAcceptance = failure == Failure::AcceptedError;
        if (failure == Failure::Record)
            failing.failComputeRecording(
                "ResourceManagementProduceA", tests::CommandRecordFailure::Point::RenderEnd);
        auto swapchain =
            device
                ->createSwapchain(
                    {"ResourceSmokeCustody", {16u, 16u}, rhi::TextureFormat::Rgba8Unorm, 2u})
                .takeValue();
        DiscardFailureSwapchain observed(*swapchain);
        observed.failDiscard = false;
        observed.failPresent = failure == Failure::Present;
        render_graph::RenderGraphResourceManagementSmokeRunner runner(failing, &observed);
        const render_graph::RenderGraphResourceManagementSmokeConfig config{
            2u, {16u, 16u, 1u}, rhi::TextureFormat::Rgba8Unorm};
        const auto report = runner.run(config);
        assert(!report.success && observed.acquireCalls == 1u);
        const auto accepted = failure == Failure::AcceptedError || failure == Failure::Present;
        assert(queue.submitCount() == (accepted ? 1u : 0u));
        assert(observed.discardCalls == (accepted ? 0u : 1u));
        assert(observed.isFrameAcquired(observed.lastAcquired) == accepted);
        if (failure == Failure::Record)
            assert(failing.computeRecordingFailureStats().failed);
        if (failure == Failure::Rejected)
            assert(report.diagnostics.find("test-submit-rejected") != core::pmr::String::npos);
        if (failure == Failure::AcceptedError)
            assert(report.diagnostics.find("test-post-submit-report-failed")
                != core::pmr::String::npos);
        if (failure == Failure::Present) {
            assert(report.diagnostics.find("TEST-PRESENT-REFUSED") != core::pmr::String::npos);
            assert(observed.presentCalls == 1u && !observed.lastPresentedCompletion.expired());
        }
        if (accepted) {
            // Neither another run nor completed Null validation can turn the
            // retained accepted acquisition into a pre-submit cancellation.
            assert(runner.run(config).diagnostics == "RG-SMOKE-FRAME-RETAINED");
            assert(observed.acquireCalls == 1u && !observed.discardCalls);
            assert(observed.setSurfaceAvailable(false).success);
        } else {
            failing.clearComputeRecordingFailure();
            queue.reject = false;
            assert(runner.run(config).success);
        }
    }
}

void verifyPresentationRefusalKeepsAcceptedFrame()
{
    using namespace arp;
    auto device = rhi::createNullDevice();
    auto swapchain =
        device->createSwapchain({"PresentRefusal", {16u, 16u}, rhi::TextureFormat::Bgra8Unorm, 2u})
            .takeValue();
    DiscardFailureSwapchain observed(*swapchain);
    observed.failPresent = true;
    core::SharedPtr<const rhi::GpuCompletion> presentation;
    for (auto state : {rhi::GpuCompletionState::Pending,
             rhi::GpuCompletionState::Completed,
             rhi::GpuCompletionState::Failed}) {
        auto current = observed.acquireNextFrame();
        const auto original = current;
        assert(current.success);
        auto completion = core::makeShared<tests::ValidatorCompletion>();
        if (state == rhi::GpuCompletionState::Completed)
            completion->signal();
        else if (state == rhi::GpuCompletionState::Failed)
            completion->fail("TEST-PRESENT-COMPLETION-FAILED");
        // External graphs supply their exact accepted credential at present.
        // Refusal must retain it before any error unwinding or retry.
        assert(!presentation);
        const auto refused = platform::AcquiredFrameSubmission::presentFrame(
            observed, current, presentation, {completion});
        assert(!refused.success && refused.diagnostics == "TEST-PRESENT-REFUSED");
        assert(current.success && current.frameSerial == original.frameSerial
            && current.frameIndex == original.frameIndex && presentation == completion);
        assert(observed.isFrameAcquired(current) && !observed.discardCalls
            && !completion->pollCount());
        const auto otherCompletion = core::makeShared<tests::ValidatorCompletion>();
        const auto presentedBeforeMismatch = observed.presentCalls;
        const auto mismatch = platform::AcquiredFrameSubmission::presentFrame(
            observed, current, presentation, {otherCompletion});
        assert(!mismatch.success && mismatch.diagnostics == "RHI-FRAME-PRESENT-COMPLETION-MISMATCH"
            && observed.presentCalls == presentedBeforeMismatch && presentation == completion
            && observed.isFrameAcquired(current) && !completion->pollCount());
        if (state != rhi::GpuCompletionState::Failed) {
            observed.failPresent = false;
            assert(platform::AcquiredFrameSubmission::presentFrame(observed, current, presentation)
                    .success);
            assert(!current.success && !presentation && !observed.isFrameAcquired(original));
            // Pending presentation must not allow reuse of its exact slot.
            const auto other = observed.acquireNextFrame();
            assert(other.success && other.frameIndex != original.frameIndex);
            if (state == rhi::GpuCompletionState::Pending) {
                assert(!observed.acquireNextFrame().success);
                completion->signal();
            }
            observed.failDiscard = false;
            assert(observed.discardFrame(other).success);
            observed.discardCalls = 0u;
            observed.failDiscard = true;
            observed.failPresent = true;
        }
        // Explicit Null termination cleans the failed credential; it does not
        // model native completion or authorize pre-submit rollback.
        assert(observed.setSurfaceAvailable(false).success);
        current = {};
        presentation.reset();
        assert(observed.setSurfaceAvailable(true).success);
    }
    auto current = observed.acquireNextFrame();
    const auto refused =
        platform::AcquiredFrameSubmission::presentFrame(observed, current, presentation);
    assert(!refused.success && current.success && observed.isFrameAcquired(current)
        && observed.discardCalls == 1u);
    {
        platform::AcquiredFrameSubmission cancel(observed, current, current, presentation);
    }
    assert(current.success && observed.isFrameAcquired(current) && observed.discardCalls == 2u);
    observed.failDiscard = false;
    {
        platform::AcquiredFrameSubmission cancel(observed, current, current, presentation);
    }
    assert(!current.success && observed.discardCalls == 3u);
}

void verifyAcceptedFrameSurvivesReportingFailure()
{
    using namespace arp;
    auto device = rhi::createNullDevice();
    auto swapchain =
        device->createSwapchain({"SubmissionScope", {16u, 16u}, rhi::TextureFormat::Bgra8Unorm, 2u})
            .takeValue();
    DiscardFailureSwapchain observed(*swapchain);
    observed.failDiscard = false;
    core::SharedPtr<const rhi::GpuCompletion> presentation;
    auto current = observed.acquireNextFrame();
    {
        platform::AcquiredFrameSubmission unsubmitted(observed, current, current, presentation);
    }
    assert(observed.discardCalls == 1u && !current.success && !presentation);

    // Validator credentials exercise platform ownership, not native completion.
    for (auto state : {rhi::GpuCompletionState::Pending,
             rhi::GpuCompletionState::Completed,
             rhi::GpuCompletionState::Failed}) {
        current = observed.acquireNextFrame();
        assert(current.success);
        auto completion = core::makeShared<tests::ValidatorCompletion>();
        if (state == rhi::GpuCompletionState::Completed)
            completion->signal();
        else if (state == rhi::GpuCompletionState::Failed)
            completion->fail("TEST-ACCEPTED-FRAME-COMPLETION-FAILED");
        const auto accepted = rhi::SubmitResult::accepted(
            completion, 1u, rhi::Status::failure("TEST-ACCEPTED-FRAME-REPORT-FAILED"));
        try {
            platform::AcquiredFrameSubmission submission(observed, current, current, presentation);
            const auto before = core::defaultCpuAllocator().stats().allocationCount;
            submission.onSubmitted({}, accepted.completion());
            assert(core::defaultCpuAllocator().stats().allocationCount == before);
            // FrameGraph can throw after notifying observers of acceptance.
            throw core::DiagnosticError(accepted.status().diagnosticId());
        } catch (const core::DiagnosticError& error) {
            assert(std::string_view(error.what()) == "TEST-ACCEPTED-FRAME-REPORT-FAILED");
        }
        assert(observed.discardCalls == 1u && current.success);
        assert(observed.isFrameAcquired(current) && presentation == completion);
        assert(completion->pollCount() == 0u); // No wait/poll authorizes cancellation.
        // Explicit Null termination for fixture cleanup, including Failed.
        assert(observed.setSurfaceAvailable(false).success);
        current = {};
        presentation.reset();
        assert(observed.setSurfaceAvailable(true).success);
    }
}

void verifyPresentationCompletionRetiresTheExactSlot()
{
    using namespace arp;
    auto device = rhi::createNullDevice();
    auto swapchain = device
                         ->createSwapchain({
                             "PresentationCompletion",
                             {16u, 16u},
                             rhi::TextureFormat::Bgra8Unorm,
                             2u,
                         })
                         .takeValue();
    assert(swapchain);
    auto pendingFence = core::makeShared<ControlledCompletionFence>();
    const auto first = swapchain->acquireNextFrame();
    assert(first.success && first.frameIndex == 0u);
    assert(swapchain->present(first, {pendingFence}).success);
    const auto second = swapchain->acquireNextFrame();
    assert(second.success && second.frameIndex == 1u);
    const auto blocked = swapchain->acquireNextFrame();
    assert(!blocked.success && blocked.status == rhi::AcquireStatus::NotReady);
    pendingFence->signal();
    const auto recycled = swapchain->acquireNextFrame();
    assert(recycled.success && recycled.frameIndex == first.frameIndex);
    assert(swapchain->discardFrame(recycled).success);
    assert(swapchain->discardFrame(second).success);
}

void verifyExternalGraphAcceptanceCustody()
{
    using namespace arp;
    for (unsigned outcome = 0; outcome < 3; ++outcome) {
        auto original = rhi::createNullDevice();
        tests::CapabilityOverrideDevice device(*original, nullptr);
        tests::SubmissionOutcomeQueue queue(original->queue());
        queue.reject = outcome == 0;
        queue.failAfterAcceptance = outcome == 1;
        device.overrideQueue(&queue);
        auto swapchain =
            original
                ->createSwapchain(
                    {"ExternalGraphCustody", {16u, 16u}, rhi::TextureFormat::Bgra8Unorm, 2u})
                .takeValue();
        DiscardFailureSwapchain observed(*swapchain);
        observed.failDiscard = false;
        auto current = observed.acquireNextFrame();
        render_graph::FrameGraph graph(device);
        graph.addPass("ExternalFrame")
            .externalSideEffects()
            .execute([](render_graph::RenderContext&) {});
        const auto compiled = graph.compile();
        core::SharedPtr<const rhi::GpuCompletion> credential;
        bool failed = false;
        try {
            platform::AcquiredFrameSubmission scope(observed, current, current, credential);
            scope.executeGraph(graph, compiled);
        } catch (const core::DiagnosticError& error) {
            failed = true;
            assert(std::string_view(error.what())
                == (outcome == 0 ? "test-submit-rejected" : "test-post-submit-report-failed"));
        }
        assert(failed == (outcome != 2));
        assert(bool(credential) == (outcome != 0));
        assert(credential == graph.submissionCompletion());
        assert(observed.discardCalls == (outcome == 0 ? 1u : 0u));
        assert(current.success == (outcome != 0));
        if (outcome != 0) {
            const auto retained = credential;
            graph.resetForNextFrame();
            assert(!graph.submissionCompletion() && credential == retained);
            assert(platform::AcquiredFrameSubmission::presentFrame(observed, current, credential)
                    .success);
            assert(!current.success && !credential);
        }
    }
}

void verifySharedReadinessBeforeAcquisition()
{
    using namespace arp;
    auto device = rhi::createNullDevice();
    auto swapchain =
        device
            ->createSwapchain(
                {"SharedInputReadiness", {16u, 16u}, rhi::TextureFormat::Bgra8Unorm, 2u})
            .takeValue();
    assert(swapchain);
    DiscardFailureSwapchain observed(*swapchain);
    observed.failDiscard = false;
    platform::FrameInputAdmission admission;
    bool sharedReady = false;
    bool slotReady = false;
    unsigned slotQueries = 0u;
    unsigned sharedQueries = 0u;
    const auto poll = [&] {
        return admission.acquire(
            observed,
            [&](std::uint32_t) {
                ++slotQueries;
                return slotReady;
            },
            [&] {
                ++sharedQueries;
                return sharedReady;
            });
    };
    for (unsigned i = 0u; i < 8u; ++i) {
        const auto pending = poll();
        assert(!pending.success && pending.status == rhi::AcquireStatus::NotReady
            && pending.recoverable && !pending.swapchainRebuildRequired
            && pending.frameSerial == 0u);
    }
    assert(!admission.pending() && observed.acquireCalls == 0u && slotQueries == 0u);
    sharedReady = true;
    const auto slotPending = poll();
    assert(!slotPending.success && slotPending.status == rhi::AcquireStatus::NotReady
        && slotPending.frameSerial != 0u && admission.pending());
    assert(observed.acquireCalls == 1u && slotQueries == 1u);
    sharedReady = false;
    for (unsigned i = 0u; i < 8u; ++i) {
        const auto retained = poll();
        assert(retained.frameSerial == slotPending.frameSerial
            && retained.frameIndex == slotPending.frameIndex && !retained.success);
    }
    assert(observed.acquireCalls == 1u && slotQueries == 1u);
    assert(observed
            .discardFrame(
                rhi::makeAcquireSuccessResult(slotPending.frameSerial, slotPending.frameIndex))
            .success);
    const auto beforeInvalidation = sharedQueries;
    const auto invalidated = poll();
    assert(!invalidated.success && invalidated.status == rhi::AcquireStatus::NotReady
        && invalidated.diagnostics == "PLATFORM-FRAME-INPUT-ACQUISITION-INVALIDATED");
    assert(!admission.pending() && sharedQueries == beforeInvalidation);
    sharedReady = slotReady = true;
    const auto first = poll();
    assert(first.success && !admission.pending() && observed.acquireCalls == 2u);
    const auto second = poll();
    assert(second.success && second.frameIndex != first.frameIndex && observed.acquireCalls == 3u);
    assert(observed.discardFrame(first).success && observed.discardFrame(second).success);
    slotReady = false;
    assert(poll().status == rhi::AcquireStatus::NotReady && admission.pending());
    sharedReady = false;
    assert(admission.cancel().success && !admission.pending());
}

void verifyDiscardFailureRetention()
{
    using namespace arp;
    auto device = rhi::createNullDevice();
    auto swapchain =
        device->createSwapchain({"DiscardFailure", {16u, 16u}, rhi::TextureFormat::Bgra8Unorm, 2u})
            .takeValue();
    DiscardFailureSwapchain injected(*swapchain);
    platform::FrameInputAdmission admission;
    assert(admission
               .acquire(injected,
                   [](std::uint32_t) {
                       return false;
                   })
               .status
        == rhi::AcquireStatus::NotReady);
    const auto failed = admission.cancel();
    assert(!failed.success && failed.diagnostics == "TEST-NATIVE-DISCARD-FAILED");
    assert(admission.pending() && injected.discardCalls == 1u);
    injected.failDiscard = false;
    assert(admission.cancel().success && !admission.pending());
    assert(injected.discardCalls == 2u);
    injected.failDiscard = true;
    injected.invalidateOnFailure = true;
    assert(admission
               .acquire(injected,
                   [](std::uint32_t) {
                       return false;
                   })
               .status
        == rhi::AcquireStatus::NotReady);
    const auto releasedButFailed = admission.cancel();
    assert(!releasedButFailed.success && admission.pending());
    const auto alreadyInvalidated = admission.cancel();
    assert(alreadyInvalidated.success
        && alreadyInvalidated.status == rhi::FrameDiscardStatus::AlreadyInvalidated);
    assert(!admission.pending() && injected.discardCalls == 3u);
}

void verifyPendingSurfaceInvalidation()
{
    using namespace arp;
    auto device = rhi::createNullDevice();
    auto swapchain =
        device->createSwapchain({"PendingLoss", {16u, 16u}, rhi::TextureFormat::Bgra8Unorm, 2u})
            .takeValue();
    assert(swapchain);
    platform::FrameInputAdmission admission;
    const auto pending = admission.acquire(*swapchain, [](std::uint32_t) {
        return false;
    });
    assert(pending.status == rhi::AcquireStatus::NotReady);
    assert(swapchain->setSurfaceAvailable(false).success);
    assert(swapchain->setSurfaceAvailable(true).success);
    const auto resumed = admission.acquire(*swapchain, [](std::uint32_t) {
        return true;
    });
    const auto image = swapchain->acquiredImage(resumed);
    std::fprintf(stderr,
        "pending surface loss: admitted=%d oldSerial=%llu returnedSerial=%llu imageValid=%d\n",
        resumed.success,
        static_cast<unsigned long long>(pending.frameSerial),
        static_cast<unsigned long long>(resumed.frameSerial),
        image.success);
    // A lifecycle-invalidated acquisition must never be handed to a consumer.
    assert(!resumed.success);
    assert(resumed.status == rhi::AcquireStatus::NotReady && !admission.pending());
    const auto recovered = admission.acquire(*swapchain, [](std::uint32_t) {
        return true;
    });
    assert(recovered.success && recovered.frameSerial != pending.frameSerial);
    assert(swapchain->acquiredImage(recovered).success);
    assert(swapchain->discardFrame(recovered).success);
    tests::verifyFrameInputLifecycle(
        *swapchain, {"PendingLoss", {16u, 16u}, rhi::TextureFormat::Bgra8Unorm, 2u});
}

void verifyInputAdmission()
{
    using namespace arp;
    auto device = rhi::createNullDevice();
    auto swapchain =
        device->createSwapchain({"Admission", {16u, 16u}, rhi::TextureFormat::Bgra8Unorm, 2u})
            .takeValue();
    auto foreign =
        device->createSwapchain(
                  {"ForeignAdmission", {16u, 16u}, rhi::TextureFormat::Bgra8Unorm, 2u})
            .takeValue();
    assert(swapchain && foreign);
    bool ready = false;
    const auto readiness = [&](std::uint32_t) {
        return ready;
    };
    platform::FrameInputAdmission admission;
    const auto pending = admission.acquire(*swapchain, readiness);
    assert(!pending.success && pending.status == rhi::AcquireStatus::NotReady);
    assert(pending.recoverable && !pending.swapchainRebuildRequired && !pending.surfaceLost);
    assert(admission.pending());
    const auto other = swapchain->acquireNextFrame();
    assert(other.success && other.frameIndex != pending.frameIndex);
    assert(!swapchain->acquireNextFrame().success);
    for (unsigned attempt = 0u; attempt != 4u; ++attempt) {
        const auto retry = admission.acquire(*swapchain, readiness);
        assert(retry.status == rhi::AcquireStatus::NotReady);
        assert(retry.frameIndex == pending.frameIndex && retry.frameSerial == pending.frameSerial);
    }
    const auto wrongOwner = admission.acquire(*foreign, readiness);
    assert(!wrongOwner.success && wrongOwner.diagnostics == "PLATFORM-FRAME-INPUT-OWNER-MISMATCH");
    ready = true;
    const auto admitted = admission.acquire(*swapchain, readiness);
    assert(admitted.success && admitted.frameSerial == pending.frameSerial);
    assert(admitted.frameIndex == pending.frameIndex && !admission.pending());
    assert(swapchain->discardFrame(admitted).success);
    assert(swapchain->discardFrame(other).success);
    ready = false;
    assert(admission.acquire(*swapchain, readiness).status == rhi::AcquireStatus::NotReady);
    assert(admission.cancel().success && !admission.pending());
    assert(admission.cancel().success);
    {
        platform::FrameInputAdmission abandoned;
        assert(abandoned.acquire(*swapchain, readiness).status == rhi::AcquireStatus::NotReady);
    }
    // Cancel and destruction each released their exact acquired slot.
    const auto a = swapchain->acquireNextFrame();
    const auto b = swapchain->acquireNextFrame();
    assert(a.success && b.success && a.frameIndex != b.frameIndex);
    assert(swapchain->discardFrame(a).success && swapchain->discardFrame(b).success);
    assert(swapchain->setSurfaceAvailable(false).success);
    const auto lost = admission.acquire(*swapchain, readiness);
    assert(!lost.success && lost.status == rhi::AcquireStatus::SurfaceLost);
    assert(!admission.pending());
}
} // namespace

int main()
{
    verifyExternalGraphAcceptanceCustody();
    verifyPresentationStateObservation();
    verifyAcquiredImagePresentState();
    verifyPresentationRefusalKeepsAcceptedFrame();
    verifyResourceSmokeSubmissionCustody();
    verifyAcceptedFrameSurvivesReportingFailure();
    verifySharedReadinessBeforeAcquisition();
    verifyPresentationCompletionRetiresTheExactSlot();
    verifyDiscardFailureRetention();
    verifyPendingSurfaceInvalidation();
    verifyInputAdmission();
    auto device = arp::rhi::createNullDevice();
    auto swapchain = device
                         ->createSwapchain({
                             "MainSurface",
                             {1280, 720},
                             arp::rhi::TextureFormat::Bgra8Unorm,
                             2u,
                         })
                         .takeValue();
    assert(swapchain);
    assert(swapchain->imageCount() == 2u);
    assert(swapchain->maxFramesInFlight() == 2u);

    auto frame0 = swapchain->acquireNextFrame();
    assert(frame0.success);
    assert(frame0.frameIndex == 0u);

    auto frame1 = swapchain->acquireNextFrame();
    assert(frame1.success);
    assert(frame1.frameIndex == 1u);

    auto frame2 = swapchain->acquireNextFrame();
    assert(!frame2.success);
    assert(frame2.diagnostics.find("frame slot") != std::pmr::string::npos);

    const auto presented0 = swapchain->present(frame0);
    assert(presented0.success);
    assert(presented0.frameIndex == frame0.frameIndex);

    auto frame3 = swapchain->acquireNextFrame();
    assert(frame3.success);
    assert(frame3.frameIndex == frame0.frameIndex);

    const auto discarded3 = swapchain->discardFrame(frame3);
    assert(discarded3.success);
    assert(discarded3.frameIndex == frame3.frameIndex);

    auto frame4 = swapchain->acquireNextFrame();
    assert(frame4.success);
    assert(frame4.frameIndex == frame3.frameIndex);
    const auto presented4 = swapchain->present(frame4);
    assert(presented4.success);

    arp::rhi::AcquiredFrame invalidFrame;
    invalidFrame.frameIndex = 99;
    const auto invalidPresent = swapchain->present(invalidFrame);
    assert(!invalidPresent.success);
    assert(invalidPresent.diagnostics.find("present") != std::pmr::string::npos);
    const auto invalidDiscard = swapchain->discardFrame(invalidFrame);
    assert(!invalidDiscard.success);
    assert(invalidDiscard.diagnostics.find("discard") != std::pmr::string::npos);

    auto surfaceLost = swapchain->setSurfaceAvailable(false);
    assert(surfaceLost.success);
    assert(!surfaceLost.acquireAllowed);
    assert(!surfaceLost.presentAllowed);
    assert(surfaceLost.releaseSurfaceResources);

    auto acquireWhileLost = swapchain->acquireNextFrame();
    assert(!acquireWhileLost.success);
    assert(acquireWhileLost.diagnostics.find("surface") != std::pmr::string::npos);

    const auto presentWhileLost = swapchain->present(frame1);
    assert(!presentWhileLost.success);
    assert(presentWhileLost.diagnostics.find("surface") != std::pmr::string::npos);

    auto surfaceRestored = swapchain->setSurfaceAvailable(true);
    assert(surfaceRestored.success);
    assert(surfaceRestored.acquireAllowed);
    assert(surfaceRestored.presentAllowed);
    assert(surfaceRestored.swapchainRebuildRequired);

    auto restoredFrame = swapchain->acquireNextFrame();
    assert(restoredFrame.success);
    assert(restoredFrame.frameIndex == 0u);

    auto invalidResize = swapchain->resize({0, 480});
    assert(!invalidResize.success);
    assert(invalidResize.diagnostics.find("extent") != std::pmr::string::npos);
    assert(invalidResize.extent.width == 1280);
    assert(invalidResize.extent.height == 720);

    auto imageAfterInvalidResize = swapchain->acquiredImage(restoredFrame);
    assert(imageAfterInvalidResize.success);
    assert(imageAfterInvalidResize.ref.extent.width == 1280);
    assert(imageAfterInvalidResize.ref.extent.height == 720);

    auto resize = swapchain->resize({640, 480});
    assert(resize.success);
    assert(resize.swapchainRebuildRequired);
    assert(resize.releaseSurfaceResources);
    assert(resize.acquireAllowed);
    assert(resize.presentAllowed);

    auto resizedFrame = swapchain->acquireNextFrame();
    assert(resizedFrame.success);
    assert(resizedFrame.frameIndex == 0u);
    return 0;
}
