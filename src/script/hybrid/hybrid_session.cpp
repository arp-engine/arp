#include "script/hybrid/hybrid_session.h"

#include "core/hash/sha256.h"
#include "script/interpreter/vm.h"
#if defined(ARP_SCRIPT_TRACY)
#include "script/interpreter/vm_tracy.h"
#endif

#include <algorithm>
#include <limits>
#include <thread>

namespace arp::script {
namespace {
ScriptResult rejected(const char* message)
{
    return ScriptResult::failure(
        ScriptDiagnosticCode::HybridPlanInvalid, core::pmr::String(message));
}

Value fail(VmError* error, ScriptDiagnosticCode code, const char* message)
{
    if (error) {
        error->code = code;
        error->message = message;
    }
    return makeNil();
}
} // namespace

struct ScriptHybridSession::Generation final {
    struct Slot {
        HybridFunctionPlan plan;
        int programIndex = -1;
        const AotFunctionDescriptorV5* native = nullptr;
#if defined(ARP_SCRIPT_TRACY)
        const void* profileLocation = nullptr;
#endif
        bool interpreterChain = false;
    };

    std::weak_ptr<State> owner;
    std::shared_ptr<void> nativeOwner;
    ValidatedInterpreterProgram program;
    HybridModuleContract contract;
    core::pmr::Vector<Slot> slots;
    core::pmr::Vector<std::size_t> nativeSlots;
    std::uint64_t version = 0;

    std::size_t find(std::string_view id) const
    {
        const auto found = std::lower_bound(
            slots.begin(), slots.end(), id, [](const Slot& slot, std::string_view key) {
                return slot.plan.functionId < key;
            });
        return found != slots.end() && found->plan.functionId == id
            ? static_cast<std::size_t>(found - slots.begin())
            : slots.size();
    }
};

struct ScriptHybridSession::State final : std::enable_shared_from_this<State> {
    struct NativeRetention final {
        std::shared_ptr<void> artifact;
        core::CpuMemoryQuotaLease mappedMemory;
    };

    struct MemoryRoots final {
        std::shared_ptr<ScriptValueMemoryAccountant> accountant;
        std::shared_ptr<ScriptModuleRetentionLease> callable;
        core::pmr::Vector<std::shared_ptr<ScriptCell>> captures;
        Value receiver;

        explicit MemoryRoots(std::shared_ptr<ScriptValueMemoryAccountant> value)
            : accountant(std::move(value))
        {}

        ~MemoryRoots() { accountant->releaseOwner(this); }
    };

    struct ChainVersions final {
        core::pmr::Vector<std::shared_ptr<const Generation>> generations;

        void pin(State& state)
        {
            if (std::any_of(generations.begin(), generations.end(), [&](const auto& item) {
                    return item->owner.lock().get() == &state;
                }))
                return;
            generations.push_back(state.current);
            for (const auto& dependency : state.dependencies)
                if (auto owner = dependency.lock())
                    pin(*owner);
        }
    };

    struct ExportBinding final {
        std::weak_ptr<State> owner;
    };
    struct Activation;
    inline static thread_local Activation* chainActive = nullptr;

    struct Activation {
        std::shared_ptr<State> ownerPin;
        State& state;
        std::shared_ptr<const Generation> generation;
        std::shared_ptr<ScriptExecutionSession> budget;
        bool interpreterOnly;
        Activation* previous;
        Activation* previousChain;

        Activation(State& value,
            std::shared_ptr<const Generation> code,
            std::shared_ptr<ScriptExecutionSession> execution,
            bool interpreted,
            std::shared_ptr<State> pin = {})
            : ownerPin(std::move(pin)), state(value), generation(std::move(code)),
              budget(std::move(execution)), interpreterOnly(interpreted), previous(value.active),
              previousChain(chainActive)
        {
            state.active = this;
            chainActive = this;
        }

        ~Activation()
        {
            state.active = previous;
            chainActive = previousChain;
        }
    };

    // VM continuations retain this object, never a stack Activation. It has a
    // weak session reference so globals -> callable -> generation has no cycle.
    struct VmBinding {
        std::weak_ptr<State> state;
        std::shared_ptr<const Generation> generation;
        std::shared_ptr<ScriptExecutionSession> budget;
        bool interpreterOnly = false;
        std::shared_ptr<MemoryRoots> roots;

        static std::shared_ptr<void> generatorScope(void* context,
            const Program* program,
            const std::shared_ptr<ScriptExecutionSession>& budget,
            VmError& error)
        {
            auto& binding = *static_cast<VmBinding*>(context);
            auto owner = binding.state.lock();
            if (!owner || !owner->onOwner()) {
                core::CpuMemoryQuotaScope diagnostics(nullptr);
                fail(&error,
                    ScriptDiagnosticCode::AotModuleUnavailable,
                    "ARP-HYBRID-OWNER-RETIRED-OR-THREAD");
                return {};
            }
            try {
                core::CpuMemoryQuotaScope scope(owner->quota);
                auto code = binding.generation;
                if (code->program.owner().get() != program) {
                    code.reset();
                    for (const auto& weak : owner->generations)
                        if (auto retained = weak.lock();
                            retained && retained->program.owner().get() == program) {
                            code = std::move(retained);
                            break;
                        }
                }
                if (!code || !budget) {
                    fail(&error,
                        ScriptDiagnosticCode::HybridPlanInvalid,
                        "ARP-HYBRID-GENERATOR-PROVENANCE");
                    return {};
                }
                return core::makeShared<Activation>(*owner, std::move(code), budget, true, owner);
            } catch (const std::bad_alloc&) {
                core::CpuMemoryQuotaScope diagnostics(nullptr);
                fail(&error,
                    ScriptDiagnosticCode::ResourceLimitExceeded,
                    "ARP-HYBRID-GENERATOR-SCOPE-BUDGET");
                return {};
            }
        }

        static bool checkpoint(
            void* context, const Vm& vm, const ScriptGenerator* generator, VmError& error)
        {
            auto& binding = *static_cast<VmBinding*>(context);
            const auto owner = binding.state.lock();
            if (!owner || !owner->onOwner())
                return false;
            try {
                core::CpuMemoryQuotaScope scope(owner->quota);
                core::pmr::Vector<ScriptValueSpan> spans;
                const auto collect = [](void* context, const Value& value) {
                    static_cast<core::pmr::Vector<ScriptValueSpan>*>(context)->push_back(
                        {&value, 1});
                    return true;
                };
                auto roots = binding.roots;
                if (generator) {
                    roots = std::static_pointer_cast<MemoryRoots>(generator->retainedValueMemory);
                    if (!roots || !Vm::visitGeneratorValues(generator, &spans, collect))
                        return false;
                } else if (!vm.visitRetainedValues(&spans, collect))
                    return false;
                return owner->synchronizeRoots(roots.get(), spans.data(), spans.size(), &error)
                    && owner->refreshCallableRoots(&error);
            } catch (const std::bad_alloc&) {
                core::CpuMemoryQuotaScope diagnostics(nullptr);
                fail(&error,
                    ScriptDiagnosticCode::ResourceLimitExceeded,
                    "ARP-HYBRID-RETAINED-VALUE-BUDGET");
                return false;
            }
        }

