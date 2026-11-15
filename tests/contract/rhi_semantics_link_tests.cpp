#include "rhi/frontend/model/bindless_types.h"
#include "rhi/frontend/model/transfer_policy.h"
#include "rhi/semantics/attachment_content.h"
#include "rhi/semantics/bindless_completed_image_lowering.h"
#include "rhi/semantics/bindless_fragment_store_lowering.h"
#include "rhi/semantics/bindless_mixed_entry_flow.h"
#include "rhi/semantics/bindless_scene_raster.h"
#include "rhi/semantics/bindless_storage_image_lowering.h"
#include "rhi/semantics/compute_dispatch_recording.h"
#include "rhi/semantics/metal_vertex_stream_lowering.h"
#include "rhi/semantics/native_command_lowering.h"
#include "rhi/semantics/native_pipeline_state_lowering.h"
#include "rhi/semantics/opaque_depth_graphics.h"
#include "rhi/semantics/original_query_source_lowering.h"
#include "rhi/semantics/viewport_scissor_validation.h"
#include "rhi/semantics/vulkan_swapchain_policy.h"
#include "rhi/semantics/webgl_canvas_lease.h"
#include "rhi/semantics/webgl_descriptor_creation.h"
#include "rhi/semantics/webgl_pipeline_creation.h"
#include "rhi/semantics/webgl_resource_creation.h"

#include <array>
#include <cassert>

