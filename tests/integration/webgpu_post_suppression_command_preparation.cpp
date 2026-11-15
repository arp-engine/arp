// Explicit browser-contract build only. This is the original implementation;
// its negative probe cannot deliver callbacks, publish bytes or issue proof.
#if !defined(ARP_RHI_WEBGPU_POST_SUPPRESSION_CONTRACT_PROBES)
#error "Instrumented command preparation must never be a default build input"
#endif
#include "../../src/rhi/backends/webgpu/webgpu_native_command_preparation.cpp"
#include "../fixtures/webgpu_post_suppression_failure_probe_fixture.h"

namespace arp::test {
template <class State>
const char* WebGpuPostSuppressionFailureProbeFixture::armState(
    const std::shared_ptr<State>& state, Failure failure) noexcept
{
    using Phase = core::runtime::ExternalCallbackGate::Phase;
    if (!state || failure == Failure::None || state->postSuppressionProbe.failure != Failure::None)
        return "RHI-TEST-POST-SUPPRESSION-CHOICE";
    const auto* graph = state->pool.get(state->ticket);
    if (!graph || state->pool.pending() != 1u || !state->maySubmit || !state->recording
        || state->terminalDiagnostic || state->submissionCompleted
        || state->slots[State::lossIndex]->gate.phase() != Phase::Armed
        || state->foreignCallbacksDrainedExceptLoss()
        || state->postSuppressionProbe.suppressionAttempts)
        return "RHI-TEST-POST-SUPPRESSION-NATIVE-PENDING";
    if (!state->slots[State::lossIndex]->owner)
        return "RHI-TEST-POST-SUPPRESSION-LOSS-REGISTRATION";
    if constexpr (State::typed) {
        if (!state->observerTicket || !state->observedLoss)
            return "RHI-TEST-POST-SUPPRESSION-LOSS-REGISTRATION";
    } else if (!state->slots[State::lossIndex]->nativeState)
        return "RHI-TEST-POST-SUPPRESSION-LOSS-REGISTRATION";
    const auto& root =
        graph->command->originalAdmission()->originalReservation()->originalSeal()->originalRoot();
    if (!root || root->status() != rhi::OriginalCommandStateTransaction::Status::Pending
        || root->journalEmpty())
        return "RHI-TEST-POST-SUPPRESSION-ORIGINAL-ROOT";
    if (failure == Failure::Commit) {
        if constexpr (!State::typed)
            return "RHI-TEST-POST-SUPPRESSION-COMMIT-PROFILE";
        else if (state->results || state->recordedGeneralSubmissionVersion != 2u
            || !root->hasOriginalFiniteGeneralShaderResourceProfile())
            return "RHI-TEST-POST-SUPPRESSION-COMMIT-PROFILE";
    } else if (failure != Failure::Publication || !state->results || !state->publication
        || state->recordedGeneralOutputVersion != 2u)
        return "RHI-TEST-POST-SUPPRESSION-PUBLICATION-PROFILE";
    state->postSuppressionProbe.failure = failure;
    return nullptr;
}

template <class State>
WebGpuPostSuppressionFailureProbeFixture::Facts
WebGpuPostSuppressionFailureProbeFixture::inspectState(const std::shared_ptr<State>& state) noexcept
{
    if (!state)
        return {};
    auto facts = state->postSuppressionProbe;
    const auto& loss = *state->slots[State::lossIndex];
    using Phase = core::runtime::ExternalCallbackGate::Phase;
    facts.nativeQueueReceipt = state->queueNativeReceiptReceived;
    facts.foreignCallbacksDrained = state->foreignCallbacksDrainedExceptLoss();
    facts.lossDetached = loss.gate.phase() == Phase::Detached;
    facts.physicalLossDelivered = loss.gate.phase() == Phase::Delivered;
    facts.lossUserdataCleared = !loss.owner;
    if constexpr (State::typed)
        facts.lossUserdataCleared = facts.lossUserdataCleared && !state->observerTicket;
    else
        facts.lossUserdataCleared = facts.lossUserdataCleared && !loss.nativeState;
    facts.originalRecordReleased = !state->pool.pending() && !state->pool.get(state->ticket)
        && !state->pool.retainedInvalidated(state->ticket);
    return facts;
}

const char* WebGpuPostSuppressionFailureProbeFixture::arm(
    const std::shared_ptr<const rhi_webgpu::WebGpuOriginalTypedCallbackCustody>& custody,
    Failure failure) noexcept
{
    return custody && custody->hasQuotaBoundSharedOwner(custody)
        ? armState(custody->state_, failure)
        : "RHI-TEST-POST-SUPPRESSION-OWNER";
}

const char* WebGpuPostSuppressionFailureProbeFixture::arm(
    const std::shared_ptr<const rhi_webgpu::WebGpuCanonicalCallbackCustody>& custody,
    Failure failure) noexcept
{
    return custody && custody->hasQuotaBoundSharedOwner(custody)
        ? armState(custody->state_, failure)
        : "RHI-TEST-POST-SUPPRESSION-OWNER";
}

WebGpuPostSuppressionFailureProbeFixture::Facts WebGpuPostSuppressionFailureProbeFixture::inspect(
    const std::shared_ptr<const rhi_webgpu::WebGpuOriginalTypedCallbackCustody>& custody) noexcept
{
    return custody && custody->hasQuotaBoundSharedOwner(custody) ? inspectState(custody->state_)
                                                                 : Facts{};
}

WebGpuPostSuppressionFailureProbeFixture::Facts WebGpuPostSuppressionFailureProbeFixture::inspect(
    const std::shared_ptr<const rhi_webgpu::WebGpuCanonicalCallbackCustody>& custody) noexcept
{
    return custody && custody->hasQuotaBoundSharedOwner(custody) ? inspectState(custody->state_)
                                                                 : Facts{};
}
} // namespace arp::test
