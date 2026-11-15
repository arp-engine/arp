#include "core/memory/cpu_allocator.h"
#include "core/diagnostics/diagnostic_builder.h"
#include "rhi/conformance/matrix.h"
#include "rhi/semantics/conformance_evidence_admission.h"

#include <cassert>
#include <string>

namespace {
namespace rhi = arp::rhi;

struct RenderSystemRhiProductionMigrationInput {
    rhi::RhiConformanceMatrixReport conformance;
    bool rendererFramePlanBuilt = false;
    std::uint32_t rendererRhiPassCount = 0;
    bool rendererSceneMovedToRhi = false;
    bool rendererGuiMovedToRhi = false;
    bool rendererPostprocessMovedToRhi = false;
    bool rendererComputeMovedToRhi = false;
    bool rendererTransferMovedToRhi = false;
    bool rendererBackendSpecificBranchingRequired = false;
    bool rendererNativeHandleExposedToUpperLayer = false;
    bool guiRecordedThroughRhiCommandEncoder = false;
    bool guiUsedRemovedModuleCompatibility = false;
    bool guiNativeHandleExposedToUpperLayer = false;
    bool renderGraphRecordedThroughRhiCommandEncoder = false;
    bool renderGraphBackendConsumableBarrierPlan = false;
    bool renderGraphNativeHandleExposedToUpperLayer = false;
    bool removedModuleCompatibilityRouteSelected = false;
    bool removedModuleRouteInvokedForProductionFrame = false;
};

struct RenderSystemRhiProductionMigrationReport {
    bool success = false;
    std::pmr::string diagnostics;
    bool backendParityEvidenceAccepted = false;
    bool visualRegressionEvidenceAccepted = false;
    bool rendererProductionPathUsesRhiDrawPlans = false;
    bool guiProductionPathUsesRhiCommandEncoder = false;
    bool renderGraphProductionPathUsesRhiCommandEncoder = false;
    bool removedModuleRouteRejected = false;
    bool removedModuleRouteUsedForProductionFrame = false;
    bool nativeHandleExposedToUpperLayer = false;
    std::uint32_t migratedProductionPathCount = 0;
};

namespace {

bool rendererCoversRequiredWork(const RenderSystemRhiProductionMigrationInput& input)
{
    return input.rendererFramePlanBuilt && input.rendererRhiPassCount >= 5u
        && input.rendererSceneMovedToRhi && input.rendererGuiMovedToRhi
        && input.rendererPostprocessMovedToRhi && input.rendererComputeMovedToRhi
        && input.rendererTransferMovedToRhi && !input.rendererBackendSpecificBranchingRequired
        && !input.rendererNativeHandleExposedToUpperLayer;
}

bool guiUsesRhi(const RenderSystemRhiProductionMigrationInput& input)
{
    return input.guiRecordedThroughRhiCommandEncoder && !input.guiUsedRemovedModuleCompatibility
        && !input.guiNativeHandleExposedToUpperLayer;
}

bool renderGraphUsesRhi(const RenderSystemRhiProductionMigrationInput& input)
{
    return input.renderGraphRecordedThroughRhiCommandEncoder
        && input.renderGraphBackendConsumableBarrierPlan
        && !input.renderGraphNativeHandleExposedToUpperLayer;
}

} // namespace

RenderSystemRhiProductionMigrationReport evaluateRenderSystemRhiProductionMigration(
    const RenderSystemRhiProductionMigrationInput& input)
{
    RenderSystemRhiProductionMigrationReport report;
    // The legacy aggregate is publicly constructible and has no authenticated
    // workload/capture evidence. Even forged success/parity/hash flags cannot
    // grant production readiness. Structural intent remains diagnostic only.
    report.diagnostics = rhi::semantics::ConformanceEvidenceAdmission::aggregateDiagnostic();
    report.rendererProductionPathUsesRhiDrawPlans = rendererCoversRequiredWork(input);
    report.guiProductionPathUsesRhiCommandEncoder = guiUsesRhi(input);
    report.renderGraphProductionPathUsesRhiCommandEncoder = renderGraphUsesRhi(input);
    report.removedModuleRouteRejected = !input.removedModuleCompatibilityRouteSelected
        && !input.removedModuleRouteInvokedForProductionFrame;
    report.removedModuleRouteUsedForProductionFrame = input.removedModuleCompatibilityRouteSelected
        || input.removedModuleRouteInvokedForProductionFrame;
    report.nativeHandleExposedToUpperLayer = input.conformance.nativeHandleExposedToUpperLayer
        || input.rendererNativeHandleExposedToUpperLayer || input.guiNativeHandleExposedToUpperLayer
        || input.renderGraphNativeHandleExposedToUpperLayer;

    if (report.rendererProductionPathUsesRhiDrawPlans) {
        ++report.migratedProductionPathCount;
    }
    if (report.guiProductionPathUsesRhiCommandEncoder) {
        ++report.migratedProductionPathCount;
    }
    if (report.renderGraphProductionPathUsesRhiCommandEncoder) {
        ++report.migratedProductionPathCount;
    }

    if (!report.backendParityEvidenceAccepted) {
        arp::core::appendDiagnostic(
            report.diagnostics, "RHI production migration requires backend parity evidence");
    }
    if (!report.visualRegressionEvidenceAccepted) {
        arp::core::appendDiagnostic(
            report.diagnostics, "RHI production migration requires visual regression evidence");
    }
    if (!report.rendererProductionPathUsesRhiDrawPlans) {
        arp::core::appendDiagnostic(
            report.diagnostics, "renderer production path requires RHI draw/frame plans");
    }
    if (!report.guiProductionPathUsesRhiCommandEncoder) {
        arp::core::appendDiagnostic(
            report.diagnostics, "GUI production path requires RHI command encoder recording");
    }
    if (!report.renderGraphProductionPathUsesRhiCommandEncoder) {
        arp::core::appendDiagnostic(report.diagnostics,
            "RenderGraph production path requires RHI command encoder recording");
    }
    if (input.removedModuleCompatibilityRouteSelected) {
        arp::core::appendDiagnostic(report.diagnostics,
            "removed module route must not be selected for the migrated production frame");
    }
    if (input.removedModuleRouteInvokedForProductionFrame) {
        arp::core::appendDiagnostic(report.diagnostics,
            "removed module route must not be invoked for the migrated production frame");
    }
    if (report.nativeHandleExposedToUpperLayer) {
        arp::core::appendDiagnostic(
            report.diagnostics, "RHI production migration rejected native handle exposure");
    }

    report.success = report.backendParityEvidenceAccepted && report.visualRegressionEvidenceAccepted
        && report.rendererProductionPathUsesRhiDrawPlans
        && report.guiProductionPathUsesRhiCommandEncoder
        && report.renderGraphProductionPathUsesRhiCommandEncoder
        && report.removedModuleRouteRejected && !report.nativeHandleExposedToUpperLayer
        && report.migratedProductionPathCount == 3u;
    return report;
}

} // namespace