        static Value call(void* context,
            const core::pmr::String& name,
            const core::pmr::Vector<Value>& arguments,
            VmError* error)
        {
            auto& binding = *static_cast<VmBinding*>(context);
            const auto owner = binding.state.lock();
            if (!owner)
                return fail(
                    error, ScriptDiagnosticCode::AotModuleUnavailable, "ARP-HYBRID-OWNER-RETIRED");
            const auto& functions = binding.generation->program.program().functions;
            for (std::size_t index = 0; index < binding.generation->slots.size(); ++index) {
                const auto& slot = binding.generation->slots[index];
                if (functions[slot.programIndex].name == name)
                    return owner->invokeSlot(binding.generation,
                        index,
                        arguments.data(),
                        arguments.size(),
                        nullptr,
                        binding.budget,
                        binding.interpreterOnly,
                        error);
            }
            return fail(
                error, ScriptDiagnosticCode::HybridPlanInvalid, "ARP-HYBRID-UNKNOWN-CALL-TARGET");
        }

        static bool available(void* context)
        {
            const auto state = static_cast<VmBinding*>(context)->state.lock();
            return state && state->onOwner();
        }

        static void retain(void* context, const Program& program, Value& value)
        {
            auto& binding = *static_cast<VmBinding*>(context);
            if (binding.generation->program.owner().get() == &program) {
                retainValue(binding.generation, value, false);
                return;
            }
            if (const auto owner = binding.state.lock())
                for (const auto& weak : owner->generations)
                    if (auto generation = weak.lock();
                        generation && generation->program.owner().get() == &program) {
                        retainValue(generation, value, false);
                        return;
                    }
            throw std::bad_alloc();
        }
    };

    static bool describeValue(
        void* context, const Value& value, ScriptValueMemoryDescriptor& out) noexcept
    {
        auto& state = *static_cast<State*>(context);
        if (value.is<ScriptGenerator>()) {
            const auto* generator = value.ptr<ScriptGenerator>();
            const auto allocation = core::inspectCpuAllocationContaining(generator);
            // A shared VM can execute several explicitly bound Programs. Its
            // allocation remains charged to its original quota; validate the
            // generator's own runtime authority before leasing that storage.
            bool knownQuota = allocation.found && allocation.quota == state.quota.get();
            for (const auto& dependency : state.dependencies)
                if (const auto owner = dependency.lock();
                    owner && allocation.quota == owner->quota.get())
                    knownQuota = true;
            if (knownQuota && generator->ownerVmOwner
                && generator->ownerVmOwner->ownsGeneratorStorage(*generator, allocation.quota)) {
                out.allocationIdentity = allocation.allocationIdentity;
                out.retainedBytes = 0;
                out.externallyLeased = true;
                out.children = generator;
                out.visitChildren = &Vm::visitGeneratorValues;
                return true;
            }
        }
        return state.options.valueMemoryDescriptor
            && state.options.valueMemoryDescriptor(
                state.options.valueMemoryDescriptorContext, value, out);
    }

    struct InvocationRoots final {
        State& state;

        ~InvocationRoots() { state.accountant->releaseOwner(this); }

        bool synchronize(const Value* values,
            std::size_t count,
            const core::pmr::Vector<std::shared_ptr<ScriptCell>>* captures,
            VmError* error)
        {
            const ScriptValueSpan span{values, count};
            return state.accountant->synchronizeOwner(this,
                state.globals->values,
                &span,
                1,
                captures,
                static_cast<std::size_t>(state.nativeModule->budget.maxFrameValues)
                    + state.nativeModule->budget.maxContainerValues,
                &State::describeValue,
                &state,
                error);
        }
    };

    struct Pending {
        std::uint64_t id;
        std::shared_ptr<Vm> vm;
        std::shared_ptr<const Generation> generation;
        std::shared_ptr<ScriptExecutionSession> budget;
    };

    std::thread::id ownerThread = std::this_thread::get_id();
    HybridSessionOptions options;
    const AotModuleDescriptorV5* nativeModule = nullptr;
    const AotPackageDescriptorV5* nativePackage = nullptr;
    std::shared_ptr<void> nativeOwner;
    std::shared_ptr<core::CpuMemoryQuota> quota;
    std::shared_ptr<ScriptModuleGlobalStorage> globals;
    std::shared_ptr<ScriptValueMemoryAccountant> accountant;
    std::shared_ptr<ScriptModuleRetentionBudget> callableBudget;
    HybridModuleContract baselineContract;
    bool baselineBound = false;
    std::shared_ptr<const Generation> current;
    core::pmr::Vector<std::weak_ptr<const Generation>> generations;
    core::pmr::Vector<std::weak_ptr<MemoryRoots>> callableRoots;
    core::pmr::Vector<core::pmr::String> baselineIds;
    core::pmr::Vector<Pending> pending;
    core::pmr::Vector<std::pair<std::size_t, core::pmr::String>> functionGlobals;
    core::pmr::Vector<std::weak_ptr<State>> dependencies;
    core::pmr::Map<core::pmr::String, ScriptFunctionContract> exportContracts;
    std::weak_ptr<ModuleExports> exports;
    ModuleRegistry* registry = nullptr;
    Activation* active = nullptr;
    std::uint64_t nativeCount = 0, interpreterCount = 0, nextPending = 1, lastPending = 0;
    bool initializationFailed = false;

    bool onOwner() const noexcept { return ownerThread == std::this_thread::get_id(); }

    bool refreshCallableRoots(VmError* error)
    {
        const core::pmr::Vector<Value> empty;
        const auto maximum = static_cast<std::size_t>(nativeModule->budget.maxFrameValues)
            + nativeModule->budget.maxContainerValues;
        for (auto it = callableRoots.begin(); it != callableRoots.end();) {
            auto roots = it->lock();
            if (!roots) {
                it = callableRoots.erase(it);
                continue;
            }
            const ScriptValueSpan receiver{&roots->receiver, 1};
            if (!accountant->synchronizeOwner(roots.get(),
                    empty,
                    &receiver,
                    1,
                    &roots->captures,
                    maximum,
                    &State::describeValue,
                    this,
                    error))
                return false;
            ++it;
        }
        return true;
    }

    bool synchronizeRoots(
        const void* owner, const ScriptValueSpan* spans, std::size_t count, VmError* error)
    {
        const core::pmr::Vector<Value> empty;
        const auto maximum = static_cast<std::size_t>(nativeModule->budget.maxFrameValues)
            + nativeModule->budget.maxContainerValues;
        return accountant->synchronizeOwner(globals.get(),
                   globals->values,
                   nullptr,
                   0,
                   nullptr,
                   maximum,
                   &State::describeValue,
                   this,
                   error)
            && accountant->synchronizeOwner(
                owner, empty, spans, count, nullptr, maximum, &State::describeValue, this, error);
    }

