#pragma once
#include "rhi/gpu_common.h"
#include "rhi/semantics/webgpu_timestamp_command_point.h"

namespace arp::rhi::semantics {
// OriginalQuerySourceLowering/1: CPU declaration and actual API facts are
// prerequisites; neither can substitute for an original bounded native source.
class OriginalQuerySourceLowering final {
public:
    struct InputFacts {
        bool present = false;
        const char* declarationDiagnostic = nullptr;
        QueryType type = QueryType::Timestamp;
    };

    struct Decision {
        CapabilityMode capabilityMode = CapabilityMode::DiagnosticFailure;
        bool validator = false;
        const char* diagnosticId = nullptr;
    };

    static Decision decide(Backend backend,
        std::uint32_t version,
        bool prototypeOptIn,
        InputFacts input,
        const WebGpuTimestampCommandPointFacts& facts = {}) noexcept
    {
        if (version != 1u)
            return {CapabilityMode::DiagnosticFailure, false, "RHI-QUERY-SOURCE-VERSION"};
        if (!prototypeOptIn)
            return {CapabilityMode::DiagnosticFailure, false, "RHI-QUERY-SOURCE-OPT-IN"};
        if (!input.present)
            return {CapabilityMode::DiagnosticFailure, false, "RHI-QUERY-SOURCE-INPUT"};
        if (const auto* id = input.declarationDiagnostic)
            return {CapabilityMode::DiagnosticFailure, false, id};
        switch (backend) {
        case Backend::Null:
            return {CapabilityMode::DiagnosticFailure, true, "RHI-QUERY-SOURCE-VALIDATOR-ONLY"};
        case Backend::Vulkan:
        case Backend::Metal:
            return {
                CapabilityMode::DiagnosticFailure, false, "RHI-QUERY-SOURCE-NATIVE-UNIMPLEMENTED"};
        case Backend::WebGPU:
            if (input.type == QueryType::PipelineStatistics)
                return {CapabilityMode::Degraded,
                    false,
                    "RHI-WEBGPU-ORIGINAL-QUERY-STATISTICS-UNSUPPORTED"};
            {
                const auto api = WebGpuTimestampCommandPointGate::decide(facts);
                if (!api.apiSupported)
                    return {api.mode, false, api.diagnosticId};
            }
            return {CapabilityMode::DiagnosticFailure,
                false,
                "RHI-WEBGPU-ORIGINAL-QUERY-PAYLOAD-UNIMPLEMENTED"};
        case Backend::WebGL:
            break;
        }
        return {CapabilityMode::DiagnosticFailure, false, "RHI-QUERY-SOURCE-BACKEND-UNKNOWN"};
    }
};
} // namespace arp::rhi::semantics
