#pragma once

#include "script/aot/aot_v5.h"
#include "script/hybrid/hybrid_contract.h"
#include "script/interpreter/pipeline.h"

namespace arp::script {

enum class HybridFunctionPolicy : std::uint8_t { Auto, RequireAot, InterpreterOnly };
enum class HybridFunctionBackend : std::uint8_t { Native, Interpreter };

struct HybridFunctionPolicyEntry {
    core::pmr::String functionId;
    HybridFunctionPolicy policy = HybridFunctionPolicy::Auto;
};

struct HybridSessionOptions {
    // Includes prepared candidates, current and externally retained generations.
    std::size_t maxRetainedVersions = 0;
    std::uint64_t maxMemoryBytes = 0;
    core::pmr::Vector<HybridFunctionPolicyEntry> policies;
    DirectNativeBoundCallV5 boundCall = nullptr;
    void* boundCallContext = nullptr;
    DirectNativeModuleExportV5 moduleExport = nullptr;
    void* moduleExportContext = nullptr;
    ScriptValueMemoryDescriptorFn valueMemoryDescriptor = nullptr;
    void* valueMemoryDescriptorContext = nullptr;
    std::shared_ptr<void> callbackOwner;
    std::shared_ptr<ModuleRegistry> moduleOwner;
};

struct HybridFunctionPlan {
    core::pmr::String functionId;
    HybridFunctionBackend backend = HybridFunctionBackend::Interpreter;
    core::pmr::String reason;
    core::pmr::String nativeArtifact;
};

// Owns dispatch, immutable code generations and atomic publication. The contract
// builder separately owns deterministic compatibility; neither belongs in core.
class ARP_API ScriptHybridSession final {
    struct State;
    struct Generation;

public:
    class PreparedPatch final {
        friend class ScriptHybridSession;
        std::shared_ptr<const Generation> generation_;
        std::weak_ptr<State> owner_;
        std::uint64_t expectedVersion_ = 0;
        bool expectedInitialized_ = false;

        struct GlobalBinding {
            std::size_t slot;
            Value expected;
            Value replacement;
        };

        core::pmr::Vector<GlobalBinding> globals_;

    public:
        bool valid() const noexcept { return generation_ != nullptr; }
    };

    ScriptHybridSession();
    ~ScriptHybridSession();
    ScriptHybridSession(const ScriptHybridSession&) = delete;
    ScriptHybridSession& operator=(const ScriptHybridSession&) = delete;

    ScriptResult bindBaseline(const ScriptAotPackageRegistry& registry,
        const char* packageIdentity,
        const ScriptInterpreterBuildRequest& request,
        const HybridSessionOptions& options);
    ScriptResult preparePatch(const ScriptInterpreterBuildRequest& request, PreparedPatch& output);
    ScriptResult validatePublication(const PreparedPatch& patch) const;
    ScriptResult publishPatch(const PreparedPatch& patch);
    Value invoke(std::string_view stableFunctionId,
        const Value* args,
        std::size_t count,
        VmError* error = nullptr);
    bool hasFunction(std::string_view stableFunctionId) const;
    std::shared_ptr<ModuleExports> exportModule();
    core::pmr::Vector<HybridFunctionPlan> executionPlan() const;
    std::uint64_t version() const noexcept;
    std::size_t retainedVersions() const;
    core::pmr::Vector<std::uint64_t> retainedVersionIds() const;
    std::uint64_t nativeInvocations() const noexcept;
    std::uint64_t interpreterInvocations() const noexcept;
    std::uint64_t memoryBytes() const noexcept;
    std::uint64_t lastSuspendedCall() const noexcept;
    Value resumeSuspended(std::uint64_t call, VmError* error = nullptr);
    ScriptResult cancelSuspended(std::uint64_t call);

private:
    std::shared_ptr<State> state_;
};

} // namespace arp::script