    std::shared_ptr<ScriptExecutionSession> execution()
    {
        if (chainActive)
            return chainActive->budget;
        auto result = core::makeShared<ScriptExecutionSession>();
        result->begin(static_cast<std::int64_t>(nativeModule->budget.instructionLimit),
            static_cast<int>(nativeModule->budget.recursionLimit));
        auto versions = core::makeShared<ChainVersions>();
        versions->pin(*this);
        result->codeVersionOwner = std::move(versions);
        return result;
    }

    std::shared_ptr<const Generation> executionGeneration(
        const std::shared_ptr<ScriptExecutionSession>& budget)
    {
        if (active)
            return active->generation;
        if (budget && budget->codeVersionOwner)
            for (const auto& code :
                std::static_pointer_cast<ChainVersions>(budget->codeVersionOwner)->generations)
                if (code->owner.lock().get() == this)
                    return code;
        return current;
    }

    static Value routedExport(const std::shared_ptr<void>& retained,
        const core::pmr::String& id,
        const Value* args,
        std::size_t count,
        const core::pmr::Vector<std::shared_ptr<ScriptCell>>*,
        bool interpreted,
        VmError* error)
    {
        const auto state = std::static_pointer_cast<ExportBinding>(retained)->owner.lock();
        if (!state || !state->onOwner())
            return fail(error,
                ScriptDiagnosticCode::AotModuleUnavailable,
                "ARP-HYBRID-EXPORT-OWNER-RETIRED-OR-THREAD");
        try {
            core::CpuMemoryQuotaScope scope(state->quota);
            auto budget = state->execution();
            auto code = state->executionGeneration(budget);
            return state->invokeSlot(code,
                code->find(id),
                args,
                count,
                nullptr,
                budget,
                interpreted || (chainActive && chainActive->interpreterOnly),
                error);
        } catch (const std::bad_alloc&) {
            core::CpuMemoryQuotaScope diagnostics(nullptr);
            return fail(error,
                ScriptDiagnosticCode::ResourceLimitExceeded,
                "ARP-HYBRID-ENTRY-MEMORY-BUDGET");
        }
    }

    static Value interpretedExport(const std::shared_ptr<void>& retained,
        const core::pmr::String& id,
        Vm& vm,
        const Value* args,
        std::size_t count,
        const core::pmr::Vector<std::shared_ptr<ScriptCell>>* captures,
        VmError* error)
    {
        const auto state = std::static_pointer_cast<ExportBinding>(retained)->owner.lock();
        if (!state || !state->onOwner())
            return fail(error,
                ScriptDiagnosticCode::AotModuleUnavailable,
                "ARP-HYBRID-EXPORT-OWNER-RETIRED-OR-THREAD");
        auto code = state->executionGeneration(vm.executionSession());
        return interpretedValue(
            std::const_pointer_cast<Generation>(code), id, vm, args, count, captures, error);
    }

    static Value routedValue(const std::shared_ptr<void>& retained,
        const core::pmr::String& id,
        const Value* args,
        std::size_t count,
        const core::pmr::Vector<std::shared_ptr<ScriptCell>>* captures,
        bool interpreterOnly,
        VmError* error)
    {
        const auto generation = std::static_pointer_cast<const Generation>(retained);
        const auto state = generation->owner.lock();
        if (!state || !state->onOwner())
            return fail(error,
                ScriptDiagnosticCode::AotModuleUnavailable,
                "ARP-HYBRID-OWNER-RETIRED-OR-THREAD");
        try {
            core::CpuMemoryQuotaScope quotaScope(state->quota);
            auto result = state->invokeSlot(generation,
                generation->find(id),
                args,
                count,
                captures,
                state->execution(),
                interpreterOnly || (chainActive && chainActive->interpreterOnly),
                error);
            if (!state->refreshCallableRoots(error))
                return makeNil();
            return result;
        } catch (const std::bad_alloc&) {
            core::CpuMemoryQuotaScope diagnostics(nullptr);
            return fail(error,
                ScriptDiagnosticCode::ResourceLimitExceeded,
                "ARP-HYBRID-ENTRY-MEMORY-BUDGET");
        }
    }

    static Value interpretedValue(const std::shared_ptr<void>& retained,
        const core::pmr::String& id,
        Vm& vm,
        const Value* arguments,
        std::size_t count,
        const core::pmr::Vector<std::shared_ptr<ScriptCell>>* captures,
        VmError* error)
    {
        const auto generation = std::static_pointer_cast<const Generation>(retained);
        const auto state = generation->owner.lock();
        if (!state || !state->onOwner())
            return fail(error,
                ScriptDiagnosticCode::AotModuleUnavailable,
                "ARP-HYBRID-OWNER-RETIRED-OR-THREAD");
        const auto index = generation->find(id);
        if (index >= generation->slots.size())
            return fail(
                error, ScriptDiagnosticCode::HybridPlanInvalid, "ARP-HYBRID-INVALID-CALLABLE");
        core::CpuMemoryQuotaScope scope(state->quota);
        Activation activation(*state, generation, vm.executionSession(), true);
        if (!state->initialize(generation, vm.executionSession(), *error))
            return makeNil();
        core::pmr::Vector<Value> args;
        if (count)
            args.assign(arguments, arguments + count);
        core::pmr::Vector<std::shared_ptr<ScriptCell>> cells;
        if (captures)
            cells = *captures;
        vm.setProgramGlobalStorage(generation->program.owner(), state->globals, true);
        vm.setProgramRuntime(generation->program.owner(),
            state->makeProgramRuntime(generation, vm.executionSession(), true));
        ++state->interpreterCount;
        return vm.invokeRetained(generation->program,
            state->globals,
            std::const_pointer_cast<Generation>(generation),
            generation->slots[index].programIndex,
            args,
            cells,
            error);
    }

