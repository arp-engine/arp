#include "script/hybrid/hybrid_contract.h"

#include "core/hash/sha256.h"
#include "core/text/number_format.h"

#include <algorithm>

namespace arp::script {
namespace {

// Length-delimited canonical fields prevent ambiguous concatenation. Only
// semantic values are serialized: source positions and vector indices are absent.
class ContractWriter final {
public:
    void field(core::StringView value)
    {
        core::appendUnsigned(bytes_, value.size());
        bytes_ += ':';
        bytes_.append(value.data(), value.size());
    }

    void number(std::int64_t value)
    {
        core::pmr::String text;
        core::appendUnsigned(text, value);
        field(text);
    }

    void type(const TypePtr& value)
    {
        number(value != nullptr);
        if (!value)
            return;
        number(static_cast<int>(value->kind));
        field(value->name);
        type(value->elem);
        type(value->key);
        type(value->value);
        number(value->params.size());
        for (const auto& parameter : value->params)
            type(parameter);
        type(value->result);
        number(value->isVariadic);
        number(value->hasDefaultParams);
        number(value->requiredParams);
        number(value->isGenerator);
    }

    core::pmr::String hash() const { return core::Sha256::hexDigest(bytes_); }

private:
    core::pmr::String bytes_ = "arp.script.hybrid.contract/1";
};

ScriptResult invalid(const char* message)
{
    return ScriptResult::failure(
        ScriptDiagnosticCode::HybridPolicyRejected, core::pmr::String(message));
}

void functionShape(ContractWriter& writer, const TypedIrFunction& function)
{
    writer.field(function.id);
    writer.field(typedIrSignatureHash(function.signature));
    writer.number(function.captureCount);
    writer.number(function.isGenerator);
    for (const auto& local : function.locals)
        if (local.kind == TypedIrLocalKind::Capture) {
            writer.field(local.name);
            writer.number(local.slot);
            writer.number(static_cast<int>(local.type.kind));
            writer.number(local.type.nullable);
            writer.field(local.type.className);
        }
}

core::pmr::String implementation(const TypedIrFunction& function)
{
    ContractWriter writer;
    functionShape(writer, function);
    writer.number(function.localCount);
    writer.number(function.maxStack);
    writer.number(function.effectFlags);
    writer.number(function.hasYieldFrom);
    writer.number(function.blocks.size());
    for (const auto& block : function.blocks) {
        // Branch offsets refer to operations, never function-vector positions.
        writer.number(block.operations.size());
        for (const auto& op : block.operations) {
            const auto fields = typedIrOperationDescriptor(op.opcode).operandFields;
            const auto has = [fields](TypedIrOperandField field) {
                return (fields & static_cast<std::uint16_t>(field)) != 0u;
            };
            writer.number(static_cast<int>(op.opcode));
            // Function targets use stable IDs. `a` may be an incidental lowered
            // function index in a producer and must not affect this identity.
            if ((has(TypedIrOperandField::A) || has(TypedIrOperandField::BranchTarget))
                && !has(TypedIrOperandField::FunctionTargetId))
                writer.number(op.a);
            if (has(TypedIrOperandField::B))
                writer.number(op.b);
            if (has(TypedIrOperandField::I64))
                writer.number(op.i64);
            if (has(TypedIrOperandField::Text))
                writer.field(op.text);
            writer.field(op.targetId);
            writer.field(op.callableBindingId);
            writer.field(op.closureTargetFunctionId);
            writer.number(op.closureCaptureCount);
            writer.number(op.effectFlags);
            writer.number(op.delegatedGeneratorRange);
            writer.number(op.checkedCallableSignature.has_value());
            if (op.checkedCallableSignature)
                writer.field(typedIrSignatureHash(*op.checkedCallableSignature));
        }
    }
    writer.number(function.exceptionRegions.size());
    for (const auto& region : function.exceptionRegions) {
        writer.number(region.startOperation);
        writer.number(region.endOperation);
        writer.number(region.handlerOperation);
        writer.field(region.catchType);
    }
    writer.number(function.delegationSites.size());
    for (const auto& site : function.delegationSites) {
        writer.number(site.sourcePc);
        writer.number(site.initPc);
        writer.number(site.rangePc);
        writer.number(site.branchPc);
        writer.number(site.loadPc);
        writer.number(site.yieldPc);
        writer.number(site.backEdgePc);
        writer.number(site.exitPc);
        writer.number(site.sourceSlot);
        writer.number(site.indexSlot);
        writer.number(site.valueSlot);
    }
    return writer.hash();
}

void declarationShape(ContractWriter& writer, const Stmt& statement)
{
    writer.number(static_cast<int>(statement.kind));
    if (statement.kind == StmtKind::ClassDecl) {
        writer.field(statement.className);
        writer.field(statement.baseClassName);
        for (const auto& field : statement.fields) {
            writer.field(field.name);
            writer.type(field.type);
        }
        for (const auto& method : statement.methods)
            declarationShape(writer, *method);
    } else if (statement.kind == StmtKind::FuncDecl) {
        writer.field(statement.funcName);
        for (const auto& type : statement.paramTypes)
            writer.type(type);
        writer.type(statement.retType);
    } else if (statement.kind == StmtKind::VarDecl) {
        writer.field(statement.varName);
        writer.type(statement.varType);
        writer.number(statement.isConst);
    }
}

} // namespace

const HybridFunctionContract* HybridModuleContract::find(core::StringView id) const
{
    const auto found = std::lower_bound(
        functions.begin(), functions.end(), id, [](const auto& value, core::StringView key) {
            return value.id < key;
        });
    return found != functions.end() && found->id == id ? &*found : nullptr;
}

ScriptResult HybridModuleContract::build(
    const ScriptTypedModule& source, const TypedIrModule& ir, HybridModuleContract& output)
{
    const auto valid = validateTypedIr(ir);
    if (!valid.ok())
        return valid;
    if (!source.valid() || source.moduleId != ir.moduleId)
        return invalid("ARP-HYBRID-SOURCE-IDENTITY");
    HybridModuleContract result;
    result.moduleId = ir.moduleId;
    ContractWriter shape;
    shape.field(ir.moduleId);
    shape.number(ir.semanticAbiVersion);
    shape.number(ir.typedIrVersion);
    shape.number(ir.globalCount);
    for (const auto& global : ir.globals) {
        shape.field(global.name);
        shape.number(global.slot);
    }
    for (const auto& binding : ir.callableBindings) {
        shape.field(binding.bindingId);
        shape.field(binding.targetId);
        shape.field(binding.signatureHash);
        shape.number(binding.fixedArity);
        shape.number(static_cast<int>(binding.origin));
        shape.number(binding.maySuspend);
        shape.number(binding.generatorBridge);
        shape.number(binding.lifetimeVersion);
    }
    for (const auto& schema : ir.scriptClassSchemas) {
        shape.field(schema.className);
        shape.field(schema.baseClassName);
        for (const auto& field : schema.fields)
            shape.field(field);
        for (const auto& method : schema.methods) {
            shape.field(method.first);
            shape.field(method.second);
        }
        shape.field(schema.constructorFunctionId);
    }
    // Typed IR currently stores field names, not their complete authoring
    // types. Consume the sema-validated AST for that missing layout contract.
    // Function declarations do not allocate globals or execute their bodies.
    // Canonicalize their shape by name while retaining real global/init order.
    core::pmr::Vector<const Stmt*> declarations;
    for (const auto& declaration : source.syntax->decls) {
        if (declaration->kind == StmtKind::FuncDecl)
            declarations.push_back(declaration.get());
        else
            declarationShape(shape, *declaration);
    }
    std::sort(declarations.begin(), declarations.end(), [](const Stmt* a, const Stmt* b) {
        return a->funcName < b->funcName;
    });
    for (const auto* declaration : declarations)
        declarationShape(shape, *declaration);
    for (const auto& function : ir.functions) {
        HybridFunctionContract entry;
        entry.id = function.id;
        entry.implementationHash = implementation(function);
        ContractWriter functionCompatibility;
        functionShape(functionCompatibility, function);
        entry.compatibilityHash = functionCompatibility.hash();
        entry.interpreterChain = function.isGenerator;
        for (const auto& block : function.blocks)
            for (const auto& op : block.operations) {
                if (op.opcode == TypedIrOpcode::Await || op.opcode == TypedIrOpcode::Yield)
                    entry.interpreterChain = true;
                if (op.opcode == TypedIrOpcode::CallValue && op.closureTargetFunctionId.empty()
                    && op.callableBindingId.empty())
                    entry.interpreterChain = true;
                if ((op.opcode == TypedIrOpcode::Call || op.opcode == TypedIrOpcode::CallValue
                        || op.opcode == TypedIrOpcode::CallHost
                        || op.opcode == TypedIrOpcode::MakeInstance)
                    && !op.callableBindingId.empty()) {
                    const auto binding = std::find_if(ir.callableBindings.begin(),
                        ir.callableBindings.end(),
                        [&](const auto& item) {
                            return item.bindingId == op.callableBindingId;
                        });
                    if (binding == ir.callableBindings.end() || binding->maySuspend)
                        entry.interpreterChain = true;
                }
            }
        result.functions.push_back(std::move(entry));
    }
    std::sort(
        result.functions.begin(), result.functions.end(), [](const auto& lhs, const auto& rhs) {
            return lhs.id < rhs.id;
        });
    const auto callTarget = [&](const TypedIrOperationRecord& op) -> core::StringView {
        if (op.opcode == TypedIrOpcode::Call || op.opcode == TypedIrOpcode::CallValue)
            return op.targetId.empty() ? core::StringView(op.closureTargetFunctionId)
                                       : core::StringView(op.targetId);
        if (op.opcode == TypedIrOpcode::MakeInstance) {
            const auto schema = std::find_if(
                ir.scriptClassSchemas.begin(), ir.scriptClassSchemas.end(), [&](const auto& item) {
                    return item.className == op.text;
                });
            if (schema != ir.scriptClassSchemas.end())
                return schema->constructorFunctionId;
        }
        return {};
    };
    bool changed;
    do {
        changed = false;
        for (const auto& function : ir.functions) {
            auto* entry = const_cast<HybridFunctionContract*>(result.find(function.id));
            if (entry->interpreterChain)
                continue;
            for (const auto& block : function.blocks)
                for (const auto& op : block.operations) {
                    const auto* callee = result.find(callTarget(op));
                    if (callee && callee->interpreterChain) {
                        entry->interpreterChain = true;
                        changed = true;
                    }
                }
        }
    } while (changed);
    // Initialization semantics include direct/known callees, but referencing a
    // function value in its declaration does not execute that function body.
    core::pmr::Vector<core::pmr::String> initializationCalls;
    if (!ir.moduleInitFunctionId.empty())
        initializationCalls.push_back(ir.moduleInitFunctionId);
    for (std::size_t i = 0; i < initializationCalls.size(); ++i) {
        const auto function =
            std::find_if(ir.functions.begin(), ir.functions.end(), [&](const auto& candidate) {
                return candidate.id == initializationCalls[i];
            });
        if (function == ir.functions.end())
            continue;
        for (const auto& block : function->blocks)
            for (const auto& op : block.operations) {
                const auto target = callTarget(op);
                if (result.find(target)
                    && std::find(initializationCalls.begin(), initializationCalls.end(), target)
                        == initializationCalls.end())
                    initializationCalls.emplace_back(target);
            }
    }
    std::sort(initializationCalls.begin(), initializationCalls.end());
    shape.number(initializationCalls.size());
    for (const auto& id : initializationCalls) {
        shape.field(id);
        shape.field(result.find(id)->implementationHash);
    }
    shape.field(ir.moduleInitFunctionId);
    for (const auto& entry : result.functions) {
        shape.field(entry.id);
        shape.field(entry.compatibilityHash);
        if (entry.id == ir.moduleInitFunctionId)
            shape.field(entry.implementationHash);
    }
    result.compatibilityHash = shape.hash();
    output = std::move(result);
    return ScriptResult::success();
}

ScriptResult HybridModuleContract::accepts(const HybridModuleContract& replacement) const
{
    if (moduleId != replacement.moduleId || compatibilityHash != replacement.compatibilityHash)
        return invalid("ARP-HYBRID-INCOMPATIBLE-PATCH");
    return ScriptResult::success();
}

} // namespace arp::script
