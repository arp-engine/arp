#include "rhi/frontend/model/pipeline_creation_requirements.h"
#include "rhi/semantics/pipeline_creation_lowering.h"
#include "rhi/semantics/webgpu_error_scope.h"

#include <cassert>
#include <cstdint>

namespace {
struct Budget {
    std::uint32_t contractVersion = 1u;
    bool prototypeOptIn = true;
    std::uint32_t maxCallbacks = 0u;
    std::uint64_t maxLabelBytes = 1u, maxDiagnosticBytes = 1u, maxCpuOwnerBytes = 1u,
                  maxCpuCallbackBytes = 1u;
};
} // namespace

int main()
{
    using namespace arp;
    using Validation = rhi::semantics::PipelineCreationLowering;
    constexpr auto requirements =
        rhi_webgpu::WebGpuErrorScopeContract::artifactCreationRequirements();
    static_assert(requirements.contractVersion == 1u);
    static_assert(requirements.completionCallbackCount
        == rhi_webgpu::WebGpuErrorScopeContract::filters.size());
    Budget budget;
    auto validate = [&](rhi::PipelineCreationRequirements r) {
        return Validation::validateArtifactCreationEnvelope(
            budget, r, "version", "opt-in", "capacity");
    };
    assert(validate(requirements));
    budget.maxCallbacks = requirements.completionCallbackCount - 1u;
    assert(validate(requirements));
    budget.maxCallbacks = requirements.completionCallbackCount;
    assert(!validate(requirements));
    assert(validate({}));
    assert(validate({2u, requirements.completionCallbackCount}));
    assert(validate({1u, 0u}));
    // A different selected lowering may require a different bounded callback payload.
    assert(validate({1u, budget.maxCallbacks + 1u}));
    assert(!validate({1u, 1u}));
    budget.maxCpuCallbackBytes = 0u;
    assert(validate(requirements));
    budget.maxCpuCallbackBytes = 1u;
    budget.prototypeOptIn = false;
    assert(validate(requirements));
    budget.prototypeOptIn = true;
    budget.contractVersion = 0u;
    assert(validate(requirements));
}
