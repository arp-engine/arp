#pragma once
#include "core/hash/sha256.h"
#include "script/hybrid/hybrid_session.h"
#include "script/interpreter/pipeline.h"
#include "script/interpreter/vm.h"

namespace arp::script {
// Per-world stateful execution. Uses the canonical module/value ABI.
class ScriptSession final {
    struct NativeBindings final {
        struct BoundFunction {
            reflection::function function;
            ReflectionCallableContract contract;
            core::pmr::String moduleId;
            const reflection::class_info* owner = nullptr;
            const ModuleExports* module = nullptr;
        };

        struct BoundScript {
            ScriptFunctionContract contract;
            Value callable;
            core::pmr::String moduleId;
            const ModuleExports* module = nullptr;
        };

        core::pmr::Map<core::pmr::String, BoundScript> scripts_;
        core::pmr::Map<core::StringView, BoundFunction> bound_;
        core::pmr::UnorderedMap<const ModuleExports*, std::shared_ptr<const ModuleExports>>
            modules_;
        AotExecutionBudgetV5 budget_;
        core::pmr::String diagnostic_;
        ScriptValueMemoryDescriptorFn descriptor_ = nullptr;
        void* descriptorContext_ = nullptr;

        static bool describe(
            void* context, const Value& value, ScriptValueMemoryDescriptor& out) noexcept
        {
            const auto* type = exactValuePayload<ReflectedTypeBinding>(value);
            if (type && type->classInfo) {
                out.allocationIdentity = type->classInfo;
                out.retainedBytes = 0;
                return true;
            }
            const auto& bindings = *static_cast<NativeBindings*>(context);
            if (const auto* module = exactValuePayload<ModuleObject>(value); module
                && module->exports
                && bindings.modules_.find(module->exports.get()) != bindings.modules_.end()) {
                // The accountant already visits the Value carrier. The export
                // table has its own owner and is not part of this instance's globals.
                out.allocationIdentity = module->exports.get();
                return true;
            }
            return bindings.descriptor_
                && bindings.descriptor_(bindings.descriptorContext_, value, out);
        }

        bool prepare(const AotModuleDescriptorV5& module, ModuleRegistry& registry)
        {
            for (std::uint32_t i = 0; i < module.pluginDependencyCount; ++i) {
                VmError dependencyError;
                if (!registry.resolveAotPluginDependency(
                        module.pluginDependencies[i], &dependencyError)) {
                    diagnostic_ = dependencyError.message;
                    return false;
                }
                auto exports = registry.loadModule(module.pluginDependencies[i].moduleId);
                if (!exports) {
                    diagnostic_ = "ARP-SCRIPT-SERVICE-MODULE-MISSING";
                    return false;
                }
                modules_.try_emplace(exports.get(), exports);
                for (const auto& [name, contract] : exports->scriptFunctionContracts) {
                    const auto value = exports->symbols.find(name);
                    if (!contract.nativeBindingValid() || value == exports->symbols.end()
                        || !value->second.is<ScriptClosure>()
                        || !value->second.ptr<ScriptClosure>()->route.invoke
                        || !scripts_
                            .emplace(contract.bindingId,
                                BoundScript{contract,
                                    value->second,
                                    module.pluginDependencies[i].moduleId,
                                    exports.get()})
                            .second) {
                        diagnostic_ = "ARP-SCRIPT-SOURCE-BINDING-CONTRACT";
                        return false;
                    }
                }
                for (const auto& e : exports->reflectionCallableContracts) {
                    std::optional<reflection::function> function;
                    const reflection::class_info* owner = nullptr;
                    auto value = exports->symbols.find(e.first);
                    const auto modulePrefix =
                        core::pmr::String(module.pluginDependencies[i].moduleId) + ".";
                    if (value == exports->symbols.end()
                        && e.first.compare(0, modulePrefix.size(), modulePrefix) == 0)
                        value = exports->symbols.find(e.first.substr(modulePrefix.size()));
                    if (value != exports->symbols.end() && value->second.is<reflection::function>())
                        function = value->second.cast<reflection::function>();
                    else if (exports->reflectionRegistration)
                        for (const auto& type : exports->reflectionRegistration->types()) {
                            const auto prefix =
                                core::pmr::String(module.pluginDependencies[i].moduleId) + "."
                                + type.name + ".";
                            if (e.first.compare(0, prefix.size(), prefix) != 0)
                                continue;
                            const auto member =
                                type.classInfo->get_field(e.first.substr(prefix.size()));
                            if (member.is<reflection::function>()) {
                                function = member.cast<reflection::function>();
                                owner = type.classInfo;
                                break;
                            }
                        }
                    if (!function || function->identity() != e.second.functionIdentity) {
                        diagnostic_ = "ARP-SCRIPT-SERVICE-CONTRACT";
                        return false;
                    }
                    if (!bound_
                            .emplace(core::StringView(e.second.bindingId),
                                BoundFunction{*function,
                                    e.second,
                                    module.pluginDependencies[i].moduleId,
                                    owner,
                                    exports.get()})
                            .second) {
                        diagnostic_ = "ARP-SCRIPT-BINDING-DUPLICATE";
                        return false;
                    }
                }
            }
            budget_ = module.budget;
            return true;
        }

