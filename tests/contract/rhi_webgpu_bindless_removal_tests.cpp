#include "rhi/frontend/bindless/bindless_recording_validation.h"
#include "rhi/semantics/bindless_attachment_clear_lowering.h"
#include "rhi/semantics/bindless_completed_image_lowering.h"
#include "rhi/semantics/bindless_entry_access.h"
#include "rhi/semantics/bindless_fragment_store_lowering.h"
#include "rhi/semantics/bindless_graphics_entry_selection_lowering.h"
#include "rhi/semantics/bindless_graphics_execution_lowering.h"
#include "rhi/semantics/bindless_graphics_member_memory_lowering.h"
#include "rhi/semantics/bindless_mixed_entry_flow.h"
#include "rhi/semantics/bindless_ordinary_buffer_range_lowering.h"
#include "rhi/semantics/bindless_ordinary_color_domain.h"
#include "rhi/semantics/bindless_ordinary_depth_domain.h"
#include "rhi/semantics/bindless_ordinary_depth_pipeline.h"
#include "rhi/semantics/bindless_ordinary_memory_lowering.h"
#include "rhi/semantics/bindless_ordinary_opaque_lowering.h"
#include "rhi/semantics/bindless_original_execution_lowering.h"
#include "rhi/semantics/bindless_original_preparation_lowering.h"
#include "rhi/semantics/bindless_push_consumption_lowering.h"
#include "rhi/semantics/bindless_root_program_lowering.h"
#include "rhi/semantics/bindless_scene_raster.h"
#include "rhi/semantics/bindless_workload_capacity.h"
#include "rhi/semantics/command_lowering.h"
#include "rhi/semantics/geometry_content_lowering.h"
#include "rhi/semantics/transfer_lowering.h"

#include <cassert>
#include <string_view>