    static void retainValue(
        const std::shared_ptr<const Generation>& generation, Value& value, bool native)
    {
        const auto state = generation->owner.lock();
        if (!state)
            throw std::bad_alloc();
        if (auto* generator =
                value.is<ScriptGenerator>() ? value.ptr<ScriptGenerator>() : nullptr) {
            generator->retainedValueMemory = core::makeShared<MemoryRoots>(state->accountant);
            const ScriptValueSpan span{&value, 1};
            VmError error;
            if (!state->synchronizeRoots(generator->retainedValueMemory.get(), &span, 1, &error))
                throw std::bad_alloc();
            return;
        }
        auto* closure = value.is<ScriptClosure>() ? value.ptr<ScriptClosure>() : nullptr;
        auto* method = value.is<ScriptMethod>() ? value.ptr<ScriptMethod>() : nullptr;
        if (!closure && !method)
            return;
        const int index = closure ? closure->funcIndex : method->funcIndex;
        if (index < 0)
            return;
        core::pmr::String id;
        if (native) {
            const auto owner = generation->owner.lock();
            if (!owner || static_cast<std::size_t>(index) >= owner->baselineIds.size())
                return;
            id = owner->baselineIds[index];
        } else {
            const auto& functions = generation->program.program().functions;
            if (static_cast<std::size_t>(index) >= functions.size())
                return;
            id = functions[index].id;
        }
        auto& route = closure ? closure->route : method->route;
        route.generation = std::const_pointer_cast<Generation>(generation);
        route.memoryOwner = core::makeShared<MemoryRoots>(state->accountant);
        auto roots = std::static_pointer_cast<MemoryRoots>(route.memoryOwner);
        if (closure)
            roots->captures = closure->captures;
        if (method)
            roots->receiver = method->receiver;
        state->callableRoots.push_back(roots);
        if (closure && !closure->retentionLease)
            closure->retentionLease = makeScriptModuleRetentionLease(state->callableBudget);
        if (method)
            std::static_pointer_cast<MemoryRoots>(route.memoryOwner)->callable =
                makeScriptModuleRetentionLease(state->callableBudget);
        route.functionId = std::move(id);
        route.invoke = &routedValue;
        route.invokeInterpreter = &interpretedValue;
        const ScriptValueSpan span{&value, 1};
        VmError memoryError;
        if (!state->synchronizeRoots(route.memoryOwner.get(), &span, 1, &memoryError))
            throw std::bad_alloc();
        if (closure) {
            closure->programOwner.reset();
            closure->vmOwner.reset();
            closure->bridge = nullptr;
            closure->bridgeUserData = nullptr;
        }
    }

    static Value nativeRoute(void* context,
        std::size_t index,
        const Value* args,
        std::size_t count,
        const core::pmr::Vector<std::shared_ptr<ScriptCell>>* captures,
        VmError* error)
    {
        auto& activation = *static_cast<Activation*>(context);
        if (index >= activation.generation->nativeSlots.size())
            return fail(
                error, ScriptDiagnosticCode::HybridPlanInvalid, "ARP-HYBRID-INVALID-NATIVE-SLOT");
        return activation.state.invokeSlot(activation.generation,
            activation.generation->nativeSlots[index],
            args,
            count,
            captures,
            activation.budget,
            activation.interpreterOnly,
            error);
    }

    static void nativeRetain(void* context, Value& value)
    {
        retainValue(static_cast<Activation*>(context)->generation, value, true);
    }

    std::shared_ptr<const Vm::ProgramRuntime> makeProgramRuntime(
        const std::shared_ptr<const Generation>& generation,
        const std::shared_ptr<ScriptExecutionSession>& budget,
        bool interpreterOnly)
    {
        auto binding = core::makeShared<VmBinding>();
        binding->state = shared_from_this();
        binding->generation = generation;
        binding->budget = budget;
        binding->interpreterOnly = interpreterOnly;
        binding->roots = core::makeShared<MemoryRoots>(accountant);
        auto runtime = core::makeShared<Vm::ProgramRuntime>();
        runtime->validated = generation->program;
        runtime->owner = binding;
        runtime->quota = quota;
        runtime->retention = callableBudget;
        runtime->registry = registry;
        runtime->context = binding.get();
        runtime->retain = &VmBinding::retain;
        runtime->available = &VmBinding::available;
        runtime->checkpoint = &VmBinding::checkpoint;
        runtime->executionScope = &VmBinding::generatorScope;
        runtime->call = interpreterOnly ? nullptr : &VmBinding::call;
        runtime->moduleId = generation->contract.moduleId;
        runtime->version = static_cast<std::uint32_t>(generation->version);
        runtime->maxFrameValues = nativeModule->budget.maxFrameValues;
        runtime->maxContainerValues = nativeModule->budget.maxContainerValues;
        runtime->maxCallArguments = nativeModule->budget.maxCallArguments;
        runtime->maxContinuationFrames = nativeModule->budget.maxContinuationFrames;
        runtime->interpreterOnly = interpreterOnly;
        return runtime;
    }

    std::shared_ptr<Vm> makeVm(const std::shared_ptr<const Generation>& generation,
        const std::shared_ptr<ScriptExecutionSession>& budget,
        bool interpreterOnly,
        VmError& error)
    {
        auto vm = core::makeShared<Vm>();
        vm->setMemoryQuota(quota);
        vm->setOwner(vm);
        const auto bound = vm->bindProgram(generation->program);
        if (!bound.ok()) {
            error.code = bound.diagnostic().code;
            error.message = bound.diagnostic().message;
            return {};
        }
        vm->setProgramGlobalStorage(generation->program.owner(), globals, true);
        vm->setProgramRuntime(
            generation->program.owner(), makeProgramRuntime(generation, budget, interpreterOnly));
        vm->setExecutionSession(budget);
        vm->setMaxFrameValues(nativeModule->budget.maxFrameValues);
        vm->setMaxContinuationFrames(nativeModule->budget.maxContinuationFrames);
        vm->setMaxContainerValues(nativeModule->budget.maxContainerValues);
        vm->setMaxCallArguments(nativeModule->budget.maxCallArguments);
        return vm;
    }

    bool initialize(const std::shared_ptr<const Generation>& generation,
        const std::shared_ptr<ScriptExecutionSession>& budget,
        VmError& error)
    {
        if (initializationFailed) {
            fail(&error, ScriptDiagnosticCode::HybridPlanInvalid, "ARP-HYBRID-INITIALIZER-FAILED");
            return false;
        }
        if (globals->initialized)
            return true;
        auto initializer = makeVm(generation, budget, true, error);
        if (!initializer || !initializer->initializeProgram(generation->program.program(), error)) {
            initializationFailed = true;
            return false;
        }
        return true;
    }