        static bool matchesModule(
            const Value& receiver, core::StringView moduleId, const ModuleExports* exports)
        {
            if (const auto* native = exactValuePayload<DirectNativeModuleReferenceV5>(receiver))
                return native->moduleId == moduleId;
            if (const auto* interpreted = exactValuePayload<ModuleObject>(receiver))
                return interpreted->exports && interpreted->exports.get() == exports;
            return false;
        }

        static constexpr DirectNativeBoundCallV5 call = [](void* p,
                                                            const char* binding,
                                                            const char* target,
                                                            const Value* receiver,
                                                            const Value* args,
                                                            std::size_t count,
                                                            Value* result,
                                                            VmError* error) {
            auto& self = *static_cast<NativeBindings*>(p);
            const auto source = self.scripts_.find(core::pmr::String(binding));
            if (source != self.scripts_.end()) {
                const auto& bound = source->second;
                const bool validReceiver = !receiver
                    || matchesModule(*receiver, bound.moduleId, bound.module)
                    || receiver->storageIdentity() == bound.callable.storageIdentity();
                if (!validReceiver || bound.contract.targetId != target
                    || bound.contract.fixedArity != int(count)
                    || count > self.budget_.maxCallArguments || bound.contract.maySuspend) {
                    error->code = ScriptDiagnosticCode::AotModuleUnavailable;
                    error->message = "ARP-SCRIPT-SOURCE-CALL-CONTRACT";
                    return false;
                }
                const auto route = bound.callable.ptr<ScriptClosure>()->route;
                *result = route.invoke(
                    route.generation, route.functionId, args, count, nullptr, false, error);
                return error->code == ScriptDiagnosticCode::None;
            }
            auto found = self.bound_.find(core::StringView(binding));
            const char* reason = nullptr;
            if (found == self.bound_.end())
                reason = "missing-binding";
            else if (found->second.contract.targetId != target)
                reason = "target";
            else if (found->second.contract.fixedArity != int(count)
                || count > self.budget_.maxCallArguments)
                reason = "arity";
            else if (receiver) {
                // DirectNative preserves an imported module operand for statically
                // proven calls; dynamic reflective calls carry the function itself.
                if (receiver->is<DirectNativeModuleReferenceV5>() || receiver->is<ModuleObject>()) {
                    if (!matchesModule(*receiver, found->second.moduleId, found->second.module))
                        reason = "module-identity";
                } else if (found->second.owner) {
                    if (receiver->is_native_reference() && !receiver->native_reference_alive())
                        reason = "stale-receiver";
                    else if (!receiver->class_()
                        || (!found->second.owner->is_base_of(receiver->class_())
                            && found->second.owner != receiver->class_()))
                        reason = "receiver-type";
                } else if (!receiver->is<reflection::function>()
                    || receiver->cast<reflection::function>().identity()
                        != found->second.function.identity())
                    reason = "callable-identity";
            }
            if (reason) {
                error->code = ScriptDiagnosticCode::AotModuleUnavailable;
                error->message = core::pmr::String("ARP-SCRIPT-BOUND-CALL-CONTRACT: ") + binding
                    + " / " + reason;
                return false;
            }
            // A reflected method can synchronously attach another script component.
            // Each call owns its argument view so reentry cannot overwrite it.
            core::pmr::Vector<Value> callArguments;
            if (count)
                callArguments.assign(args, args + count);
            try {
                *result = found->second.function.call_v(
                    found->second.owner && receiver ? *receiver : makeNil(), callArguments);
                return true;
            } catch (const std::exception& e) {
                error->code = ScriptDiagnosticCode::HostError;
                error->message = e.what();
                return false;
            }
        };
        static constexpr DirectNativeModuleExportV5 exports =
            [](void* p, const char* m, const char* name, Value* result, VmError* error) {
                auto* value = static_cast<ModuleRegistry*>(p)->findExport(m, name);
                if (!value) {
                    error->code = ScriptDiagnosticCode::AotModuleUnavailable;
                    error->message = "ARP-SCRIPT-MODULE-EXPORT-MISSING";
                    return false;
                }
                *result = *value;
                return true;
            };
    };

public:
    bool bindNative(const AotPackageDescriptorV5& package,
        const char* module,
        ModuleRegistry& registry,
        const core::pmr::String& source)
    {
        registry_ = &registry;
        nativeRegistry_.setPluginDependencyResolver(
            &resolveAotPluginDependencyFromModuleRegistry, &registry);
        auto registered = nativeRegistry_.registerPackage(package);
        if (!registered.ok()) {
            diagnostic_ = registered.diagnostic().message;
            return false;
        }
        ScriptAotModuleInstanceV5 instance;
        auto created = createAotOnlyModuleInstanceV5(
            nativeRegistry_, package.packageIdentity, module, instance);
        if (!created.ok()) {
            diagnostic_ = created.diagnostic().message;
            return false;
        }
        if (instance.module->sourceHash != core::Sha256::hexDigest(core::StringView(source))) {
            diagnostic_ = "ARP-SCRIPT-AOT-SOURCE-MISMATCH";
            return false;
        }
        auto configured =
            configureAotOnlyModuleExportV5(instance, NativeBindings::exports, &registry);
        if (!configured.ok()) {
            diagnostic_ = configured.diagnostic().message;
            return false;
        }
        if (!bindings_->prepare(*instance.module, registry)) {
            diagnostic_ = bindings_->diagnostic_;
            return false;
        }
        budget_ = instance.module->budget;
        auto bound = configureAotOnlyBoundCallV5(instance, NativeBindings::call, bindings_.get());
        if (!bound.ok()) {
            diagnostic_ = bound.diagnostic().message;
            return false;
        }
        nativeModule_ = core::pmr::String("arp-fn:") + module + "/";
        native_ = core::makeUnique<DirectNativeDispatcherV5>(std::move(instance));
        native_->setValueMemoryDescriptor(
            [](void* context, const Value& value, ScriptValueMemoryDescriptor& out) noexcept {
                // This exact carrier borrows process-owned reflection metadata.
                // Its core carrier bytes are already charged by the accountant.
                const auto* type = exactValuePayload<ReflectedTypeBinding>(value);
                if (!type || !type->classInfo) {
                    auto& self = *static_cast<ScriptSession*>(context);
                    return self.descriptor_
                        && self.descriptor_(self.descriptorContext_, value, out);
                }
                out.allocationIdentity = type->classInfo;
                out.retainedBytes = 0;
                return true;
            },
            this);
        return true;
    }