namespace {
class WebGpuBindlessRemovalContract final {
    template <class Decision> static void rejected(const Decision& decision)
    {
        const char* diagnostic = nullptr;
        if constexpr (requires { decision.diagnostic; })
            diagnostic = decision.diagnostic;
        else
            diagnostic = decision.diagnosticId;
        assert(diagnostic && std::string_view(diagnostic) == "RHI-WEBGPU-BINDLESS-UNSUPPORTED");
        if constexpr (requires { decision.preparationAvailable; })
            assert(!decision.preparationAvailable);
        if constexpr (requires { decision.validatorOnly; })
            assert(!decision.validatorOnly);
        if constexpr (requires { decision.executionAvailable; })
            assert(!decision.executionAvailable);
        if constexpr (requires { decision.completionAvailable; })
            assert(!decision.completionAvailable);
        if constexpr (requires { decision.declarationAvailable; })
            assert(!decision.declarationAvailable);
        if constexpr (requires { decision.projectionAvailable; })
            assert(!decision.projectionAvailable);
        if constexpr (requires { decision.nativeExecutionAvailable; })
            assert(!decision.nativeExecutionAvailable);
        if constexpr (requires { decision.reservationAvailable; })
            assert(!decision.reservationAvailable);
        if constexpr (requires { decision.available; })
            assert(!decision.available);
        if constexpr (requires { decision.supported; })
            assert(!decision.supported);
        if constexpr (requires { decision.pipelineAvailable; })
            assert(!decision.pipelineAvailable);
        if constexpr (requires { decision.bindingAvailable; })
            assert(!decision.bindingAvailable);
        if constexpr (requires { decision.retentionAvailable; })
            assert(!decision.retentionAvailable);
        if constexpr (requires { decision.sourceAvailable; })
            assert(!decision.sourceAvailable);
        if constexpr (requires { decision.nativeCorrespondenceAvailable; })
            assert(!decision.nativeCorrespondenceAvailable);
        if constexpr (requires { decision.correspondenceAvailable; })
            assert(!decision.correspondenceAvailable);
        if constexpr (requires { decision.nativeClosureAvailable; })
            assert(!decision.nativeClosureAvailable);
        if constexpr (requires { decision.inspectionAvailable; })
            assert(!decision.inspectionAvailable);
        if constexpr (requires { decision.planningAvailable; })
            assert(!decision.planningAvailable);
        if constexpr (requires { decision.interfaceInspectionAvailable; })
            assert(!decision.interfaceInspectionAvailable);
        if constexpr (requires { decision.execution; })
            assert(decision.execution == arp::rhi::BindlessExecution::DiagnosticFailure);
    }

public:
    static void verify()
    {
        using namespace arp::rhi;
        using namespace arp::rhi::semantics;
        for (std::uint32_t version = 0u; version <= 24u; ++version) {
            rejected(OriginalBindlessAttachmentClearLowering::lowering(Backend::WebGPU, version));
            rejected(OriginalBindlessEntryAccessContract::lowering(Backend::WebGPU, version));
            rejected(
                OriginalBindlessGraphicsEntrySelectionLowering::lowering(Backend::WebGPU, version));
            rejected(OriginalBindlessGraphicsExecutionLowering::lowering(Backend::WebGPU, version));
            rejected(
                OriginalBindlessGraphicsMemberMemoryLowering::lowering(Backend::WebGPU, version));
            rejected(OriginalBindlessMixedEntryFlowLowering::lowering(Backend::WebGPU, version));
            rejected(
                OriginalBindlessOrdinaryBufferRangeLowering::lowering(Backend::WebGPU, version));
            rejected(OriginalBindlessOrdinaryColorDomain::lowering(Backend::WebGPU, version));
            rejected(OriginalBindlessOrdinaryDepthDomain::lowering(Backend::WebGPU, version));
            rejected(OriginalBindlessOrdinaryDepthPipelineDeclaration::lowering(
                Backend::WebGPU, version));
            rejected(OriginalBindlessOrdinaryMemoryLowering::lowering(Backend::WebGPU, version));
            rejected(OriginalBindlessOrdinaryOpaqueLowering::lowering(Backend::WebGPU, version));
            rejected(OriginalBindlessExecutionLowering::lowering(Backend::WebGPU, version));
            rejected(OriginalBindlessPreparationLowering::lowering(Backend::WebGPU, version));
            rejected(OriginalBindlessPushConsumptionLowering::lowering(Backend::WebGPU, version));
            rejected(OriginalBindlessRootProgramLowering::lowering(Backend::WebGPU, version));
            rejected(BindlessSceneRasterContract::lowering(Backend::WebGPU, version));
            rejected(BindlessWorkloadCapacityContract::lowering(Backend::WebGPU, version));
            rejected(OriginalBindlessRootNativeClosureLowering::lowering(Backend::WebGPU, version));
            rejected(OriginalBindlessGraphicsPassLowering::lowering(Backend::WebGPU, version));
            rejected(OriginalBindlessRootSourceLowering::lowering(Backend::WebGPU, version));
            rejected(OriginalBindlessDirectResultCopyLowering::lowering(Backend::WebGPU, version));
            rejected(OriginalBindlessRootCallbackColdLowering::lowering(Backend::WebGPU, version));
            rejected(OriginalBindlessRootColdCommandLowering::lowering(Backend::WebGPU, version));
            rejected(
                OriginalBindlessRootCallbackCustodyLowering::lowering(Backend::WebGPU, version));
            rejected(OriginalBindlessRootIssuerLowering::lowering(Backend::WebGPU, version));
            rejected(OriginalBindlessGeometryExecutionLowering::current(Backend::WebGPU, version));
            rejected(OriginalBindlessInitializedShaderLowering::current(Backend::WebGPU, version));
            rejected(OriginalBindlessFragmentStoreLowering::lowering(
                Backend::WebGPU, ShaderStage::Fragment, DescriptorType::StorageBuffer, version));
        }
        rejected(OriginalBindlessBufferSourceLowering::lowering(Backend::WebGPU));
        rejected(CanonicalZeroBaseIndirectConsumerContract::lowering(Backend::WebGPU));
        rejected(CanonicalConsumerImageContentContract::lowering(Backend::WebGPU));
        rejected(CanonicalZeroBaseIndirectConsumerGeometryContract::lowering(Backend::WebGPU));
        rejected(CanonicalExclusiveConsumerImagesContract::lowering(Backend::WebGPU));
        rejected(CanonicalClosedConsumerTargetContract::lowering(Backend::WebGPU));
        assert(OriginalBindlessFragmentStoreLowering::lowering(
                   Backend::Vulkan, ShaderStage::Fragment, DescriptorType::StorageBuffer)
                   .execution
            == BindlessExecution::Native);
        assert(OriginalBindlessFragmentStoreLowering::lowering(
                   Backend::Metal, ShaderStage::Fragment, DescriptorType::StorageBuffer)
                   .execution
            == BindlessExecution::Native);
        assert(OriginalBindlessFragmentStoreLowering::lowering(
                   Backend::Null, ShaderStage::Fragment, DescriptorType::StorageBuffer)
                   .execution
            == BindlessExecution::Validator);
    }
};
} // namespace

int main()
{
    WebGpuBindlessRemovalContract::verify();
}