    Value invokeSlot(const std::shared_ptr<const Generation>& generation,
        std::size_t index,
        const Value* arguments,
        std::size_t count,
        const core::pmr::Vector<std::shared_ptr<ScriptCell>>* captures,
        const std::shared_ptr<ScriptExecutionSession>& budget,
        bool interpreterOnly,
        VmError* error)
    {
        VmError local;
        if (!error)
            error = &local;
        if (!onOwner() || index >= generation->slots.size())
            return fail(error, ScriptDiagnosticCode::HybridPlanInvalid, "ARP-HYBRID-INVALID-ENTRY");
        if (count > nativeModule->budget.maxCallArguments || (count && !arguments))
            return fail(
                error, ScriptDiagnosticCode::ResourceLimitExceeded, "ARP-HYBRID-ARGUMENT-BUDGET");
        try {
            core::CpuMemoryQuotaScope quotaScope(quota);
            InvocationRoots roots{*this};
            if (!roots.synchronize(arguments, count, captures, error))
                return makeNil();
            // Reentry may reuse a VM's scratch or a generated caller's slots.
            core::pmr::Vector<Value> args;
            if (count)
                args.assign(arguments, arguments + count);
            core::pmr::Vector<std::shared_ptr<ScriptCell>> cells;
            if (captures)
                cells = *captures;
            const auto& slot = generation->slots[index];
            interpreterOnly = interpreterOnly || slot.interpreterChain;
            Activation activation(*this, generation, budget, interpreterOnly);
            if (!initialize(generation, budget, *error))
                return makeNil();
            if (slot.native && !interpreterOnly) {
                ++nativeCount;
                // A separate context per active native frame makes reentry and
                // cross-generation closure calls independent of mutable routing.
                DirectNativeExecutionContext context;
                context.moduleId = nativeModule->moduleId;
                context.moduleVersion = nativeModule->moduleVersion;
                context.artifactIdentity = nativeModule->artifactIdentity;
                context.packageDescriptor = nativePackage;
                context.moduleDescriptor = nativeModule;
                context.packageOwner = nativeOwner;
                context.budget = nativeModule->budget;
                context.executionSession = budget;
                context.memoryQuota = quota;
                context.memoryAccountant = accountant;
                context.valueMemoryDescriptor = &State::describeValue;
                context.valueMemoryDescriptorUserData = this;
                context.boundCall = options.boundCall;
                context.boundCallUserData = options.boundCallContext;
                context.moduleExport = options.moduleExport;
                context.moduleExportUserData = options.moduleExportContext;
                context.callbackOwner = options.callbackOwner;
                context.sharedGlobalStorage = globals;
                context.sharedGlobalMemoryRootOwner = globals.get();
                context.activeCaptures = &cells;
                context.functionRoute = &nativeRoute;
                context.functionRouteUserData = &activation;
                context.retainCallable = &nativeRetain;
                context.retainCallableUserData = &activation;
                auto result = [&] {
#if defined(ARP_SCRIPT_TRACY)
                    const VmProfileZone profile(
                        generation->program.program().functions[slot.programIndex],
                        vmProfileAotPrefix,
                        slot.profileLocation);
#endif
                    return slot.native->entry(context, args.data(), args.size(), nullptr, error);
                }();
                if (error->code == ScriptDiagnosticCode::None
                    && !roots.synchronize(&result, 1, &cells, error))
                    return makeNil();
                return result;
            }
            ++interpreterCount;
            auto vm = makeVm(generation, budget, interpreterOnly, *error);
            if (!vm)
                return makeNil();
            auto result = vm->invokeCaptured(
                generation->program.program(), slot.programIndex, args, cells, error);
            if (!vm->checkpointRetainedValues(*error))
                return makeNil();
            if (vm->suspended()) {
                if (!interpreterOnly)
                    return fail(error,
                        ScriptDiagnosticCode::HybridPlanInvalid,
                        "ARP-HYBRID-UNDECLARED-SUSPENSION");
                if (pending.size() >= nativeModule->budget.maxContinuationFrames)
                    return fail(error,
                        ScriptDiagnosticCode::ResourceLimitExceeded,
                        "ARP-HYBRID-CONTINUATION-BUDGET");
                lastPending = nextPending++;
                pending.push_back({lastPending, std::move(vm), generation, budget});
            }
            if ((error->code == ScriptDiagnosticCode::None
                    || error->code == ScriptDiagnosticCode::Suspended)
                && !roots.synchronize(&result, 1, &cells, error))
                return makeNil();
            return result;
        } catch (const std::bad_alloc&) {
            core::CpuMemoryQuotaScope diagnostics(nullptr);
            return fail(
                error, ScriptDiagnosticCode::ResourceLimitExceeded, "ARP-HYBRID-MEMORY-BUDGET");
        }
    }

