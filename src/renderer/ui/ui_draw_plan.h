#pragma once
#include "core/memory/cpu_allocator.h"
#include "renderer/ui/ui_draw_commands.h"
#include "rhi/gpu_common.h"
#include "rhi/semantics/semantic_report_backend_admission.h"

namespace arp::renderer::ui {

struct UiDrawStyleColor {
    arp::core::pmr::String styleId{&arp::core::defaultCpuMemoryResource()};
    float color[4]{0.28f, 0.28f, 0.28f, 0.88f};
};

struct UiDrawStyleFont {
    arp::core::pmr::String styleId{&arp::core::defaultCpuMemoryResource()};
    arp::core::pmr::String fontToken{&arp::core::defaultCpuMemoryResource()};
};

struct UiDrawPlanLoweringDesc {
    rhi::Extent2D extent;
    float atlasWidth = 0.0f;
    float atlasHeight = 0.0f;
    arp::core::pmr::Vector<UiDrawStyleColor> styleColors{&arp::core::defaultCpuMemoryResource()};
    arp::core::pmr::Vector<UiDrawStyleFont> styleFonts{&arp::core::defaultCpuMemoryResource()};
};

class UiDrawPlanLowerResult final {
public:
    static UiDrawPlanLowerResult success(arp::core::pmr::Vector<UiDrawCommand> commands)
    {
        UiDrawPlanLowerResult result;
        result.commands_ = std::move(commands);
        return result;
    }

    static UiDrawPlanLowerResult failure(arp::core::pmr::String diagnostics)
    {
        UiDrawPlanLowerResult result;
        result.diagnostics_ = std::move(diagnostics);
        result.ok_ = false;
        return result;
    }

    bool ok() const { return ok_; }

    const arp::core::pmr::String& diagnostics() const { return diagnostics_; }

    const arp::core::pmr::Vector<UiDrawCommand>& commands() const { return commands_; }

    bool exposesNativeBackendHandles() const { return false; }

private:
    bool ok_ = true;
    arp::core::pmr::String diagnostics_{&arp::core::defaultCpuMemoryResource()};
    arp::core::pmr::Vector<UiDrawCommand> commands_{&arp::core::defaultCpuMemoryResource()};
};

enum class UiAtlasPagePolicy {
    SingleTexture,
    TextureArray,
    MultiPage,
};

enum class UiAtlasPageLoweringMode {
    Unspecified,
    SingleTexture2D,
    Texture2DArrayLayer,
    DescriptorPaged2D,
};

struct UiRhiSemanticContract {
    arp::core::pmr::String pipelineLayoutName{
        "UiPipelineLayout", &arp::core::defaultCpuMemoryResource()};
    arp::core::pmr::String frameDescriptorLayoutName{
        "UiFrameSet", &arp::core::defaultCpuMemoryResource()};
    arp::core::pmr::String atlasDescriptorLayoutName{
        "UiAtlasSet", &arp::core::defaultCpuMemoryResource()};
    bool explicitResourceStates = true;
    bool backendOwnedUploadStaging = true;
    bool alphaBlendEnabled = true;
    bool depthEnabled = false;
    bool cullEnabled = false;
    bool loadOpPreservesColor = true;
    bool storeOpStoresColor = true;
    bool boundedDrawAllocation = true;
    bool explicitAtlasPageIndex = true;
    bool backendOwnedReadback = true;
    bool exposesNativeBackendHandles = false;
    UiAtlasPagePolicy pagePolicy = UiAtlasPagePolicy::SingleTexture;
    UiAtlasPageLoweringMode loweringMode = UiAtlasPageLoweringMode::SingleTexture2D;
    arp::core::pmr::String atlasPagePolicy{"singleTexture", &arp::core::defaultCpuMemoryResource()};
};

struct UiRhiBackendReport {
    rhi::Backend backend = rhi::Backend::Null;
    bool supported = false;
    arp::core::pmr::String diagnostics{&arp::core::defaultCpuMemoryResource()};
    bool exposesNativeBackendHandles = false;
    UiAtlasPagePolicy pagePolicy = UiAtlasPagePolicy::SingleTexture;
    UiAtlasPageLoweringMode loweringMode = UiAtlasPageLoweringMode::SingleTexture2D;
    bool textureArraySupported = false;
    bool multiPageBatchingSupported = false;
    bool dynamicUploadSupported = false;
    bool backendOwnedUploadStaging = true;
    bool backendOwnedReadback = true;
};

struct UiRhiBackendContractResult {
    UiRhiSemanticContract semantic;
    arp::core::pmr::Vector<UiRhiBackendReport> backendReports{
        &arp::core::defaultCpuMemoryResource()};
};

class UiRhiBackendContract final {
public:
    static constexpr std::uint32_t contractVersion = 2u;

