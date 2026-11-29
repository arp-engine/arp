#include "../script_hybrid_fixture.h"
#include "core/hash/sha256.h"
#include "script/aot/aot_codegen_v5.h"
#include "script/aot/aot_manifest_runtime.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>

using namespace arp::script;

namespace {
void require(bool condition, const char* message)
{
    if (!condition) {
        std::fprintf(stderr, "%s\n", message);
        std::exit(1);
    }
}

DirectNativeGeneratedModuleV5 generate(
    const char* source, const char* moduleId = "hybrid", ModuleRegistry* modules = nullptr)
{
    const auto frontend = ScriptFrontend::compile(source, "hybrid.arp", moduleId, modules);
    require(frontend.ok(), frontend.error.message.c_str());
    auto lowered = ScriptLowerer::lower(frontend.module);
    require(lowered.ok(), lowered.error.message.c_str());
    HybridModuleContract contract;
    const auto built = HybridModuleContract::build(frontend.module, lowered.module, contract);
    require(built.ok(), built.diagnostic().message.c_str());
    for (const auto& function : contract.functions) {
        const auto proof = verifyDirectNativeControlFlowV5(lowered.module, function.id.c_str());
        std::printf("HYBRID_ADMISSION %s suspend=%d proof=%s\n",
            function.id.c_str(),
            function.interpreterChain,
            proof.ok() ? "Native" : proof.diagnostic().message.c_str());
    }
    DirectNativeCodegenOptionsV5 options;
    options.packageId = "hybrid-fixture";
    options.packageIdentity =
        arp::core::pmr::String(moduleId) == "hybrid" ? "hybrid-fixture-v1" : "caller-fixture-v1";
    options.packageVersion = 1;
    options.platforms = AotPlatform::Windows;
    options.sourceHash = arp::core::Sha256::hexDigest(arp::core::StringView(source));
    options.dependencyGraphHash = arp::core::Sha256::hexDigest("dependencies");
    options.reflectionRegistryHash = arp::core::Sha256::hexDigest("reflection");
    options.hostContractHash = arp::core::Sha256::hexDigest("host");
    const bool caller = arp::core::pmr::String(moduleId) == "caller";
    options.generatedHeader = caller ? "caller_fixture.h" : "hybrid_fixture.h";
    options.moduleDescriptorSymbol =
        caller ? "caller_fixture_descriptor" : "hybrid_fixture_descriptor";
    options.registrationSymbol = caller ? "caller_fixture_register" : "hybrid_fixture_register";
    options.budget = {100000, 64, 256, 1024, 32, 64, 16 * 1024 * 1024};
    if (modules) {
        const auto exports = modules->findLoadedModule("hybrid");
        AotPluginDependencyManifestV5 dependency;
        dependency.moduleId = "hybrid";
        dependency.moduleVersion = exports->moduleVersion;
        dependency.exportContractHash = exports->exportContractHash;
        dependency.reflectionRegistryHash = exports->reflectionRegistryHash;
        options.pluginDependencies.push_back(std::move(dependency));
    }
    options.hybridContract = &contract;
    auto generated = generateDirectNativeModuleV5(lowered.module, options);
    require(generated.ok(), generated.error.message.c_str());
    AotPackageManifestV5 parsed;
    const auto validated =
        parseAotPackageManifestV5(generated.manifestYaml, parsed, AotPlatform::Windows);
    require(validated.ok(), validated.diagnostic().message.c_str());
    require(parsed.modules[0].hybridCompatibilityHash == contract.compatibilityHash,
        "Hybrid metadata survives manifest parsing");
    for (const auto& function : parsed.modules[0].functions)
        require(
            function.implementationHash == contract.find(function.functionId)->implementationHash,
            "Native descriptors carry canonical function fingerprints");
    return generated;
}
} // namespace

int main(int argc, char** argv)
{
    const auto literal =
        generate("def literal() -> string:\n    return \"context.remainingInstructions\"\n");
    require(literal.source.find("context.remainingInstructions") != arp::core::pmr::String::npos,
        "runtime budget access must never rewrite a script string literal");
    auto fixture = generate(hybridFixtureSource);
    require(fixture.manifest.modules[0].functions.size() >= 3u,
        "synchronous functions have Native entries");
    require(fixture.source.find("context.functionRoute(context.functionRouteUserData")
            != arp::core::pmr::String::npos,
        "generated calls use prebound function slots");
    auto suspending = generate("def a(x: int) -> int:\n    return x + 1\n"
                               "def pending(x: int) -> int:\n    return await x\n");
    require(suspending.manifest.modules[0].functions.size() == 1u,
        "suspending functions are excluded from the Native descriptor table");
    auto interpreted = generate("def pending(x: int) -> int:\n    return await x\n");
    require(interpreted.manifest.modules[0].functions.empty(), "an empty Native table is explicit");
    // Compile-time contract fixture. Placeholder Values are never executed;
    // the session test installs real Hybrid source exports for this exact IR.
    const auto source = ScriptFrontend::compile(hybridFixtureSource, "hybrid.arp", "hybrid");
    const auto sourceIr = ScriptLowerer::lower(source.module);
    HybridModuleContract sourceContract;
    require(HybridModuleContract::build(source.module, sourceIr.module, sourceContract).ok(),
        "source export contract");
    auto exports = arp::core::makeShared<ModuleExports>();
    exports->moduleVersion = 1;
    exports->exportContractHash = sourceContract.compatibilityHash;
    exports->reflectionRegistryHash = arp::core::Sha256::hexDigest("reflection");
    for (const auto& declaration : source.module.syntax->decls) {
        if (declaration->kind != StmtKind::FuncDecl)
            continue;
        const auto function = std::find_if(sourceIr.module.functions.begin(),
            sourceIr.module.functions.end(),
            [&](const auto& item) {
                return item.name == declaration->funcName;
            });
        ScriptFunctionContract metadata;
        metadata.params = declaration->paramTypes;
        metadata.result = declaration->retType;
        metadata.bindingId = "arp-source:hybrid/" + declaration->funcName;
        metadata.targetId = function->id;
        metadata.signatureHash = typedIrSignatureHash(function->signature);
        metadata.fixedArity = function->signature.fixedParameterCount;
        metadata.maySuspend = sourceContract.find(function->id)->interpreterChain;
        metadata.generatorBridge = function->isGenerator;
        metadata.lifetimeVersion = 1;
        exports->symbols.emplace(declaration->funcName, makeNil());
        exports->scriptFunctionContracts.emplace(declaration->funcName, std::move(metadata));
    }
    ModuleRegistry modules;
    require(modules.installSourceModule("hybrid", exports), "prepared source metadata installs");
    auto imported = generate(hybridCallerSource, "caller", &modules);
    if (argc == 2) {
        const std::filesystem::path directory(argv[1]);
        std::filesystem::create_directories(directory);
        std::ofstream(directory / "hybrid_fixture.h") << fixture.header;
        std::ofstream(directory / "hybrid_fixture.cpp") << fixture.source;
        std::ofstream(directory / "caller_fixture.h") << imported.header;
        std::ofstream(directory / "caller_fixture.cpp") << imported.source;
    }
    std::puts("HYBRID_CODEGEN_CONTRACT_PASS");
}