    ScriptResult prepare(
        const ScriptInterpreterBuildRequest& request, std::shared_ptr<const Generation>& output)
    {
        if (!onOwner())
            return rejected("ARP-HYBRID-OWNER-THREAD");
        if (current && current->version >= std::numeric_limits<std::uint32_t>::max())
            return rejected("ARP-HYBRID-VERSION-EXHAUSTED");
        if (request.moduleId != nativeModule->moduleId
            || request.dependencyGraphHash != nativeModule->dependencyGraphHash
            || request.reflectionRegistryHash != nativeModule->reflectionRegistryHash)
            return rejected("ARP-HYBRID-DEPENDENCY-IDENTITY");
        try {
            core::CpuMemoryQuotaScope quotaScope(quota);
            auto frontend = ScriptFrontend::compile(
                request.source, request.filename, request.moduleId, request.moduleRegistry);
            if (!frontend.ok())
                return ScriptResult::failure(std::move(frontend.error));
            ScriptInterpreterPreparedBuildRequest prepared;
            prepared.source = request.source;
            prepared.module = frontend.module;
            prepared.moduleVersion =
                current ? static_cast<std::uint32_t>(current->version + 1) : request.moduleVersion;
            prepared.dependencyGraphHash = request.dependencyGraphHash;
            prepared.reflectionRegistryHash = request.reflectionRegistryHash;
            auto compiled = ScriptInterpreterPipeline::buildPrepared(prepared);
            if (!compiled.ok())
                return ScriptResult::failure(std::move(compiled.error));
            auto generation = core::makeShared<Generation>();
            auto contract = HybridModuleContract::build(
                frontend.module, compiled.typedIr, generation->contract);
            if (!contract.ok())
                return contract;
            if (const auto* initializer =
                    generation->contract.find(compiled.typedIr.moduleInitFunctionId);
                initializer && initializer->interpreterChain)
                return rejected("ARP-HYBRID-INITIALIZER-MUST-BE-SYNCHRONOUS");
            if (baselineBound) {
                const auto compatible = baselineContract.accepts(generation->contract);
                if (!compatible.ok())
                    return compatible;
                // Published source import metadata is a callable ABI. A patch
                // must not invalidate another module's synchronous proof.
                for (const auto& [name, metadata] : exportContracts) {
                    const auto* before = baselineContract.find(metadata.targetId);
                    const auto* after = generation->contract.find(metadata.targetId);
                    if (!before || !after || before->interpreterChain != after->interpreterChain)
                        return rejected("ARP-HYBRID-EXPORT-SUSPENSION-ABI");
                }
            } else if (!nativeModule->hybridCompatibilityHash
                || generation->contract.compatibilityHash != nativeModule->hybridCompatibilityHash
                || compiled.program.artifactIdentity.sourceHash != nativeModule->sourceHash
                || compiled.program.artifactIdentity.typedIrFingerprint
                    != compiled.typedIr.fingerprint)
                return rejected("ARP-HYBRID-BASELINE-IDENTITY");
            const auto validated =
                ValidatedInterpreterProgram::create(compiled.program, generation->program);
            if (!validated.ok())
                return validated;
            generation->owner = shared_from_this();
            generation->nativeOwner = nativeOwner;
            generation->version = current ? current->version + 1 : 1;
            for (const auto& function : generation->contract.functions) {
                Generation::Slot slot;
                slot.plan.functionId = function.id;
                slot.interpreterChain = function.interpreterChain;
                const auto& functions = generation->program.program().functions;
                for (std::size_t i = 0; i < functions.size(); ++i)
                    if (functions[i].id == function.id)
                        slot.programIndex = static_cast<int>(i);
                if (slot.programIndex < 0)
                    return rejected("ARP-HYBRID-MISSING-PROGRAM-SLOT");
                for (std::size_t i = 0; i < nativeModule->functionCount; ++i) {
                    const auto& entry = nativeModule->functions[i];
                    if (function.id != entry.functionId)
                        continue;
                    const auto irFunction = std::find_if(compiled.typedIr.functions.begin(),
                        compiled.typedIr.functions.end(),
                        [&](const auto& item) {
                            return item.id == function.id;
                        });
                    if (irFunction == compiled.typedIr.functions.end()
                        || typedIrSignatureHash(irFunction->signature) != entry.signatureHash)
                        return rejected("ARP-HYBRID-NATIVE-SIGNATURE");
                    if (entry.implementationHash
                        && function.implementationHash == entry.implementationHash)
                        slot.native = &entry;
                }
                if (!baselineBound && !slot.native && !function.interpreterChain
                    && std::any_of(nativeModule->functions,
                        nativeModule->functions + nativeModule->functionCount,
                        [&](const auto& item) {
                            return function.id == item.functionId;
                        }))
                    return rejected("ARP-HYBRID-BASELINE-IMPLEMENTATION-IDENTITY");
                auto policy = HybridFunctionPolicy::Auto;
                for (const auto& configured : options.policies)
                    if (configured.functionId == function.id)
                        policy = configured.policy;
                if (policy == HybridFunctionPolicy::InterpreterOnly || slot.interpreterChain)
                    slot.native = nullptr;
                if (policy == HybridFunctionPolicy::RequireAot && !slot.native)
                    return rejected("ARP-HYBRID-REQUIRE-AOT");
                slot.plan.backend = slot.native ? HybridFunctionBackend::Native
                                                : HybridFunctionBackend::Interpreter;
                const auto* baseline = baselineBound ? baselineContract.find(function.id) : nullptr;
                slot.plan.reason = slot.native                        ? "UnchangedNative"
                    : slot.interpreterChain                           ? "SuspendingChain"
                    : policy == HybridFunctionPolicy::InterpreterOnly ? "InterpreterOnly"
                    : baseline && baseline->implementationHash != function.implementationHash
                    ? "ModifiedBody"
                    : "NativeUnsupportedAtBaseline";
                if (slot.native) {
                    slot.plan.nativeArtifact = nativeModule->artifactIdentity;
#if defined(ARP_SCRIPT_TRACY)
                    slot.profileLocation =
                        prepareVmProfileLocation(functions[slot.programIndex], true);
#endif
                }
                generation->slots.push_back(std::move(slot));
            }
            generation->nativeSlots.reserve(baselineIds.size());
            for (const auto& id : baselineIds) {
                const auto slot = generation->find(id);
                if (slot == generation->slots.size())
                    return rejected("ARP-HYBRID-NATIVE-SLOT-IDENTITY");
                generation->nativeSlots.push_back(slot);
            }
            for (const auto& policy : options.policies)
                if (generation->find(policy.functionId) == generation->slots.size())
                    return rejected("ARP-HYBRID-UNKNOWN-POLICY-FUNCTION");
            generations.erase(std::remove_if(generations.begin(),
                                  generations.end(),
                                  [](const auto& weak) {
                                      return weak.expired();
                                  }),
                generations.end());
            if (generations.size() >= options.maxRetainedVersions)
                return rejected("ARP-HYBRID-VERSION-BUDGET");
            generations.push_back(generation);
            output = std::move(generation);
            return ScriptResult::success();
        } catch (const std::bad_alloc&) {
            core::CpuMemoryQuotaScope diagnostics(nullptr);
            return ScriptResult::failure(
                ScriptDiagnosticCode::ResourceLimitExceeded, "ARP-HYBRID-PREPARE-MEMORY-BUDGET");
        }
    }
};

ScriptHybridSession::ScriptHybridSession() = default;
ScriptHybridSession::~ScriptHybridSession() = default;

ScriptResult ScriptHybridSession::bindBaseline(const ScriptAotPackageRegistry& registry,
    const char* packageIdentity,
    const ScriptInterpreterBuildRequest& request,
    const HybridSessionOptions& options)
{
    if (state_)
        return rejected("ARP-HYBRID-ALREADY-BOUND");
    const auto* package = registry.findPackage(packageIdentity);
    const auto* module = registry.findModule(packageIdentity, request.moduleId.c_str());
    if (!package || !module || !module->hybridCompatibilityHash)
        return rejected("ARP-HYBRID-BASELINE-UNAVAILABLE");
    const auto valid = validateAotPackageV5(*package, currentAotPlatform());
    if (!valid.ok())
        return valid;
    if (!options.maxRetainedVersions || !options.maxMemoryBytes
        || options.maxMemoryBytes > module->budget.maxMemoryBytes
        || module->budget.instructionLimit
            > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())
        || module->budget.recursionLimit
            > static_cast<std::uint32_t>(std::numeric_limits<int>::max()))
        return rejected("ARP-HYBRID-EXPLICIT-BUDGET-REQUIRED");
    try {
        auto quota = core::makeShared<core::CpuMemoryQuota>(options.maxMemoryBytes);
        core::CpuMemoryQuotaScope stateScope(quota);
        auto state = core::makeShared<State>();
        state->quota = std::move(quota);
        state->options = options;
        for (std::size_t i = 0; i < options.policies.size(); ++i) {
            const auto& policy = options.policies[i];
            if (policy.policy != HybridFunctionPolicy::Auto
                && policy.policy != HybridFunctionPolicy::RequireAot
                && policy.policy != HybridFunctionPolicy::InterpreterOnly)
                return rejected("ARP-HYBRID-INVALID-POLICY");
            for (std::size_t j = 0; j < i; ++j)
                if (options.policies[j].functionId == policy.functionId)
                    return rejected("ARP-HYBRID-DUPLICATE-POLICY");
        }
        state->nativePackage = package;
        state->nativeModule = module;
        auto nativeRetention = core::makeShared<State::NativeRetention>();
        nativeRetention->artifact = registry.findOwner(packageIdentity);
        if (!nativeRetention->mappedMemory.acquire(
                state->quota, registry.mappedMemoryBytes(packageIdentity)))
            return rejected("ARP-HYBRID-NATIVE-MAPPED-MEMORY-BUDGET");
        state->nativeOwner = std::move(nativeRetention);
        state->registry = request.moduleRegistry;
        core::CpuMemoryQuotaScope quotaScope(state->quota);
        state->globals = core::makeShared<ScriptModuleGlobalStorage>();
        state->accountant = core::makeShared<ScriptValueMemoryAccountant>(state->quota);
        state->callableBudget = core::makeShared<ScriptModuleRetentionBudget>();
        state->callableBudget->maxRetainedValues = module->budget.maxContainerValues;
        // The route slot contract is the baseline IR order, not a sparse
        // descriptor index. Reconstruct it from the same validated source.
        auto frontend = ScriptFrontend::compile(
            request.source, request.filename, request.moduleId, request.moduleRegistry);
        if (!frontend.ok())
            return ScriptResult::failure(std::move(frontend.error));
        auto ir = ScriptLowerer::lower(frontend.module);
        if (!ir.ok())
            return ScriptResult::failure(std::move(ir.error));
        for (const auto& function : ir.module.functions)
            state->baselineIds.push_back(function.id);
        for (std::size_t i = 0; i < module->pluginDependencyCount; ++i) {
            auto imported = state->registry
                ? state->registry->findLoadedModule(module->pluginDependencies[i].moduleId)
                : nullptr;
            if (imported)
                if (auto owner = imported->hybridOwner.lock())
                    state->dependencies.push_back(std::static_pointer_cast<State>(owner));
        }
        // Materialize the explicit source dependency closure once. Descriptor
        // validation and call-chain pinning then need no recursive graph walk.
        for (std::size_t i = 0; i < state->dependencies.size(); ++i) {
            const auto owner = state->dependencies[i].lock();
            if (!owner)
                return rejected("ARP-HYBRID-DEPENDENCY-OWNER-RETIRED");
            for (const auto& weak : owner->dependencies)
                if (const auto dependency = weak.lock(); dependency
                    && std::none_of(state->dependencies.begin(),
                        state->dependencies.end(),
                        [&](const auto& item) {
                            return item.lock() == dependency;
                        }))
                    state->dependencies.push_back(dependency);
        }
        for (const auto& declaration : frontend.module.syntax->decls) {
            if (declaration->kind != StmtKind::FuncDecl)
                continue;
            const auto function = std::find_if(
                ir.module.functions.begin(), ir.module.functions.end(), [&](const auto& item) {
                    return item.name == declaration->funcName;
                });
            if (function == ir.module.functions.end())
                return rejected("ARP-HYBRID-EXPORT-FUNCTION-CONTRACT");
            ScriptFunctionContract contract;
            contract.params = declaration->paramTypes;
            contract.result = declaration->retType;
            contract.isVariadic = function->signature.variadic;
            contract.bindingId = "arp-source:" + request.moduleId + "/" + declaration->funcName;
            contract.targetId = function->id;
            contract.signatureHash = typedIrSignatureHash(function->signature);
            contract.fixedArity = function->signature.fixedParameterCount;
            contract.lifetimeVersion = 1;
            state->exportContracts.emplace(declaration->funcName, std::move(contract));
        }
        for (const auto& declaration : frontend.module.syntax->decls) {
            if (declaration->kind != StmtKind::FuncDecl)
                continue;
            const auto function = std::find_if(
                ir.module.functions.begin(), ir.module.functions.end(), [&](const auto& item) {
                    return item.name == declaration->funcName;
                });
            const auto global = std::find_if(
                ir.module.globals.begin(), ir.module.globals.end(), [&](const auto& item) {
                    return item.name == declaration->funcName;
                });
            if (function == ir.module.functions.end())
                return rejected("ARP-HYBRID-FUNCTION-GLOBAL-CONTRACT");
            // Function declarations have direct symbolic bindings in current
            // IR. Only an explicit global slot needs a publication update.
            if (global == ir.module.globals.end())
                continue;
            state->functionGlobals.emplace_back(
                static_cast<std::size_t>(global->slot), function->id);
        }
        for (std::size_t i = 0; i < module->functionCount; ++i) {
            const auto& entry = module->functions[i];
            if (entry.routeSlot >= state->baselineIds.size()
                || state->baselineIds[entry.routeSlot] != entry.functionId)
                return rejected("ARP-HYBRID-BASELINE-SLOT-IDENTITY");
        }
        std::shared_ptr<const Generation> generation;
        const auto prepared = state->prepare(request, generation);
        if (!prepared.ok())
            return prepared;
        state->baselineContract = generation->contract;
        state->baselineBound = true;
        state->current = std::move(generation);
        state_ = std::move(state);
        return ScriptResult::success();
    } catch (const std::bad_alloc&) {
        return ScriptResult::failure(
            ScriptDiagnosticCode::ResourceLimitExceeded, "ARP-HYBRID-BIND-MEMORY-BUDGET");
    }
}

