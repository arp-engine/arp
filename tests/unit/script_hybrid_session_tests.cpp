#include "../script_hybrid_fixture.h"
#include "caller_fixture.h"
#include "core/hash/sha256.h"
#include "hybrid_fixture.h"
#include "script/hybrid/hybrid_session.h"
#include "script/interpreter/pipeline.h"
#include "script/interpreter/vm.h"
#include "script/interpreter/vm_profiling.h"
#include "script/runtime/script_session.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <thread>

using namespace arp::script;

namespace {
void require(bool value, const char* message)
{
    if (!value) {
        std::fprintf(stderr, "%s\n", message);
        std::exit(1);
    }
}

ScriptInterpreterBuildRequest request(const char* source)
{
    ScriptInterpreterBuildRequest result;
    result.moduleId = "hybrid";
    result.filename = "hybrid.arp";
    result.source = source;
    result.dependencyGraphHash = arp::core::Sha256::hexDigest("dependencies");
    result.reflectionRegistryHash = arp::core::Sha256::hexDigest("reflection");
    return result;
}

const char* baseline = hybridFixtureSource;

arp::core::pmr::String patchedSource()
{
    arp::core::pmr::String source = baseline;
    const auto replace = [&](const char* from, const char* to) {
        auto at = source.find(from);
        require(at != arp::core::pmr::String::npos, "patch site");
        source.replace(at, std::char_traits<char>::length(from), to);
    };
    replace("return c(x) + 1", "return c(x) + 10");
    replace("count = count + 1", "count = count + 10");
    replace("return value + 1", "return value + 10");
    replace("return ready + 1", "return ready + 10");
    replace("self.value = self.value + 1", "self.value = self.value + 10");
    return source;
}
} // namespace

