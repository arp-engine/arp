#pragma once

// ArpScript: public evaluation API.
//
// Phase 1 entry points: run a hand-built Program, or run a specific function
// by index/name with arguments. Source-text compilation (compileSource) is
// added in later phases once the lexer/parser/sema/compiler are in place.

#include "core/memory/cpu_allocator.h"
#include "script/interpreter/bytecode.h"
#include "script/interpreter/vm.h"
#include "script/runtime/diagnostics.h"
#include "script/runtime/value.h"

namespace arp::script {

struct EvalResult {
    Value value;
    VmError error;

    bool ok() const
    {
        return error.code == ScriptDiagnosticCode::None
            || error.code == ScriptDiagnosticCode::Suspended;
    }

    bool suspended() const { return error.code == ScriptDiagnosticCode::Suspended; }
};

// Run a program's entry function. A module registry is optional for programs
// that contain LoadModule or module member access instructions.
ARP_API EvalResult runProgram(const Program& program, ModuleRegistry* moduleRegistry = nullptr);

// Run a specific function by index with arguments.
ARP_API EvalResult runFunction(const Program& program,
    int funcIndex,
    const arp::core::pmr::Vector<Value>& args,
    ModuleRegistry* moduleRegistry = nullptr);

// Run a specific function by name with arguments.
ARP_API EvalResult runFunctionByName(const Program& program,
    core::pmr::String name,
    const arp::core::pmr::Vector<Value>& args,
    ModuleRegistry* moduleRegistry = nullptr);

// Compiled tooling modules retain one private validated snapshot. Each call
// still owns a fresh VM/global graph, while internal calls can consume its
// stack proofs and immutable execution plans.
ARP_API EvalResult runFunction(const ValidatedInterpreterProgram& program,
    int funcIndex,
    const arp::core::pmr::Vector<Value>& args,
    ModuleRegistry* moduleRegistry = nullptr);
ARP_API EvalResult runFunctionByName(const ValidatedInterpreterProgram& program,
    core::pmr::String name,
    const arp::core::pmr::Vector<Value>& args,
    ModuleRegistry* moduleRegistry = nullptr);

// Explicit opt-in; legacy overloads preserve their ABI and execution path.
ARP_API EvalResult runFunction(const ValidatedInterpreterProgram& program,
    int funcIndex,
    const core::pmr::Vector<Value>& args,
    ModuleRegistry* moduleRegistry,
    std::shared_ptr<const ScriptInvocationAudit> audit);
ARP_API EvalResult runFunctionByName(const ValidatedInterpreterProgram& program,
    core::pmr::String name,
    const core::pmr::Vector<Value>& args,
    ModuleRegistry* moduleRegistry,
    std::shared_ptr<const ScriptInvocationAudit> audit);

// A physical execution owner is explicit and independent of audit identity.
// Value/Program payloads and exported canonical snapshots retain their own owners.
ARP_API EvalResult runFunction(const ValidatedInterpreterProgram& program,
    int funcIndex,
    const core::pmr::Vector<Value>& args,
    ModuleRegistry* moduleRegistry,
    std::shared_ptr<const ScriptInvocationAudit> audit,
    core::storage::Storage executionStorage);
ARP_API EvalResult runFunctionByName(const ValidatedInterpreterProgram& program,
    core::pmr::String name,
    const core::pmr::Vector<Value>& args,
    ModuleRegistry* moduleRegistry,
    std::shared_ptr<const ScriptInvocationAudit> audit,
    core::storage::Storage executionStorage);

} // namespace arp::script