namespace {

arp::rhi::BackendConformanceDesc makeBackendDesc(arp::rhi::Backend backend)
{
    arp::rhi::BackendConformanceDesc desc;
    desc.backend = backend;
    desc.backendAvailable = true;
    desc.hardwareValidationObserved = true;
    desc.graphics = true;
    desc.compute = true;
    desc.sampledTextures = true;
    desc.uniformBuffers = true;
    desc.storageBuffers = true;
    desc.storageTextures = true;
    desc.mrtColorAttachmentCount = 4;
    desc.postprocessPingPong = true;
    desc.transientAliasing = true;
    desc.resize = true;
    desc.swapchainRecreate = true;
    desc.deterministicVisualHash = true;
    return desc;
}

arp::rhi::RhiConformanceMatrixReport makeClaimedConformance()
{
    arp::rhi::RhiConformanceMatrixDesc desc;
    desc.backends.push_back(makeBackendDesc(arp::rhi::Backend::Null));
    desc.backends.push_back(makeBackendDesc(arp::rhi::Backend::Vulkan));
    desc.backends.push_back(makeBackendDesc(arp::rhi::Backend::Metal));
    desc.backends.push_back(makeBackendDesc(arp::rhi::Backend::WebGPU));
    desc.backends.push_back(makeBackendDesc(arp::rhi::Backend::WebGL));
    return arp::rhi::evaluateRhiConformanceMatrix(desc);
}

RenderSystemRhiProductionMigrationInput makeClaimedReadyInput()
{
    RenderSystemRhiProductionMigrationInput input;
    input.conformance = makeClaimedConformance();
    input.rendererFramePlanBuilt = true;
    input.rendererRhiPassCount = 5;
    input.rendererSceneMovedToRhi = true;
    input.rendererGuiMovedToRhi = true;
    input.rendererPostprocessMovedToRhi = true;
    input.rendererComputeMovedToRhi = true;
    input.rendererTransferMovedToRhi = true;
    input.rendererBackendSpecificBranchingRequired = false;
    input.rendererNativeHandleExposedToUpperLayer = false;
    input.guiRecordedThroughRhiCommandEncoder = true;
    input.guiUsedRemovedModuleCompatibility = false;
    input.guiNativeHandleExposedToUpperLayer = false;
    input.renderGraphRecordedThroughRhiCommandEncoder = true;
    input.renderGraphBackendConsumableBarrierPlan = true;
    input.renderGraphNativeHandleExposedToUpperLayer = false;
    input.removedModuleCompatibilityRouteSelected = false;
    input.removedModuleRouteInvokedForProductionFrame = false;
    return input;
}

} // namespace

