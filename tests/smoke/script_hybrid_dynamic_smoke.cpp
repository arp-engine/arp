#include "../script_hybrid_fixture.h"
#include "core/hash/sha256.h"
#include "script/hybrid/hybrid_session.h"
#include "script/plugin/aot_dynamic_package.h"

#include <cstdio>
#include <filesystem>
#include <fstream>

using namespace arp;
using namespace arp::script;

int main()
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::setvbuf(stderr, nullptr, _IONBF, 0);
    const auto fail = [](const char* message) {
        std::fprintf(stderr, "%s\n", message);
        return 1;
    };
    const std::filesystem::path root(ARP_HYBRID_DYNAMIC_ROOT);
    std::filesystem::create_directories(root / "input");
    std::ofstream(root / "input/hybrid.arp", std::ios::binary) << hybridFixtureSource;
    const auto dependencyHash = core::Sha256::hexDigest(
        "arp.script.aot-contract/v1\ndependency-graph\nhybrid\nversion:1\n");
    const auto reflectionHash =
        core::Sha256::hexDigest("arp.script.aot-contract/v1\nreflection-registry\n");
    std::ofstream manifest(root / "input/package.yaml", std::ios::binary);
    manifest << "type: arp.script.aot-package/v1\npackage: hybrid-dynamic\nversion: 1\n"
                "execution-mode: Hybrid\nplatforms: [windows]\n"
                "budget:\n  instructions: 100000\n  recursion: 64\n  frame-values: 256\n"
                "  container-values: 1024\n  call-arguments: 32\n  continuation-frames: 64\n"
                "  memory-bytes: 16777216\ncontracts:\n  dependency-graph-hash: "
             << dependencyHash << "\n  reflection-registry-hash: " << reflectionHash
             << "\n  host-contract-hash: "
             << core::Sha256::hexDigest("arp.script.aot-contract/v1\nhost-contract\n")
             << "\nmodules:\n  - id: hybrid\n    version: 1\n    source: hybrid.arp\n"
                "    entries: [a, make_counter]\n    dependencies: []\n";
    manifest.close();
    WindowsDynamicScriptAotPackageDesc desc;
    desc.manifest = root / "input/package.yaml";
    desc.cacheRoot = root / "cache";
    desc.aotCompiler = ARP_HYBRID_AOTC;
    desc.cxxCompiler = ARP_HYBRID_CXX;
    desc.symbolInspector = ARP_HYBRID_NM;
    desc.objectInspector = ARP_HYBRID_OBJDUMP;
    desc.includeRoot = ARP_HYBRID_INCLUDE;
    desc.hostLibrary = ARP_HYBRID_HOST;
    ScriptInterpreterBuildRequest request;
    request.source = hybridFixtureSource;
    request.filename = "hybrid.arp";
    request.moduleId = "hybrid";
    request.dependencyGraphHash = dependencyHash;
    request.reflectionRegistryHash = reflectionHash;
    auto session = core::makeUnique<ScriptHybridSession>();
    std::weak_ptr<void> dll;
    core::pmr::String package;
    {
        ScriptAotPackageRegistry registry;
        std::puts("HYBRID_DLL_LOADING");
        const auto loaded = WindowsDynamicScriptAotPackageLoader().load(desc, registry);
        if (!loaded.status.ok())
            return fail(loaded.status.diagnostic().message.c_str());
        package = loaded.packageIdentity;
        dll = registry.findOwner(package.c_str());
        const auto mappedBytes = registry.mappedMemoryBytes(package.c_str());
        if (!mappedBytes)
            return fail("loaded image has no measured mapped memory");
        std::printf("HYBRID_DLL_MAPPED_BYTES=%zu\n", mappedBytes);
        HybridSessionOptions options;
        options.maxRetainedVersions = 8;
        options.maxMemoryBytes = 16777216;
        std::puts("HYBRID_DLL_BINDING");
        const auto bound = session->bindBaseline(registry, package.c_str(), request, options);
        if (!bound.ok())
            return fail(bound.diagnostic().message.c_str());
        if (session->memoryBytes() < mappedBytes)
            return fail("mapped image was not charged");
        std::printf("HYBRID_DLL artifact=%s\n", loaded.artifactPath.string().c_str());
    }
    if (dll.expired())
        return fail("registry destruction unloaded an active Hybrid DLL");
    VmError error;
    Value argument = makeInt(3);
    std::puts("HYBRID_DLL_INVOKING");
    auto value = session->invoke("arp-fn:hybrid/a", &argument, 1, &error);
    if (error.code != ScriptDiagnosticCode::None)
        return fail(error.message.c_str());
    if (value.cast<int>() != 7 || session->nativeInvocations() != 3)
        return fail("DLL baseline did not execute three Native entries");
    auto closure = session->invoke("arp-fn:hybrid/make_counter", &argument, 1, &error);
    if (error.code != ScriptDiagnosticCode::None)
        return fail(error.message.c_str());
    request.source.replace(request.source.find("return c(x) + 1"), 15, "return c(x) + 10");
    ScriptHybridSession::PreparedPatch patch;
    auto prepared = session->preparePatch(request, patch);
    if (!prepared.ok())
        return fail(prepared.diagnostic().message.c_str());
    if (!session->publishPatch(patch).ok())
        return fail("DLL patch publication");
    const auto native = session->nativeInvocations();
    const auto interpreted = session->interpreterInvocations();
    value = session->invoke("arp-fn:hybrid/a", &argument, 1, &error);
    if (error.code != ScriptDiagnosticCode::None)
        return fail(error.message.c_str());
    if (value.cast<int>() != 16 || session->nativeInvocations() != native + 2
        || session->interpreterInvocations() != interpreted + 1)
        return fail("DLL Native -> Interpreter -> Native route");
    session->invoke("arp-fn:hybrid/save_generator", &argument, 1, &error);
    if (error.code != ScriptDiagnosticCode::None)
        return fail(error.message.c_str());
    patch = {};
    session->invoke("arp-fn:hybrid/save_generator", &argument, 1, &error);
    if (error.code != ScriptDiagnosticCode::None)
        return fail(error.message.c_str());
    std::puts("HYBRID_DLL_RETIRING");
    session.reset();
    if (dll.expired())
        return fail("escaped closure lost its DLL owner");
    closure = makeNil();
    if (!dll.expired())
        return fail("unreferenced DLL owner did not retire");
    std::puts("HYBRID_DYNAMIC_DLL_NATIVE_VM_NATIVE_PASS");
    return 0;
}