int main()
{
    const bool profile = std::getenv("ARP_TEST_TRACY") != nullptr;
    const VmProfilingScope profiling(profile);
    if (profile) {
        require(VmProfilingScope::available(), "Tracy support is disabled");
        std::puts("HYBRID_TRACY_READY");
        std::fflush(stdout);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
        while (!VmProfilingScope::active() && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        require(VmProfilingScope::active(), "Tracy collector did not connect");
        // The connection flag is published before Tracy sends its welcome packet.
        std::this_thread::sleep_for(std::chrono::milliseconds(250));

        // The official Tracy CSV must retain both source locations for this name.
        const auto invokeFromModule = [](const char* moduleId, const char* filename) {
            auto input = request("def profile_same_name() -> int:\n    return 42\n");
            input.moduleId = moduleId;
            input.filename = filename;
            const auto built = ScriptInterpreterPipeline::build(input);
            require(built.ok(), "Tracy same-name fixture builds");
            Vm vm;
            VmError error;
            const auto value = vm.runFunctionByName(built.program, "profile_same_name", {}, &error);
            require(error.code == ScriptDiagnosticCode::None && value.cast<int>() == 42,
                "Tracy same-name fixture executes");
        };
        invokeFromModule("profile_first", "profile_first.arp");
        invokeFromModule("profile_second", "profile_second.arp");
    }
    ScriptAotPackageRegistry registry;
    auto host = registry.registrationHost();
    require(hybrid_fixture_register(&host) == 1, "generated package registration");
    ScriptAotModuleInstanceV5 aotOnly;
    require(!createAotOnlyModuleInstanceV5(registry, "hybrid-fixture-v1", "hybrid", aotOnly).ok(),
        "AOT-only execution rejects Hybrid descriptors before initialization");
    HybridSessionOptions options;
    options.maxRetainedVersions = 8;
    options.maxMemoryBytes = 16 * 1024 * 1024;
    ModuleRegistry modules;
    ScriptSession world;
    require(world.bindHybrid(registry, "hybrid-fixture-v1", "hybrid", modules, baseline, options),
        world.diagnostic().c_str());
    ScriptSession::Entry cached;
    require(world.resolve("arp-fn:hybrid/a", cached) && cached.index == -1,
        "world caches only a stable Hybrid function ID");
    ScriptHybridSession::PreparedPatch worldPatch;
    Value worldResult;
    require(world.invoke(cached, {makeInt(3)}, worldResult) && worldResult.cast<int>() == 7,
        "world invokes Native baseline");
    require(world.prepareHybridPatch(patchedSource(), worldPatch)
            && world.publishHybridPatch(worldPatch),
        world.diagnostic().c_str());
    require(world.invoke(cached, {makeInt(3)}, worldResult) && worldResult.cast<int>() == 16,
        "world cached entry observes compatible publication");
    ScriptSession library;
    require(library.bindHybrid(registry, "hybrid-fixture-v1", "hybrid", modules, baseline, options),
        "source library baseline");
    auto sourceExports = library.exportHybridModule();
    require(
        modules.installSourceModule("hybrid", sourceExports), "real source exports installed cold");
    registry.setPluginDependencyResolver(&resolveAotPluginDependencyFromModuleRegistry, &modules);
    require(caller_fixture_register(&host) == 1, "real imported Native package registered");
    ScriptSession caller;
    const bool callerBound = caller.bindHybrid(
        registry, "caller-fixture-v1", "caller", modules, hybridCallerSource, options);
    require(callerBound, caller.diagnostic().c_str());
    Value crossResult;
    const bool initialCall = caller.call("outer", {makeInt(3)}, crossResult);
    require(initialCall && crossResult.cast<int>() == 107, "initial source call");
    const auto nativeBeforeQualified = caller.hybrid()->nativeInvocations();
    require(
        caller.call("qualified_outer", {makeInt(3)}, crossResult) && crossResult.cast<int>() == 207,
        caller.diagnostic().c_str());
    require(caller.hybrid()->nativeInvocations() == nativeBeforeQualified + 1,
        "Native resolves a qualified import from Interpreter-initialized globals");
    Value importedGenerator;
    const bool madeImportedGenerator = caller.call("make_values", {makeInt(8)}, importedGenerator);
    require(madeImportedGenerator && importedGenerator.is<ScriptGenerator>(),
        caller.diagnostic().c_str());
    GeneratorIdentityV3 importedIdentity;
    require(generatorBridgeV3()->queryIdentity(importedGenerator, importedIdentity)
            && arp::core::StringView(importedIdentity.moduleId) == "hybrid"
            && importedIdentity.moduleVersion == 1
            && importedIdentity.artifactIdentity
                == importedGenerator.ptr<ScriptGenerator>()->program->bytecodeFingerprint,
        "cross-module generator reports its exact validated artifact identity");
    const arp::core::pmr::String originalGeneratorArtifact(importedIdentity.artifactIdentity);
    // Exercise the public callable bridges directly: their execution-session
    // allocation precedes invokeSlot and must report a quota error, not throw.
    {
        const auto& route = sourceExports->symbols.at("a").ptr<ScriptClosure>()->route;
        const auto allocation = arp::core::inspectCpuAllocationContaining(route.generation.get());
        require(allocation.found && allocation.quota, "export binding has an owned quota");
        auto* quota = const_cast<arp::core::CpuMemoryQuota*>(allocation.quota);
        const auto limit = quota->limitBytes();
        quota->setLimitBytes(quota->liveBytes());
        VmError exhausted;
        bool escaped = false;
        try {
            const auto arg = makeInt(3);
            route.invoke(route.generation, route.functionId, &arg, 1, nullptr, false, &exhausted);
        } catch (const std::bad_alloc&) {
            escaped = true;
        }
        quota->setLimitBytes(limit);
        require(!escaped && exhausted.code == ScriptDiagnosticCode::ResourceLimitExceeded,
            "standalone source export translates execution-session allocation failure");
    }
    bool crossReady = false;
    ScriptAwaitable crossGate;
    crossGate.poll = [&](Value& result, arp::core::pmr::String&) {
        if (!crossReady)
            return ScriptAwaitStatus::Pending;
        result = makeInt(40);
        return ScriptAwaitStatus::Ready;
    };
    require(!caller.call("chain", {Value{crossGate}}, crossResult), "source await chain suspends");
    const auto crossPending = caller.hybrid()->lastSuspendedCall();
    require(crossPending, "cross-module continuation retained by the root session");
    ScriptHybridSession::PreparedPatch libraryPatch;
    require(library.prepareHybridPatch(patchedSource(), libraryPatch)
            && library.publishHybridPatch(libraryPatch),
        library.diagnostic().c_str());
    require(generatorBridgeV3()->queryIdentity(importedGenerator, importedIdentity)
            && importedIdentity.moduleVersion == 1
            && importedIdentity.artifactIdentity == originalGeneratorArtifact,
        "publication preserves the retained generator artifact identity");
    Value freshImportedGenerator;
    require(caller.call("make_values", {makeInt(8)}, freshImportedGenerator),
        caller.diagnostic().c_str());
    GeneratorIdentityV3 freshIdentity;
    require(generatorBridgeV3()->queryIdentity(freshImportedGenerator, freshIdentity)
            && freshIdentity.moduleVersion == 2
            && freshIdentity.artifactIdentity != originalGeneratorArtifact,
        "fresh imported generators identify the new generation artifact");
    freshImportedGenerator = makeNil();
    VmError importedError;
    auto importedItem = generatorBridgeV3()->resume(importedGenerator, &importedError);
    require(importedError.code == ScriptDiagnosticCode::None && importedItem.cast<int>() == 8,
        "foreign Program generator retains its VM and charged storage");
    importedItem = generatorBridgeV3()->resume(importedGenerator, &importedError);
    require(importedError.code == ScriptDiagnosticCode::None && importedItem.cast<int>() == 9,
        "foreign Program generator completes using its original version");
    auto effectSource = patchedSource();
    const auto effectSite = effectSource.find("return c(x) + 10");
    effectSource.replace(
        effectSite, std::char_traits<char>::length("return c(x) + 10"), "return await x");
    ScriptHybridSession::PreparedPatch effectPatch;
    require(!library.prepareHybridPatch(effectSource, effectPatch)
            && library.diagnostic() == "ARP-HYBRID-EXPORT-SUSPENSION-ABI",
        "source export suspension proof remains a stable callable ABI");
    const auto crossNative = library.hybrid()->nativeInvocations();
    const auto crossInterpreted = library.hybrid()->interpreterInvocations();
    require(caller.call("outer", {makeInt(3)}, crossResult) && crossResult.cast<int>() == 116,
        "caller operation failed");
    require(library.hybrid()->nativeInvocations() == crossNative + 2
            && library.hybrid()->interpreterInvocations() == crossInterpreted + 1,
        "imported Native caller routes A Native -> B Interpreter -> C Native");
    crossReady = true;
    VmError crossError;
    require(
        caller.resumeHybridSuspended(crossPending, crossResult) && crossResult.cast<int>() == 141,
        "cross-module await resumes both modules in the old version");
    require(caller.call("chain", {Value{crossGate}}, crossResult) && crossResult.cast<int>() == 150,
        "fresh imported await uses the published generation");
    ScriptHybridSession session;
    auto bound = session.bindBaseline(registry, "hybrid-fixture-v1", request(baseline), options);
    require(bound.ok(), bound.diagnostic().message.c_str());
    VmError error;
    Value argument{3};
    auto value = session.invoke("arp-fn:hybrid/a", &argument, 1, &error);
    require(error.code == ScriptDiagnosticCode::None, error.message.c_str());
    require(value.cast<int>() == 7, "baseline result");
    require(session.nativeInvocations() == 3, "three actual generated Native entries");
    auto oldClosure = session.invoke("arp-fn:hybrid/make_counter", &argument, 1, &error);
    require(error.code == ScriptDiagnosticCode::None && oldClosure.is<ScriptClosure>(),
        "Native closure created");
    {
        const auto& route = oldClosure.ptr<ScriptClosure>()->route;
        const auto allocation = arp::core::inspectCpuAllocationContaining(route.generation.get());
        require(allocation.found && allocation.quota, "retained callable has an owned quota");
        auto* quota = const_cast<arp::core::CpuMemoryQuota*>(allocation.quota);
        const auto limit = quota->limitBytes();
        quota->setLimitBytes(quota->liveBytes());
        VmError exhausted;
        bool escaped = false;
        try {
            route.invoke(route.generation,
                route.functionId,
                nullptr,
                0,
                &oldClosure.ptr<ScriptClosure>()->captures,
                false,
                &exhausted);
        } catch (const std::bad_alloc&) {
            escaped = true;
        }
        quota->setLimitBytes(limit);
        require(!escaped && exhausted.code == ScriptDiagnosticCode::ResourceLimitExceeded,
            "standalone retained callable translates execution-session allocation failure");
    }

    auto oldMethod = session.invoke("arp-fn:hybrid/make_method", &argument, 1, &error);
    require(error.code == ScriptDiagnosticCode::None && oldMethod.is<ScriptMethod>(),
        error.message.c_str());
    auto oldWaiter = session.invoke("arp-fn:hybrid/make_waiter", nullptr, 0, &error);
    require(error.code == ScriptDiagnosticCode::None && oldWaiter.is<ScriptClosure>(),
        "old awaiting closure created");
    auto oldGenerator = session.invoke("arp-fn:hybrid/values", &argument, 1, &error);
    require(error.code == ScriptDiagnosticCode::None && oldGenerator.is<ScriptGenerator>(),
        "Interpreter generator created");
    ScriptAwaitable reentryGate;
    reentryGate.poll = [&](Value& result, arp::core::pmr::String& diagnostic) {
        VmError reentryError;
        result = session.invoke("arp-fn:hybrid/a", &argument, 1, &reentryError);
        diagnostic = reentryError.message;
        return reentryError.code == ScriptDiagnosticCode::None ? ScriptAwaitStatus::Ready
                                                               : ScriptAwaitStatus::Failed;
    };
    Value reentry{reentryGate};
    auto oldReentrantGenerator =
        session.invoke("arp-fn:hybrid/callback_values", &reentry, 1, &error);
    require(error.code == ScriptDiagnosticCode::None && oldReentrantGenerator.is<ScriptGenerator>(),
        "generator retains a reentrant host callback");
    bool ready = false;
    ScriptAwaitable gate;
    gate.poll = [&ready](Value& result, arp::core::pmr::String&) {
        if (!ready)
            return ScriptAwaitStatus::Pending;
        result = makeInt(40);
        return ScriptAwaitStatus::Ready;
    };
    Value gateValue{gate};
    session.invoke("arp-fn:hybrid/wait", &gateValue, 1, &error);
    require(error.code == ScriptDiagnosticCode::Suspended, "old await suspends");
    const auto suspended = session.lastSuspendedCall();
    require(suspended != 0, "await retains a continuation identity");
    ScriptHybridSession::PreparedPatch candidate;
    auto prepared = session.preparePatch(request(patchedSource().c_str()), candidate);
    require(prepared.ok(), prepared.diagnostic().message.c_str());
    require(session.version() == 1, "prepare does not publish");
    require(session.publishPatch(candidate).ok(), "publish compatible replacement");
    const auto nativeBefore = session.nativeInvocations();
    const auto interpretedBefore = session.interpreterInvocations();
    value = session.invoke("arp-fn:hybrid/a", &argument, 1, &error);
    require(error.code == ScriptDiagnosticCode::None, error.message.c_str());
    require(value.cast<int>() == 16, "patched result");
    require(session.nativeInvocations() == nativeBefore + 2
            && session.interpreterInvocations() == interpretedBefore + 1,
        "actual Native A -> Interpreter B -> Native C");
    value = session.invoke("arp-fn:hybrid/read_calls", nullptr, 0, &error);
    require(error.code == ScriptDiagnosticCode::None && value.cast<int>() == 2,
        "globals initialized once and shared across generations");
    value = session.invoke("arp-fn:hybrid/invoke_callback", &oldClosure, 1, &error);
    require(error.code == ScriptDiagnosticCode::None && value.cast<int>() == 4,
        "old closure retains original body and capture cell");
    value = session.invoke("arp-fn:hybrid/invoke_callback", &oldClosure, 1, &error);
    require(error.code == ScriptDiagnosticCode::None && value.cast<int>() == 5,
        "old capture cell persists");
    auto newClosure = session.invoke("arp-fn:hybrid/make_counter", &argument, 1, &error);
    value = session.invoke("arp-fn:hybrid/invoke_callback", &newClosure, 1, &error);
    require(error.code == ScriptDiagnosticCode::None && value.cast<int>() == 13,
        "new closure uses replacement body");
    value = session.invoke("arp-fn:hybrid/invoke_callback", &oldMethod, 1, &error);
    require(error.code == ScriptDiagnosticCode::None && value.cast<int>() == 4,
        "old bound method retains original body");
    auto newMethod = session.invoke("arp-fn:hybrid/make_method", &argument, 1, &error);
    value = session.invoke("arp-fn:hybrid/invoke_callback", &newMethod, 1, &error);
    require(error.code == ScriptDiagnosticCode::None && value.cast<int>() == 13,
        "new bound method uses new body");
    const auto* bridge = generatorBridgeV3();
    const auto beforeGeneratorNative = session.nativeInvocations();
    const auto beforeGeneratorInterpreter = session.interpreterInvocations();
    value = bridge->resume(oldReentrantGenerator, &error);
    require(error.code == ScriptDiagnosticCode::None && value.cast<int>() == 7,
        "old generator host reentry pins the original generation");
    require(session.nativeInvocations() == beforeGeneratorNative
            && session.interpreterInvocations() == beforeGeneratorInterpreter + 1,
        "old generator host reentry stays Interpreter-only through A, B and C");
    value = bridge->resumeSend(oldReentrantGenerator, makeNil(), &error);
    require(error.code == ScriptDiagnosticCode::None && value.cast<int>() == 7,
        "generator send retains the same execution generation");
    oldReentrantGenerator = makeNil();
    value = session.invoke("arp-fn:hybrid/a", &argument, 1, &error);
    require(error.code == ScriptDiagnosticCode::None && value.cast<int>() == 16,
        "generator operation restores the new top-level generation");
    value = bridge->resume(oldGenerator, &error);
    require(
        error.code == ScriptDiagnosticCode::None && value.cast<int>() == 3, "old generator yields");
    value = bridge->resume(oldGenerator, &error);
    require(error.code == ScriptDiagnosticCode::None && value.cast<int>() == 4,
        "old generator retains original return body");
    Value callbackArguments[] = {oldWaiter, gateValue};
    session.invoke("arp-fn:hybrid/invoke_waiter", callbackArguments, 2, &error);
    require(error.code == ScriptDiagnosticCode::Suspended,
        "old awaiting closure suspends inside new caller");
    const auto oldClosureAwait = session.lastSuspendedCall();
    ready = true;
    value = session.resumeSuspended(oldClosureAwait, &error);
    require(error.code == ScriptDiagnosticCode::None && value.cast<int>() == 43,
        "old awaiting closure resumes and returns through the new caller frame");
    value = session.resumeSuspended(suspended, &error);
    require(error.code == ScriptDiagnosticCode::None && value.cast<int>() == 41,
        "old await resumes original body after publication");
    value = session.invoke("arp-fn:hybrid/wait", &gateValue, 1, &error);
    require(error.code == ScriptDiagnosticCode::None && value.cast<int>() == 50,
        "new await executes new body");
    require(session.retainedVersions() == 2, "old callables retain old generation");
    require(!session.publishPatch(candidate).ok(), "stale candidate rejected");
    ScriptHybridSession::PreparedPatch incompatible;
    require(!session.preparePatch(request("def a() -> int:\n    return 99\n"), incompatible).ok(),
        "structural replacement rejected");
    require(session.version() == 2, "failed prepare preserves version");
    candidate = {};
    oldClosure = makeNil();
    oldMethod = makeNil();
    oldGenerator = makeNil();
    oldWaiter = makeNil();
    callbackArguments[0] = makeNil();
    require(session.retainedVersions() == 1, "unreferenced old generation retires");
    ScriptHybridSession foreign;
    require(foreign.bindBaseline(registry, "hybrid-fixture-v1", request(baseline), options).ok(),
        "second owner");
    require(session.preparePatch(request(patchedSource().c_str()), candidate).ok(),
        "second patch prepared");
    require(!foreign.publishPatch(candidate).ok(), "foreign candidate rejected");
    candidate = {};
    options.policies.push_back({"arp-fn:hybrid/b", HybridFunctionPolicy::RequireAot});
    ScriptHybridSession required;
    require(required.bindBaseline(registry, "hybrid-fixture-v1", request(baseline), options).ok(),
        "required Native baseline");
    require(!required.preparePatch(request(patchedSource().c_str()), candidate).ok(),
        "RequireAot rejects changed Native body before execution");
    options.policies.clear();
    ScriptHybridSession budgeted;
    require(budgeted.bindBaseline(registry, "hybrid-fixture-v1", request(baseline), options).ok(),
        "budget baseline");
    auto budgetPatch = patchedSource();
    auto at = budgetPatch.find("return divide(x)");
    budgetPatch.replace(
        at, std::char_traits<char>::length("return divide(x)"), "return divide(x) + 1");
    const char* loop = "    for i in range(n):\n        result = result + c(i)";
    at = budgetPatch.find(loop);
    budgetPatch.replace(at,
        std::char_traits<char>::length(loop),
        "    var i: int = 0\n    while i < n:\n        result = result + c(i)\n        i = i + 1");
    require(budgeted.preparePatch(request(budgetPatch.c_str()), candidate).ok()
            && budgeted.publishPatch(candidate).ok(),
        "budget and exception patch");
    Value zero = makeInt(0);
    value = budgeted.invoke("arp-fn:hybrid/handled", &zero, 1, &error);
    require(error.code == ScriptDiagnosticCode::None && value.cast<int>() == 91,
        "Native handler catches Interpreter child error from Native grandchild");
    budgeted.invoke("arp-fn:hybrid/middle", &zero, 1, &error);
    require(error.code != ScriptDiagnosticCode::None && !error.traceback.empty(),
        "unhandled mixed error retains traceback");
    Value many = makeInt(1000000);
    budgeted.invoke("arp-fn:hybrid/work", &many, 1, &error);
    require(error.code == ScriptDiagnosticCode::ExecutionBudgetExceeded,
        "Native leaf calls do not replenish Interpreter loop instruction budget");
    Value depth = makeInt(100);
    budgeted.invoke("arp-fn:hybrid/recurse", &depth, 1, &error);
    require(error.code == ScriptDiagnosticCode::RecursionLimitExceeded,
        "Native recursive routes share a recursion budget");
    candidate = {};
    {
        arp::core::pmr::String text(256 * 1024, 'x');
        Value external = makeString(std::move(text));
        const auto before = session.memoryBytes();
        auto generator = session.invoke("arp-fn:hybrid/retained_values", &external, 1, &error);
        require(error.code == ScriptDiagnosticCode::None && generator.is<ScriptGenerator>(),
            "generator accepts an externally allocated retained value");
        const auto retained = session.memoryBytes();
        require(retained >= before + 256 * 1024,
            "external generator frame is charged after the entry invocation returns");
        generator = makeNil();
        require(session.memoryBytes() + 256 * 1024 <= retained,
            "generator retirement releases its external Value lease");
        auto closure = session.invoke("arp-fn:hybrid/retained_closure", &external, 1, &error);
        require(error.code == ScriptDiagnosticCode::None && closure.is<ScriptClosure>(),
            "Native closure captures an external Value");
        const auto captured = session.memoryBytes();
        closure = makeNil();
        require(session.memoryBytes() + 256 * 1024 <= captured,
            "closure capture accounting survives invocation and releases with the closure");
        session.invoke("arp-fn:hybrid/wait", &gateValue, 1, &error);
        // A fresh explicitly pending gate produces a cancellable continuation.
        ready = false;
        session.invoke("arp-fn:hybrid/wait", &gateValue, 1, &error);
        require(error.code == ScriptDiagnosticCode::Suspended, "cancellation fixture suspends");
        const auto cancelled = session.lastSuspendedCall();
        require(session.cancelSuspended(cancelled).ok(),
            "cancel retires a retained script continuation");
        session.resumeSuspended(cancelled, &error);
        require(error.code != ScriptDiagnosticCode::None, "cancelled continuation cannot resume");
        ready = true;
    }
    std::thread other([&] {
        VmError threadError;
        session.invoke("arp-fn:hybrid/a", &argument, 1, &threadError);
        require(threadError.code != ScriptDiagnosticCode::None, "wrong-thread execution rejects");
        ScriptHybridSession::PreparedPatch threadPatch;
        require(!session.preparePatch(request(baseline), threadPatch).ok(),
            "wrong-thread preparation rejects");
    });
    other.join();
    HybridSessionOptions duplicate = options;
    duplicate.policies.push_back({"arp-fn:hybrid/b", HybridFunctionPolicy::Auto});
    duplicate.policies.push_back({"arp-fn:hybrid/b", HybridFunctionPolicy::RequireAot});
    ScriptHybridSession duplicated;
    require(
        !duplicated.bindBaseline(registry, "hybrid-fixture-v1", request(baseline), duplicate).ok(),
        "duplicate policy rejects before initialization");
    HybridSessionOptions tiny = options;
    tiny.maxMemoryBytes = 1;
    ScriptHybridSession insufficient;
    require(!insufficient.bindBaseline(registry, "hybrid-fixture-v1", request(baseline), tiny).ok(),
        "insufficient explicit memory fails preparation");
    // Keep the first generation through one real closure while repeatedly
    // preparing complete IR artifacts and publishing alternate function bodies.
    {
        ScriptHybridSession repeated;
        const auto bound =
            repeated.bindBaseline(registry, "hybrid-fixture-v1", request(baseline), options);
        require(bound.ok(), bound.diagnostic().message.c_str());
        auto retained = repeated.invoke("arp-fn:hybrid/make_counter", &argument, 1, &error);
        for (unsigned cycle = 0; cycle < 64; ++cycle) {
            ScriptHybridSession::PreparedPatch next;
            const auto text = cycle % 2 ? arp::core::pmr::String(baseline) : patchedSource();
            const auto prepared = repeated.preparePatch(request(text.c_str()), next);
            require(prepared.ok(), prepared.diagnostic().message.c_str());
            require(repeated.publishPatch(next).ok(), "stress publication");
            const auto beforeNative = repeated.nativeInvocations();
            value = repeated.invoke("arp-fn:hybrid/a", &argument, 1, &error);
            require(error.code == ScriptDiagnosticCode::None
                    && value.cast<int>() == (cycle % 2 ? 7 : 16),
                "stress result matches real Native/Interpreter differential");
            require(repeated.nativeInvocations() == beforeNative + (cycle % 2 ? 3 : 2),
                "stress backend evidence follows the selected function plan");
            next = {};
            require(repeated.retainedVersions() == 2,
                "only referenced and current generations survive");
        }
        retained = makeNil();
        require(repeated.retainedVersions() == 1,
            "stress final callable releases the baseline generation");
        require(repeated.retainedVersionIds().size() == 1
                && repeated.retainedVersionIds().front() == repeated.version(),
            "report reflects actual retained generation");
    }
    options.maxRetainedVersions = 1;
    ScriptHybridSession limited;
    require(limited.bindBaseline(registry, "hybrid-fixture-v1", request(baseline), options).ok(),
        "version budget baseline");
    require(!limited.preparePatch(request(patchedSource().c_str()), candidate).ok(),
        "version budget rejects preparation");
    for (const auto& plan : session.executionPlan())
        std::printf("HYBRID_PLAN version=%llu function=%s backend=%s reason=%s\n",
            static_cast<unsigned long long>(session.version()),
            plan.functionId.c_str(),
            plan.backend == HybridFunctionBackend::Native ? "Native" : "Interpreter",
            plan.reason.c_str());
    std::puts("HYBRID_NATIVE_VM_NATIVE_PASS");
    if (profile) {
        std::fflush(stdout);
        // Keep the client running while the collector drains the short fixture.
        std::this_thread::sleep_for(std::chrono::seconds(2));
    }
}