ScriptResult ScriptHybridSession::preparePatch(
    const ScriptInterpreterBuildRequest& request, PreparedPatch& output)
{
    if (!state_ || !state_->onOwner())
        return rejected("ARP-HYBRID-NOT-BOUND-OR-THREAD");
    PreparedPatch candidate;
    candidate.owner_ = state_;
    candidate.expectedVersion_ = state_->current->version;
    candidate.expectedInitialized_ = state_->globals->initialized;
    const auto prepared = state_->prepare(request, candidate.generation_);
    if (prepared.ok()) {
        try {
            core::CpuMemoryQuotaScope scope(state_->quota);
            if (state_->globals->initialized)
                for (const auto& [slot, id] : state_->functionGlobals) {
                    const auto index = candidate.generation_->find(id);
                    ScriptClosure closure{candidate.generation_->slots[index].programIndex, {}};
                    Value replacement{std::move(closure)};
                    State::retainValue(candidate.generation_, replacement, false);
                    candidate.globals_.push_back(
                        {slot, state_->globals->values[slot], std::move(replacement)});
                }
            output = std::move(candidate);
        } catch (const std::bad_alloc&) {
            core::CpuMemoryQuotaScope diagnostics(nullptr);
            return ScriptResult::failure(
                ScriptDiagnosticCode::ResourceLimitExceeded, "ARP-HYBRID-PREPARE-BINDING-BUDGET");
        }
    }
    return prepared;
}

ScriptResult ScriptHybridSession::validatePublication(const PreparedPatch& patch) const
{
    if (!state_ || !state_->onOwner() || State::chainActive || patch.owner_.lock() != state_
        || !patch.generation_ || patch.expectedVersion_ != state_->current->version
        || patch.expectedInitialized_ != state_->globals->initialized)
        return rejected("ARP-HYBRID-STALE-FOREIGN-OR-ACTIVE-PUBLICATION");
    if (state_->quota->liveBytes() > state_->options.maxMemoryBytes)
        return rejected("ARP-HYBRID-PUBLISH-MEMORY-BUDGET");
    for (const auto& binding : patch.globals_)
        if (binding.slot >= state_->globals->values.size()
            || state_->globals->values[binding.slot].storageIdentity()
                != binding.expected.storageIdentity())
            return rejected("ARP-HYBRID-GLOBAL-BINDING-CHANGED");
    return ScriptResult::success();
}

ScriptResult ScriptHybridSession::publishPatch(const PreparedPatch& patch)
{
    const auto valid = validatePublication(patch);
    if (!valid.ok())
        return valid;
    for (const auto& binding : patch.globals_)
        state_->globals->values[binding.slot] = binding.replacement;
    state_->current = patch.generation_;
    return ScriptResult::success();
}