    bool bindHybrid(const ScriptAotPackageRegistry& artifacts,
        const char* packageIdentity,
        const core::pmr::String& module,
        ModuleRegistry& registry,
        const core::pmr::String& source,
        HybridSessionOptions options)
    {
        if (hybrid_ || native_ || program_.owner()) {
            diagnostic_ = "ARP-SCRIPT-SESSION-ALREADY-BOUND";
            return false;
        }
        const auto* descriptor = artifacts.findModule(packageIdentity, module.c_str());
        if (!descriptor) {
            diagnostic_ = "ARP-HYBRID-BASELINE-UNAVAILABLE";
            return false;
        }
        auto bindings = core::makeShared<NativeBindings>();
        if (!bindings->prepare(*descriptor, registry)) {
            diagnostic_ = bindings->diagnostic_;
            return false;
        }
        ScriptInterpreterBuildRequest request;
        request.source = source;
        request.filename = module + ".arp";
        request.moduleId = module;
        request.moduleRegistry = &registry;
        request.dependencyGraphHash = descriptor->dependencyGraphHash;
        request.reflectionRegistryHash = descriptor->reflectionRegistryHash;
        options.boundCall = NativeBindings::call;
        options.boundCallContext = bindings.get();
        options.moduleExport = NativeBindings::exports;
        options.moduleExportContext = &registry;
        options.callbackOwner = bindings;
        options.moduleOwner = registryOwner_;
        bindings->descriptor_ = descriptor_;
        bindings->descriptorContext_ = descriptorContext_;
        options.valueMemoryDescriptor = &NativeBindings::describe;
        options.valueMemoryDescriptorContext = bindings.get();
        auto candidate = core::makeUnique<ScriptHybridSession>();
        const auto bound = candidate->bindBaseline(artifacts, packageIdentity, request, options);
        if (!bound.ok()) {
            diagnostic_ = bound.diagnostic().message;
            return false;
        }
        hybridRequest_ = std::move(request);
        hybrid_ = std::move(candidate);
        bindings_ = std::move(bindings);
        budget_ = descriptor->budget;
        nativeModule_ = "arp-fn:" + module + "/";
        registry_ = &registry;
        return true;
    }