int main()
{
    using namespace arp::rhi;
    const semantics::UploadStagingReadiness earlier{
        semantics::UploadStagingReadinessStatus::Available, 7u, nullptr};
    const semantics::UploadStagingReadiness retired{
        semantics::UploadStagingReadinessStatus::Available, 8u, nullptr};
    assert(retired.advancedSince(earlier));
    assert(!earlier.advancedSince(retired));
    assert(!semantics::uploadStagingReadinessUnavailable().advancedSince(earlier));
    assert(semantics::classifyUploadStagingFailure(
        arp::core::kFrameRetiredPageSliceDiagnosticSliceCount)
            .retryAfterCompletion());
    assert(!semantics::AttachmentContentContract::afterStore(LoadOp::Load, StoreOp::Store, false));
    assert(semantics::AttachmentContentContract::afterStore(LoadOp::Clear, StoreOp::Store, false));
    assert(
        !semantics::AttachmentContentContract::afterStore(LoadOp::Clear, StoreOp::DontCare, true));
    arp::core::pmr::Vector<VertexBufferLayoutDesc> streams{&arp::core::defaultCpuMemoryResource()};
    streams.push_back({0u, 16u});
    const auto mapping = semantics::lowerMetalVertexStreams(streams, 1u);
    assert(mapping.success && mapping.slots[0] == 1u);
    assert(!semantics::lowerMetalVertexStreams(streams, 0x7fffffffu).success);
    OpaqueDepthAttachmentInput depth;
    assert(semantics::OpaqueDepthGraphicsContract::validateAttachments(depth, true));
    depth.contractVersion = OpaqueDepthAttachmentInput::currentVersion;
    assert(!semantics::OpaqueDepthGraphicsContract::validateAttachments(depth, false));
    depth.pipelineFormat = TextureFormat::D32Float;
    depth.hasDepthStencilAttachment = true;
    depth.attachmentFormat = TextureFormat::D32Float;
    depth.depthLoadOp = LoadOp::Clear;
    depth.stencilLoadOp = LoadOp::DontCare;
    depth.stencilStoreOp = StoreOp::DontCare;
    depth.pipelineDepth.depthTestEnabled = depth.pipelineDepth.depthWriteEnabled = true;
    depth.pipelineDepth.depthCompare = CompareOp::Less;
    assert(semantics::OpaqueDepthGraphicsContract::validateAttachments(depth, false));
    assert(!semantics::OpaqueDepthGraphicsContract::validateAttachments(depth, true));
    depth.depthReadOnly = true;
    assert(semantics::OpaqueDepthGraphicsContract::validateAttachments(depth, true));
    const BindlessFaultReport clean{7u, BindlessFaultValidationStatus::Clean, 0u};
    const BindlessFaultReport pending{7u, BindlessFaultValidationStatus::Pending, 0u};
    assert(clean.validate().success);
    assert(!pending.validate().success);
    assert(!mergeBindlessFaultReports(clean, pending).validate().success);
    assert(!mergeBindlessFaultReports(clean, {8u, BindlessFaultValidationStatus::Clean, 0u})
            .validate()
            .success);
    BindlessRequirements requirements;
    const auto rejectedPlan = planBindless({}, requirements, {});
    assert(!rejectedPlan.success && !rejectedPlan.executable && rejectedPlan.diagnosticId);
    assert(!bindlessPlansMatch(rejectedPlan, rejectedPlan));
    for (const auto backend : std::array{
             Backend::Null, Backend::Vulkan, Backend::Metal, Backend::WebGPU, Backend::WebGL}) {
        const auto facts = semantics::nativeBackendCapabilityContract(backend);
        GraphicsPipelineStateInput raster;
        assert(semantics::BindlessSceneRasterContract::inspect(backend, raster));
        raster.contractVersion = GraphicsPipelineStateInput::currentVersion;
        raster.effectiveColorTargetCount = 1u;
        raster.effectiveFirstColorTarget.format = TextureFormat::Rgba8Unorm;
        assert((semantics::BindlessSceneRasterContract::inspect(backend, raster) == nullptr)
            == (backend != Backend::WebGL && backend != Backend::WebGPU));
        raster.contractVersion = 2u;
        assert(semantics::BindlessSceneRasterContract::inspect(backend, raster));
        // Invalid L2 intent must fail independently of any runtime/backend target.
        const auto compute = semantics::lowerComputePipelineState(facts, {});
        assert(!compute.success && !compute.diagnostics.empty());
        assert(compute.diagnostics == "RHI-PIPELINE-LOWERING-INPUT-VERSION");
        assert(
            compute.backend == backend && compute.fallbackMode == FallbackMode::DiagnosticFailure);
        RenderPipelineLoweringInput graphics;
        const auto render = semantics::lowerRenderPipelineState(facts, graphics);
        assert(!render.success && !render.diagnostics.empty());
        assert(render.backend == backend && render.fallbackMode == FallbackMode::DiagnosticFailure);
        const auto plan = semantics::buildPushConstantLoweringPlan(backend, facts);
        DeviceCapabilities snapshot;
        semantics::applyPushConstantLoweringPlan(snapshot, plan);
        assert(snapshot.pushConstantLoweringHasExecutablePayload == plan.hasExecutablePayload);
        assert(snapshot.pushConstantLoweringOutcome == plan.outcome);
        assert(!render.nativeHandleExposedToUpperLayer && !compute.nativeHandleExposedToUpperLayer);
        graphics.contractVersion = PipelineLoweringValidation::currentVersion;
        assert(!semantics::lowerRenderPipelineState(facts, graphics).success);
        ComputePipelineLoweringInput unvalidated;
        unvalidated.contractVersion = PipelineLoweringValidation::currentVersion;
        assert(!semantics::lowerComputePipelineState(facts, unvalidated).success);
        // Decision-only fixtures: success here grants no runtime/native payload.
        unvalidated.validated = true;
        unvalidated.pipelineCacheKey = 41u;
        const auto computeDecision = semantics::lowerComputePipelineState(facts, unvalidated);
        assert(computeDecision.success == (backend != Backend::WebGL));
        assert(computeDecision.pipelineCacheKey == unvalidated.pipelineCacheKey);
        graphics.validated = true;
        graphics.pipelineCacheKey = 43u;
        graphics.sampleCount = 1u;
        graphics.sampleMask = UINT64_MAX;
        graphics.colorTargetCount = 1u;
        graphics.vertexInput = true;
        graphics.dynamicViewportScissor = true;
        const auto graphicsDecision = semantics::lowerRenderPipelineState(facts, graphics);
        assert(graphicsDecision.success == (backend != Backend::WebGL));
        assert(graphicsDecision.pipelineCacheKey == graphics.pipelineCacheKey);
        if (graphicsDecision.success) {
            assert(graphicsDecision.vertexInputStateLowered);
            assert(semantics::hasNativePipelineStateSemantic(graphicsDecision,
                semantics::NativePipelineStateSemantic::L2DynamicViewportScissorOptIn));
        }
    }
    using Query = semantics::OriginalQuerySourceLowering;
    constexpr semantics::WebGpuTimestampCommandPointFacts completeTimestamp{
        true, true, true, true, true, true, true, true, true};
    for (const auto backend : std::array{
             Backend::Null, Backend::Vulkan, Backend::Metal, Backend::WebGPU, Backend::WebGL}) {
        const auto missing = Query::decide(backend, 1u, true, {});
        assert(missing.diagnosticId && !missing.validator);
        const auto query = Query::decide(
            backend, 1u, true, {true, nullptr, QueryType::Timestamp}, completeTimestamp);
        assert(query.capabilityMode == CapabilityMode::DiagnosticFailure);
        assert(query.validator == (backend == Backend::Null));
        assert(query.diagnosticId);
        const auto invalid = Query::decide(backend,
            1u,
            true,
            {true, "RHI-QUERY-COMMAND-INDEX", QueryType::Timestamp},
            completeTimestamp);
        assert(std::string_view(invalid.diagnosticId) == "RHI-QUERY-COMMAND-INDEX");
    }
    const auto statistics = Query::decide(Backend::WebGPU,
        1u,
        true,
        {true, nullptr, QueryType::PipelineStatistics},
        completeTimestamp);
    assert(statistics.capabilityMode == CapabilityMode::Degraded);
    assert(std::string_view(statistics.diagnosticId)
        == "RHI-WEBGPU-ORIGINAL-QUERY-STATISTICS-UNSUPPORTED");
    const auto pendingApi =
        Query::decide(Backend::WebGPU, 1u, true, {true, nullptr, QueryType::Timestamp}, {});
    assert(pendingApi.capabilityMode == CapabilityMode::Degraded);

    SwapchainPolicyInput canvas;
    semantics::WebGlContextAttributes attributes;
    attributes.alpha = attributes.depth = attributes.stencil = attributes.antialias = false;
    attributes.premultipliedAlpha = attributes.preserveDrawingBuffer = false;
    assert(semantics::WebGlCanvasLeaseContract::validate(
        Backend::WebGL, canvas, {16u, 16u}, "#contract", attributes));
    canvas.contractVersion = SwapchainPolicyInput::currentVersion;
    canvas.surfaceName = "#contract";
    canvas.extent = {16u, 16u};
    canvas.format = TextureFormat::Rgba8Unorm;
    assert(!semantics::WebGlCanvasLeaseContract::validate(
        Backend::WebGL, canvas, canvas.extent, canvas.surfaceName, attributes));
    canvas.platformSurfacePresent = true;
    assert(semantics::WebGlCanvasLeaseContract::validate(
        Backend::WebGL, canvas, canvas.extent, canvas.surfaceName, attributes));
    assert(!acquireStatusRequiresSwapchainRebuild(AcquireStatus::NotReady));
    assert(acquireStatusRequiresSwapchainRebuild(AcquireStatus::SurfaceLost));
    assert(semantics::vulkan::lowerVulkanSwapchainAcquireStatus(
        semantics::vulkan::VulkanSwapchainNativeFrameStatus::SurfaceLost)
            .surfaceLost);

    assert(!semantics::validateViewportCommand({}).success);
    assert(!semantics::validateScissorCommand({}).success);
}