Value ScriptHybridSession::invoke(
    std::string_view id, const Value* args, std::size_t count, VmError* error)
{
    if (error)
        *error = {};
    if (!state_ || !state_->onOwner())
        return fail(
            error, ScriptDiagnosticCode::HybridPlanInvalid, "ARP-HYBRID-NOT-BOUND-OR-THREAD");
    try {
        core::CpuMemoryQuotaScope quotaScope(state_->quota);
        auto budget = state_->execution();
        auto generation = state_->executionGeneration(budget);
        auto result = state_->invokeSlot(generation,
            generation->find(id),
            args,
            count,
            nullptr,
            budget,
            State::chainActive && State::chainActive->interpreterOnly,
            error);
        if (!state_->refreshCallableRoots(error))
            return makeNil();
        return result;
    } catch (const std::bad_alloc&) {
        core::CpuMemoryQuotaScope diagnostics(nullptr);
        return fail(
            error, ScriptDiagnosticCode::ResourceLimitExceeded, "ARP-HYBRID-ENTRY-MEMORY-BUDGET");
    }
}

std::shared_ptr<ModuleExports> ScriptHybridSession::exportModule()
{
    if (!state_ || !state_->onOwner())
        return {};
    if (auto retained = state_->exports.lock())
        return retained;
    core::CpuMemoryQuotaScope scope(state_->quota);
    auto exports = core::makeShared<ModuleExports>();
    exports->moduleVersion = state_->nativeModule->moduleVersion;
    exports->exportContractHash = state_->baselineContract.compatibilityHash;
    exports->reflectionRegistryHash = state_->nativeModule->reflectionRegistryHash;
    exports->hybridOwner = state_;
    auto binding = core::makeShared<State::ExportBinding>();
    binding->owner = state_;
    for (const auto& [name, metadata] : state_->exportContracts) {
        auto contract = metadata;
        const auto* function = state_->baselineContract.find(contract.targetId);
        if (!function)
            return {};
        contract.maySuspend = function->interpreterChain;
        const auto index = state_->current->find(contract.targetId);
        contract.generatorBridge = state_->current->program.program()
                                       .functions[state_->current->slots[index].programIndex]
                                       .isGenerator;
        ScriptClosure closure;
        closure.route.generation = binding;
        closure.route.functionId = contract.targetId;
        closure.route.invoke = &State::routedExport;
        closure.route.invokeInterpreter = &State::interpretedExport;
        exports->symbols.emplace(name, makeScriptClosure(std::move(closure)));
        exports->scriptFunctionContracts.emplace(name, std::move(contract));
    }
    state_->exports = exports;
    return exports;
}

bool ScriptHybridSession::hasFunction(std::string_view id) const
{
    return state_ && state_->onOwner()
        && state_->current->find(id) != state_->current->slots.size();
}

core::pmr::Vector<HybridFunctionPlan> ScriptHybridSession::executionPlan() const
{
    core::pmr::Vector<HybridFunctionPlan> result;
    if (state_ && state_->onOwner())
        for (const auto& slot : state_->current->slots)
            result.push_back(slot.plan);
    return result;
}

std::uint64_t ScriptHybridSession::version() const noexcept
{
    return state_ && state_->onOwner() ? state_->current->version : 0;
}

std::size_t ScriptHybridSession::retainedVersions() const
{
    if (!state_ || !state_->onOwner())
        return 0;
    return std::count_if(
        state_->generations.begin(), state_->generations.end(), [](const auto& weak) {
            return !weak.expired();
        });
}

core::pmr::Vector<std::uint64_t> ScriptHybridSession::retainedVersionIds() const
{
    core::pmr::Vector<std::uint64_t> result;
    if (state_ && state_->onOwner())
        for (const auto& weak : state_->generations)
            if (const auto code = weak.lock())
                result.push_back(code->version);
    std::sort(result.begin(), result.end());
    return result;
}

std::uint64_t ScriptHybridSession::nativeInvocations() const noexcept
{
    return state_ && state_->onOwner() ? state_->nativeCount : 0;
}

std::uint64_t ScriptHybridSession::interpreterInvocations() const noexcept
{
    return state_ && state_->onOwner() ? state_->interpreterCount : 0;
}

std::uint64_t ScriptHybridSession::memoryBytes() const noexcept
{
    return state_ && state_->onOwner() ? state_->quota->liveBytes() : 0;
}

std::uint64_t ScriptHybridSession::lastSuspendedCall() const noexcept
{
    return state_ && state_->onOwner() ? state_->lastPending : 0;
}

ScriptResult ScriptHybridSession::cancelSuspended(std::uint64_t id)
{
    if (!state_ || !state_->onOwner() || state_->active)
        return rejected("ARP-HYBRID-CANCEL-OWNER");
    const auto found =
        std::find_if(state_->pending.begin(), state_->pending.end(), [id](const auto& pending) {
            return pending.id == id;
        });
    if (found == state_->pending.end())
        return rejected("ARP-HYBRID-CANCEL-UNKNOWN");
    // Retire this script continuation only. A host await operation's separate
    // cancellation protocol is never inferred or invoked as a side effect.
    state_->pending.erase(found);
    return ScriptResult::success();
}

Value ScriptHybridSession::resumeSuspended(std::uint64_t id, VmError* error)
{
    VmError local;
    if (!error)
        error = &local;
    *error = {};
    if (!state_ || !state_->onOwner() || state_->active)
        return fail(error, ScriptDiagnosticCode::HybridPlanInvalid, "ARP-HYBRID-RESUME-OWNER");
    const auto found =
        std::find_if(state_->pending.begin(), state_->pending.end(), [id](const auto& pending) {
            return pending.id == id;
        });
    if (found == state_->pending.end())
        return fail(error, ScriptDiagnosticCode::HybridPlanInvalid, "ARP-HYBRID-RESUME-UNKNOWN");
    try {
        core::CpuMemoryQuotaScope quotaScope(state_->quota);
        // Host reentry can append a new continuation and reallocate pending.
        // Pin the target before user code; reacquire its index afterwards.
        const auto target = *found;
        State::Activation activation(*state_, target.generation, target.budget, true);
        auto result = target.vm->resume(target.generation->program.program(), error);
        if (!target.vm->checkpointRetainedValues(*error))
            return makeNil();
        if (!target.vm->suspended()) {
            const auto retired = std::find_if(
                state_->pending.begin(), state_->pending.end(), [id](const auto& pending) {
                    return pending.id == id;
                });
            if (retired != state_->pending.end())
                state_->pending.erase(retired);
        }
        return result;
    } catch (const std::bad_alloc&) {
        core::CpuMemoryQuotaScope diagnostics(nullptr);
        return fail(
            error, ScriptDiagnosticCode::ResourceLimitExceeded, "ARP-HYBRID-RESUME-MEMORY-BUDGET");
    }
}

} // namespace arp::script
