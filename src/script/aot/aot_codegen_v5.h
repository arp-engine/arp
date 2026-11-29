#pragma once

#include "script/aot/aot_v5.h"
#include "script/hybrid/hybrid_contract.h"
#include "script/ir/typed_ir.h"

namespace arp::script {

// Private generated-frame layout and lowering revision. Include it in artifact
// identity so frames produced by different generators cannot be interchanged.
inline constexpr std::string_view kDirectNativeLoweringRevisionV5 =
    "native-regions-2-checked-callbacks-1-hybrid-4-control-flow-fingerprints";

struct DirectNativeCodegenOptionsV5 {
    core::pmr::String packageId{&core::defaultCpuMemoryResource()};
    std::uint32_t packageVersion = 1u;
    core::pmr::String packageIdentity{&core::defaultCpuMemoryResource()};
    core::pmr::String sourceHash{&core::defaultCpuMemoryResource()};
    core::pmr::String dependencyGraphHash{&core::defaultCpuMemoryResource()};
    core::pmr::String reflectionRegistryHash{&core::defaultCpuMemoryResource()};
    core::pmr::String hostContractHash{&core::defaultCpuMemoryResource()};
    core::pmr::String generatedHeader = "script_aot_v5.gen.h";
    core::pmr::String registrationSymbol = "arp_register_script_aot_package_v5";
    core::pmr::String moduleDescriptorSymbol{&core::defaultCpuMemoryResource()};
    AotPlatform platforms = AotPlatform::None;
    AotExecutionBudgetV5 budget;
    const HybridModuleContract* hybridContract = nullptr;
    core::pmr::Vector<AotPluginDependencyManifestV5> pluginDependencies{
        &core::defaultCpuMemoryResource()};
};

struct DirectNativeGeneratedModuleV5 {
    AotPackageManifestV5 manifest;
    core::pmr::String manifestYaml{&core::defaultCpuMemoryResource()};
    core::pmr::String header{&core::defaultCpuMemoryResource()};
    core::pmr::String source{&core::defaultCpuMemoryResource()};
    core::pmr::String report{&core::defaultCpuMemoryResource()};
    ScriptDiagnostic error;

    bool ok() const { return error.code == ScriptDiagnosticCode::None; }
};

ARP_API ScriptResult verifyDirectNativeControlFlowV5(
    const TypedIrModule& module, const char* onlyFunctionId = nullptr);
ARP_API DirectNativeGeneratedModuleV5 generateDirectNativeModuleV5(
    const TypedIrModule& module, const DirectNativeCodegenOptionsV5& options);

} // namespace arp::script