    UiRhiBackendContractResult evaluate() const
    {
        return evaluate(UiAtlasPagePolicy::SingleTexture);
    }

    UiRhiBackendContractResult evaluate(UiAtlasPagePolicy policy) const
    {
        UiRhiBackendContractResult result;
        result.semantic.pagePolicy = policy;
        result.semantic.loweringMode = loweringModeFor(policy);
        result.semantic.atlasPagePolicy =
            arp::core::pmr::String(policyName(policy), &arp::core::defaultCpuMemoryResource());
        result.backendReports.reserve(
            rhi::semantics::SemanticReportBackendAdmission::backends.size());
        for (const auto backend : rhi::semantics::SemanticReportBackendAdmission::backends) {
            const auto admission =
                rhi::semantics::SemanticReportBackendAdmission::evaluate(backend);
            if (result.semantic.loweringMode == UiAtlasPageLoweringMode::Unspecified) {
                UiRhiBackendReport report;
                report.backend = backend;
                report.pagePolicy = policy;
                report.loweringMode = UiAtlasPageLoweringMode::Unspecified;
                report.diagnostics = "RHI-UI-SEMANTIC-REPORT-POLICY-UNKNOWN";
                result.backendReports.push_back(std::move(report));
            } else if (admission.validatorOnly) {
                result.backendReports.push_back(makeNullReport(policy));
            } else {
                result.backendReports.push_back(
                    makeDiagnosticReport(backend, policy, admission.label));
            }
        }
        return result;
    }

private:
    static const char* policyName(UiAtlasPagePolicy policy)
    {
        switch (policy) {
        case UiAtlasPagePolicy::TextureArray:
            return "textureArray";
        case UiAtlasPagePolicy::MultiPage:
            return "multiPage";
        case UiAtlasPagePolicy::SingleTexture:
            return "singleTexture";
        }
        return "unknown";
    }

    static UiAtlasPageLoweringMode loweringModeFor(UiAtlasPagePolicy policy)
    {
        switch (policy) {
        case UiAtlasPagePolicy::TextureArray:
            return UiAtlasPageLoweringMode::Texture2DArrayLayer;
        case UiAtlasPagePolicy::MultiPage:
            return UiAtlasPageLoweringMode::DescriptorPaged2D;
        case UiAtlasPagePolicy::SingleTexture:
            return UiAtlasPageLoweringMode::SingleTexture2D;
        }
        return UiAtlasPageLoweringMode::Unspecified;
    }

    static UiRhiBackendReport makeNullReport(UiAtlasPagePolicy policy)
    {
        return {
            rhi::Backend::Null,
            true,
            {},
            false,
            policy,
            loweringModeFor(policy),
            policy == UiAtlasPagePolicy::TextureArray,
            policy == UiAtlasPagePolicy::MultiPage,
            true,
            true,
            true,
        };
    }

    static UiRhiBackendReport makeDiagnosticReport(
        rhi::Backend backend, UiAtlasPagePolicy policy, const char* backendName)
    {
        arp::core::pmr::String diagnostics{backendName, &arp::core::defaultCpuMemoryResource()};
        const auto admission = rhi::semantics::SemanticReportBackendAdmission::evaluate(backend);
        if (!admission.inspectStructuralContract) {
            diagnostics = admission.diagnostic;
            diagnostics += ": ";
            diagnostics += backendName;
        }
        diagnostics += " UI RHI atlas page lowering for ";
        diagnostics += policyName(policy);
        diagnostics +=
            " is a deterministic diagnostic until backend validation proves UiPipelineLayout, UiFrameSet, UiAtlasSet, atlas page binding, alpha blend, explicit resource states, backend-owned staging, backend-owned readback, and dynamic upload scheduling.";
        if (policy == UiAtlasPagePolicy::TextureArray) {
            diagnostics +=
                " The texture array layer path requires explicit texture array capability and descriptor lowering.";
        } else if (policy == UiAtlasPagePolicy::MultiPage) {
            diagnostics +=
                " The multi-page path requires explicit multi-page batching or deterministic pass splitting capability.";
        } else {
            diagnostics +=
                " The single texture path requires explicit sampled Texture2D binding validation.";
        }
        return {
            backend,
            false,
            std::move(diagnostics),
            false,
            policy,
            loweringModeFor(policy),
            false,
            false,
            false,
            true,
            true,
        };
    }
};

} // namespace arp::renderer::ui