int main()
{

    const auto ready = evaluateRenderSystemRhiProductionMigration(makeClaimedReadyInput());
    assert(!ready.success);
    assert(!ready.backendParityEvidenceAccepted);
    assert(!ready.visualRegressionEvidenceAccepted);
    assert(ready.rendererProductionPathUsesRhiDrawPlans);
    assert(ready.guiProductionPathUsesRhiCommandEncoder);
    assert(ready.renderGraphProductionPathUsesRhiCommandEncoder);
    assert(ready.removedModuleRouteRejected);
    assert(!ready.removedModuleRouteUsedForProductionFrame);
    assert(!ready.nativeHandleExposedToUpperLayer);
    assert(ready.migratedProductionPathCount == 3u);

    auto forgedInput = makeClaimedReadyInput();
    forgedInput.conformance.success = true;
    forgedInput.conformance.backendParityValidated = true;
    forgedInput.conformance.deterministicVisualHashValidated = true;
    forgedInput.conformance.backendReadyCount = 5u;
    const auto forged = evaluateRenderSystemRhiProductionMigration(forgedInput);
    assert(!forged.success && !forged.backendParityEvidenceAccepted
        && !forged.visualRegressionEvidenceAccepted);
    assert(forged.diagnostics.find("RHI-CONFORMANCE-AGGREGATE-EVIDENCE-UNAUTHENTICATED")
        != std::pmr::string::npos);

    auto missingParityInput = makeClaimedReadyInput();
    missingParityInput.conformance.backendParityValidated = false;
    const auto missingParity = evaluateRenderSystemRhiProductionMigration(missingParityInput);
    assert(!missingParity.success);
    assert(!missingParity.backendParityEvidenceAccepted);
    assert(missingParity.diagnostics.find("backend parity") != std::pmr::string::npos);

    auto missingGuiInput = makeClaimedReadyInput();
    missingGuiInput.guiRecordedThroughRhiCommandEncoder = false;
    const auto missingGui = evaluateRenderSystemRhiProductionMigration(missingGuiInput);
    assert(!missingGui.success);
    assert(!missingGui.guiProductionPathUsesRhiCommandEncoder);
    assert(missingGui.diagnostics.find("GUI") != std::pmr::string::npos);

    auto removedRouteInput = makeClaimedReadyInput();
    removedRouteInput.removedModuleRouteInvokedForProductionFrame = true;
    const auto removedRoute = evaluateRenderSystemRhiProductionMigration(removedRouteInput);
    assert(!removedRoute.success);
    assert(removedRoute.removedModuleRouteUsedForProductionFrame);
    assert(removedRoute.diagnostics.find("removed module route") != std::pmr::string::npos);

    auto nativeLeakInput = makeClaimedReadyInput();
    nativeLeakInput.rendererNativeHandleExposedToUpperLayer = true;
    const auto nativeLeak = evaluateRenderSystemRhiProductionMigration(nativeLeakInput);
    assert(!nativeLeak.success);
    assert(nativeLeak.nativeHandleExposedToUpperLayer);
    assert(nativeLeak.diagnostics.find("native handle") != std::pmr::string::npos);

    return 0;
}