    bool prepareHybridPatch(
        const core::pmr::String& source, ScriptHybridSession::PreparedPatch& patch)
    {
        if (!hybrid_) {
            diagnostic_ = "ARP-HYBRID-NOT-CONFIGURED";
            return false;
        }
        auto request = hybridRequest_;
        request.source = source;
        const auto result = hybrid_->preparePatch(request, patch);
        if (!result.ok())
            diagnostic_ = result.diagnostic().message;
        return result.ok();
    }

    bool publishHybridPatch(const ScriptHybridSession::PreparedPatch& patch)
    {
        if (!hybrid_) {
            diagnostic_ = "ARP-HYBRID-NOT-CONFIGURED";
            return false;
        }
        const auto result = hybrid_->publishPatch(patch);
        if (!result.ok())
            diagnostic_ = result.diagnostic().message;
        return result.ok();
    }

    bool resumeHybridSuspended(std::uint64_t call, Value& result)
    {
        if (!hybrid_) {
            diagnostic_ = "ARP-HYBRID-NOT-CONFIGURED";
            return false;
        }
        VmError error;
        result = hybrid_->resumeSuspended(call, &error);
        if (error.code != ScriptDiagnosticCode::None)
            diagnostic_ = error.message + "\n" + error.traceback;
        return error.code == ScriptDiagnosticCode::None;
    }

    bool validateHybridPublication(const ScriptHybridSession::PreparedPatch& patch) const
    {
        return hybrid_ && hybrid_->validatePublication(patch).ok();
    }

    const ScriptHybridSession* hybrid() const noexcept { return hybrid_.get(); }

    core::SharedPtr<const reflection::InstanceFieldLayout> interpreterFieldLayout(
        const core::pmr::String& className) const noexcept
    {
        return native_ || hybrid_ ? nullptr : program_.fieldLayout(className);
    }

    std::shared_ptr<ModuleExports> exportHybridModule()
    {
        return hybrid_ ? hybrid_->exportModule() : nullptr;
    }

    bool build(const core::pmr::String& source,
        const core::pmr::String& module,
        ModuleRegistry& registry,
        const core::pmr::Vector<core::pmr::String>& dependencies,
        AotExecutionBudgetV5 budget,
        const char* entry = "create")
    {
        ScriptInterpreterBuildRequest request;
        request.source = source;
        request.filename = module + ".arp";
        request.moduleId = module;
        request.moduleRegistry = &registry;
        if (entry && *entry)
            request.entryFunctionId = "arp-fn:" + module + "/" + entry;
        if (!budget.instructionLimit || !budget.recursionLimit || !budget.maxContainerValues
            || !budget.maxCallArguments) {
            diagnostic_ = "ARP-SCRIPT-EXECUTION-BUDGET";
            return false;
        }
        budget_ = budget;
        core::pmr::String contract, graph;
        for (const auto& name : dependencies) {
            auto exports = registry.loadModule(name);
            if (!exports) {
                diagnostic_ = "ARP-SCRIPT-DEPENDENCY-MISSING";
                return false;
            }
            char version[32];
            std::snprintf(version, sizeof(version), "%u", exports->moduleVersion);
            graph += name + ":" + version + ";";
            contract += exports->exportContractHash + exports->reflectionRegistryHash;
        }
        request.dependencyGraphHash = core::Sha256::hexDigest(core::StringView(graph));
        request.reflectionRegistryHash = core::Sha256::hexDigest(core::StringView(contract));
        built_ = ScriptInterpreterPipeline::build(request);
        registry_ = &registry;
        vm_.setModuleRegistry(&registry);
        if (!built_.ok()) {
            diagnostic_ = built_.error.message;
            char location[64];
            std::snprintf(
                location, sizeof(location), " (%d:%d)", built_.error.line, built_.error.column);
            diagnostic_ += location;
            return false;
        }
        vm_.setInstructionBudget(budget_.instructionLimit);
        vm_.setRecursionLimit(budget_.recursionLimit);
        vm_.setMaxContainerValues(budget_.maxContainerValues);
        vm_.setMaxCallArguments(budget_.maxCallArguments);
        vm_.setMaxFrameValues(budget_.maxFrameValues);
        vm_.setMemoryQuota(core::makeShared<core::CpuMemoryQuota>(budget_.maxMemoryBytes));
        auto validated = ValidatedInterpreterProgram::create(built_.program, program_);
        if (!validated.ok()) {
            diagnostic_ = validated.diagnostic().message;
            return false;
        }
        vm_.bindProgram(program_);
        return true;
    }

    bool call(const char* function, const core::pmr::Vector<Value>& arguments, Value& result)
    {
        vm_.setInstructionBudget(budget_.instructionLimit);
        VmError error;
        if (hybrid_)
            result = hybrid_->invoke(
                nativeModule_ + function, arguments.data(), arguments.size(), &error);
        else if (native_) {
            native_->clearTelemetry();
            result = native_->invoke(
                (nativeModule_ + function).c_str(), arguments.data(), arguments.size(), &error);
        } else
            result = vm_.runFunctionByName(
                program_.program(), core::pmr::String(function), arguments, &error);
        if (error.code != ScriptDiagnosticCode::None) {
            diagnostic_ =
                core::pmr::String(function) + ": " + error.message + "\n" + error.traceback;
            return false;
        }
        return true;
    }

    void setValueMemoryDescriptor(ScriptValueMemoryDescriptorFn descriptor, void* context)
    {
        descriptor_ = descriptor;
        descriptorContext_ = context;
    }

    void retainModules(core::SharedPtr<ModuleRegistry> modules)
    {
        registryOwner_ = std::move(modules);
    }

    const auto& diagnostic() const { return diagnostic_; }

    const auto& typedIr() const { return built_.typedIr; }

    struct Entry {
        core::pmr::String id;
        int index = -1;
    };

    bool resolve(const core::pmr::String& id, Entry& entry) const
    {
        entry.id = id;
        entry.index = -1;
        if (hybrid_)
            return hybrid_->hasFunction(id);
        if (native_)
            return native_->hasFunction(id.c_str());
        const auto found = program_.program().functionIdIndex.find(id);
        if (found == program_.program().functionIdIndex.end())
            return false;
        entry.index = found->second;
        return true;
    }

    bool invoke(const Entry& entry, const core::pmr::Vector<Value>& arguments, Value& result)
    {
        return invokeEntry(entry, arguments, &result);
    }

    bool invokeProcedure(const Entry& entry, const core::pmr::Vector<Value>& arguments)
    {
        return invokeEntry(entry, arguments, nullptr);
    }

private:
    bool invokeEntry(const Entry& entry, const core::pmr::Vector<Value>& arguments, Value* output)
    {
        vm_.setInstructionBudget(budget_.instructionLimit);
        VmError error;
        if (!output && !hybrid_ && !native_) {
            vm_.runProcedure(program_.program(), entry.index, arguments, error);
        } else {
            Value ignored = Value::undefined();
            auto& result = output ? *output : ignored;
            if (hybrid_)
                result = hybrid_->invoke(entry.id, arguments.data(), arguments.size(), &error);
            else if (native_) {
                native_->clearTelemetry();
                result =
                    native_->invoke(entry.id.c_str(), arguments.data(), arguments.size(), &error);
            } else
                result = vm_.runFunction(program_.program(), entry.index, arguments, &error);
        }
        if (error.code != ScriptDiagnosticCode::None) {
            diagnostic_ = entry.id + ": " + error.message + "\n" + error.traceback;
            return false;
        }
        return true;
    }

    ScriptValueMemoryDescriptorFn descriptor_ = nullptr;
    void* descriptorContext_ = nullptr;
    AotExecutionBudgetV5 budget_;
    ScriptInterpreterBuildResult built_;
    Vm vm_;
    ModuleRegistry* registry_ = nullptr;
    core::pmr::String diagnostic_;
    ValidatedInterpreterProgram program_;
    core::SharedPtr<ModuleRegistry> registryOwner_;
    ScriptAotPackageRegistry nativeRegistry_;
    core::UniquePtr<DirectNativeDispatcherV5> native_;
    core::pmr::String nativeModule_;

    core::SharedPtr<NativeBindings> bindings_ = core::makeShared<NativeBindings>();
    core::UniquePtr<ScriptHybridSession> hybrid_;
    ScriptInterpreterBuildRequest hybridRequest_;
};
} // namespace arp::script
