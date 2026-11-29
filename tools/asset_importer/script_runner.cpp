#include "tools/asset_importer/script_runner.h"

#include "core/encoding/binary_stream.h"
#include "core/hash/sha256.h"
#include "core/io/file_io.h"
#include "script/aot/aot_v5.h"
#include "script/compile/parser.h"
#include "script/compile/sema.h"
#include "script/interpreter/eval.h"
#include "script/interpreter/pipeline.h"
#include "script/plugin/aot_dynamic_package.h"
#include "script/runtime/bytecode_archive.h"
#include "script/runtime/module_registry.h"
#include "script/runtime/semantic_runtime.h"
#include "tools/asset_importer/script_plugin_sources.h"
#if !defined(ARP_SCRIPT_AOT_ONLY_TOOL)
#include "tools/asset_importer/script_diagnostics.h"
#include "tools/asset_importer/tool_script_source_host.h"
#endif

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace arp::tools::asset_importer {

#if defined(ARP_SCRIPT_AOT_ONLY_TOOL)

extern "C" int arp_register_script_aot_package_v5(script::AotRegistrationHostV5* host);

namespace {

core::pmr::String aotDiagnostic(const script::VmError& error)
{
    core::pmr::String result(error.message, &core::defaultCpuMemoryResource());
    if (!error.traceback.empty()) {
        result += "\n";
        result += error.traceback;
    }
    return result;
}

class AotToolHostBindings final {
public:
    explicit AotToolHostBindings(script::CppPluginImporterDesc descriptor)
        : importer_(std::move(descriptor))
    {}

    static bool invoke(void* userData,
        const char*,
        const char* targetId,
        const script::Value* receiver,
        const script::Value* arguments,
        std::size_t argumentCount,
        script::Value* result,
        script::VmError* error)
    {
        if (userData == nullptr)
            return false;
        auto& bindings = *static_cast<AotToolHostBindings*>(userData);
        const bool succeeded =
            bindings.invoke(targetId, receiver, arguments, argumentCount, result, error);
        if (succeeded && result != nullptr)
            bindings.retainQuotaOwnedResult(*result);
        return succeeded;
    }

    static bool loadExport(void* userData,
        const char* moduleId,
        const char* exportName,
        script::Value* result,
        script::VmError* error)
    {
        return userData != nullptr
            && static_cast<AotToolHostBindings*>(userData)->loadExport(
                moduleId, exportName, result, error);
    }

    static bool describeValue(void* userData,
        const script::Value& value,
        script::ScriptValueMemoryDescriptor& descriptor) noexcept
    {
        return userData != nullptr
            && static_cast<AotToolHostBindings*>(userData)->describeValue(value, descriptor);
    }

private:
    static void setError(
        script::VmError* error, script::ScriptDiagnosticCode code, const char* message)
    {
        if (error == nullptr)
            return;
        error->code = code;
        error->message = message;
    }

    bool loadExport(
        const char* moduleId, const char* exportName, script::Value* result, script::VmError* error)
    {
        if (moduleId == nullptr || exportName == nullptr || result == nullptr) {
            setError(error,
                script::ScriptDiagnosticCode::AotArtifactInvalid,
                "AotOnly host module export identity is incomplete");
            return false;
        }
        const auto module =
            importer_.loadModule(core::pmr::String(moduleId, &core::defaultCpuMemoryResource()));
        if (module == nullptr) {
            setError(error,
                script::ScriptDiagnosticCode::AotModuleUnavailable,
                importer_.lastDiagnostics().empty() ? "AotOnly host module is unavailable"
                                                    : importer_.lastDiagnostics().c_str());
            return false;
        }
        const auto found =
            module->symbols.find(core::pmr::String(exportName, &core::defaultCpuMemoryResource()));
        if (found == module->symbols.end()) {
            setError(error,
                script::ScriptDiagnosticCode::AotMissingEntry,
                "AotOnly host module export is unavailable");
            return false;
        }
        if (std::find(retainedModules_.begin(), retainedModules_.end(), module)
            == retainedModules_.end()) {
            retainedModules_.push_back(module);
        }
        *result = found->second;
        return true;
    }

    bool describeValue(
        const script::Value& value, script::ScriptValueMemoryDescriptor& descriptor) const noexcept
    {
        const void* identity = value.storageIdentity();
        if (identity == nullptr)
            return false;
        const auto quotaOwned = quotaOwnedResults_.find(identity);
        if (quotaOwned != quotaOwnedResults_.end()
            && quotaOwned->second.storageIdentity() == identity) {
            descriptor.allocationIdentity = identity;
            descriptor.retainedBytes = 0u;
            descriptor.externallyLeased = true;
            return true;
        }
        if (value.is_native_reference()) {
            // Native references are engine-owned. The Value control block is
            // still a stable allocator identity, while the pointed-to native
            // object must not be charged to the script's retained graph.
            descriptor.allocationIdentity = identity;
            descriptor.retainedBytes = 0u;
            descriptor.externallyLeased = true;
            return true;
        }
        for (const auto& module : retainedModules_) {
            if (module == nullptr)
                continue;
            for (const auto& [name, symbol] : module->symbols) {
                (void)name;
                if (symbol.storageIdentity() != identity)
                    continue;
                // The outer Value allocation is charged by the accountant.
                // Its callable/reflection graph already belongs to this
                // explicitly retained ModuleExports owner, so the AOT copy
                // adds no separately retained allocation.
                descriptor.allocationIdentity = identity;
                descriptor.retainedBytes = 0u;
                descriptor.externallyLeased = true;
                return true;
            }
        }
        const auto charge = core::inspectCpuAllocationCharge(identity);
        if (value.class_() != nullptr && !value.is_native_reference() && charge.found
            && charge.quota != nullptr) {
            // Reflected by-value fields can be materialized by the shared
            // semantic runtime without crossing the bound-call callback. The
            // exact core allocation header retains its quota for the complete
            // Value lifetime, including allocator-aware constructor storage.
            descriptor.allocationIdentity = identity;
            descriptor.retainedBytes = 0u;
            descriptor.externallyLeased = true;
            return true;
        }
        return false;
    }

    void retainQuotaOwnedResult(const script::Value& value)
    {
        const void* identity = value.storageIdentity();
        const auto charge = core::inspectCpuAllocationCharge(identity);
        if (identity == nullptr || value.class_() == nullptr || value.is_native_reference()
            || !charge.found || charge.quota == nullptr) {
            return;
        }
        // Host calls execute inside the active DirectNative quota scope.
        // Retain the exact returned Value so its allocator identity cannot be
        // recycled while the descriptor is in use. Engine reflected value
        // fields are allocator-aware, so their PMR allocations carry the same
        // quota lease as the outer by-value result.
        quotaOwnedResults_.try_emplace(identity, value);
    }

    bool invoke(const char* targetId,
        const script::Value* receiver,
        const script::Value* arguments,
        std::size_t argumentCount,
        script::Value* result,
        script::VmError* error)
    {
        if (targetId == nullptr || result == nullptr
            || (argumentCount != 0u && arguments == nullptr)) {
            setError(error,
                script::ScriptDiagnosticCode::AotArtifactInvalid,
                "AotOnly host callable identity is incomplete");
            return false;
        }
        core::pmr::Vector<script::Value> args{&core::defaultCpuMemoryResource()};
        args.reserve(argumentCount);
        for (std::size_t index = 0; index < argumentCount; ++index)
            args.push_back(arguments[index]);
        try {
            if (receiver != nullptr) {
                const auto separator = std::string_view(targetId).rfind('.');
                if (separator == std::string_view::npos) {
                    setError(error,
                        script::ScriptDiagnosticCode::AotArtifactInvalid,
                        "AotOnly reflection target has no member name");
                    return false;
                }
                const auto memberName = std::string_view(targetId).substr(separator + 1u);
                auto loaded = script::ScriptSemanticRuntime::loadField(
                    *receiver, core::pmr::String(memberName, &core::defaultCpuMemoryResource()));
                if (!loaded.ok()) {
                    setError(error, loaded.diagnostic.code, loaded.diagnostic.message.c_str());
                    return false;
                }
                if (loaded.value.is<script::ReflectedMethod>()) {
                    const auto& method = loaded.value.cast<script::ReflectedMethod&>();
                    *result = method.function.call_v(method.receiver, args);
                    return true;
                }
                if (loaded.value.is<arp::reflection::function>()) {
                    auto& function = loaded.value.cast<arp::reflection::function&>();
                    *result = function.call_v(*receiver, args);
                    return true;
                }
                setError(error,
                    script::ScriptDiagnosticCode::HostError,
                    "AotOnly reflection target is not callable");
                return false;
            }
            const auto separator = std::string_view(targetId).find('.');
            if (separator == std::string_view::npos) {
                setError(error,
                    script::ScriptDiagnosticCode::AotArtifactInvalid,
                    "AotOnly host target has no module identity");
                return false;
            }
            script::Value callable;
            const auto moduleName = std::string_view(targetId).substr(0u, separator);
            const auto exportName = std::string_view(targetId).substr(separator + 1u);
            if (!loadExport(
                    core::pmr::String(moduleName, &core::defaultCpuMemoryResource()).c_str(),
                    core::pmr::String(exportName, &core::defaultCpuMemoryResource()).c_str(),
                    &callable,
                    error)) {
                return false;
            }
            if (!callable.is<script::HostCallable>()) {
                if (callable.is<arp::reflection::function>()) {
                    auto& function = callable.cast<arp::reflection::function&>();
                    if (function.is_static()) {
                        *result = function.call_v(script::Value::undefined(), args);
                        return true;
                    }
                    if (args.empty()) {
                        setError(error,
                            script::ScriptDiagnosticCode::WrongArgCount,
                            "AotOnly reflected callable expects an instance");
                        return false;
                    }
                    const auto reflectedReceiver = args.front();
                    args.erase(args.begin());
                    *result = function.call_v(reflectedReceiver, args);
                    return true;
                }
                core::pmr::String diagnostic(
                    "AotOnly host export is not callable: ", &core::defaultCpuMemoryResource());
                diagnostic += targetId;
                setError(error, script::ScriptDiagnosticCode::HostError, diagnostic.c_str());
                return false;
            }
            const auto& host = callable.cast<script::HostCallable&>();
            if (!host.contract.acceptsArity(argumentCount)) {
                setError(error,
                    script::ScriptDiagnosticCode::WrongArgCount,
                    "AotOnly host callable arity mismatch");
                return false;
            }
            *result = host.fn(args);
            return true;
        } catch (const std::bad_alloc&) {
            throw;
        } catch (const std::exception& exception) {
            setError(error, script::ScriptDiagnosticCode::HostError, exception.what());
            return false;
        } catch (...) {
            setError(error, script::ScriptDiagnosticCode::HostError, "AotOnly host callable threw");
            return false;
        }
    }

    script::CppPluginImporter importer_;
    core::pmr::Vector<std::shared_ptr<script::ModuleExports>> retainedModules_{
        &core::defaultCpuMemoryResource()};
    core::pmr::UnorderedMap<const void*, script::Value> quotaOwnedResults_{
        &core::defaultCpuMemoryResource()};
};

} // namespace

ScriptToolRunner::ScriptToolRunner(std::filesystem::path projectRoot,
    std::filesystem::path pluginRoot,
    std::filesystem::path cacheRoot,
    std::filesystem::path hostLibrary,
    ScriptAotToolchain aotToolchain,
    std::filesystem::path sourceModuleRoot)
    : projectRoot_(std::move(projectRoot)), pluginRoot_(std::move(pluginRoot)),
      cacheRoot_(std::move(cacheRoot)), hostLibrary_(std::move(hostLibrary)),
      sourceModuleRoot_(sourceModuleRoot.empty() ? projectRoot_ / "tools" / "unity_import"
                                                 : std::move(sourceModuleRoot)),
      aotToolchain_(std::move(aotToolchain))
{
#if defined(ARP_SCRIPT_AOTC_PATH)
    if (aotToolchain_.aotCompiler.empty())
        aotToolchain_.aotCompiler = ARP_SCRIPT_AOTC_PATH;
#endif
#if defined(ARP_SCRIPT_AOT_CXX_PATH)
    if (aotToolchain_.cxxCompiler.empty())
        aotToolchain_.cxxCompiler = ARP_SCRIPT_AOT_CXX_PATH;
#endif
#if defined(ARP_SCRIPT_AOT_NM_PATH)
    if (aotToolchain_.symbolInspector.empty())
        aotToolchain_.symbolInspector = ARP_SCRIPT_AOT_NM_PATH;
#endif
#if defined(ARP_SCRIPT_AOT_OBJDUMP_PATH)
    if (aotToolchain_.objectInspector.empty())
        aotToolchain_.objectInspector = ARP_SCRIPT_AOT_OBJDUMP_PATH;
#endif
}

ScriptRunResult ScriptToolRunner::runPackageFunction(const std::filesystem::path& packageManifest,
    const char* moduleId,
    const char* functionName,
    const core::pmr::Vector<script::Value>& args)
{
    if (executionStorage_) {
        ScriptRunResult unsupported;
        unsupported.diagnostics = "TOOL-EXECUTION-STORAGE-BACKEND-UNSUPPORTED";
        return unsupported;
    }

    ScriptRunResult result;
    if (invocationObserver_) {
        result.diagnostics = "SCRIPT-INVOCATION-AUDIT-AOT-UNSUPPORTED";
        return result;
    }
    if (moduleId == nullptr || moduleId[0] == '\0' || functionName == nullptr
        || functionName[0] == '\0') {
        result.diagnostics = "AotOnly package module/function identity is incomplete";
        return result;
    }
    script::WindowsDynamicScriptAotPackageDesc descriptor;
    descriptor.manifest = packageManifest;
    descriptor.cacheRoot = cacheRoot_ / "script-aot-v5";
    descriptor.aotCompiler = aotToolchain_.aotCompiler;
    descriptor.cxxCompiler = aotToolchain_.cxxCompiler;
    descriptor.symbolInspector = aotToolchain_.symbolInspector;
    descriptor.objectInspector = aotToolchain_.objectInspector;
    descriptor.includeRoot = projectRoot_ / "src";
    descriptor.hostLibrary = hostLibrary_;

    script::ScriptAotPackageRegistry registry;
    const auto loaded = script::WindowsDynamicScriptAotPackageLoader().load(descriptor, registry);
    if (!loaded.status.ok()) {
        result.diagnostics = loaded.status.diagnostic().message;
        return result;
    }
    script::ScriptAotModuleInstanceV5 instance;
    const auto created = script::createAotOnlyModuleInstanceV5(
        registry, loaded.packageIdentity.c_str(), moduleId, instance);
    if (!created.ok()) {
        result.diagnostics = created.diagnostic().message;
        return result;
    }
    script::CppPluginImporterDesc pluginDesc;
    configureScriptToolPluginSources(pluginDesc);
    pluginDesc.sourceRoot =
        std::filesystem::exists(pluginRoot_) ? pluginRoot_ : projectRoot_ / "modules";
    pluginDesc.cacheRoot = cacheRoot_;
    pluginDesc.includeRoot = projectRoot_ / "src";
    pluginDesc.additionalIncludeRoots.push_back(projectRoot_ / "3rd" / "fkYAML" / "include");
    pluginDesc.hostLibrary = hostLibrary_;
    // AOT-only execution must use the immutable toolchain selected by the
    // build, rather than relying on the process PATH to resolve `g++`.
    pluginDesc.compilerCommand = core::pmr::String(
        aotToolchain_.cxxCompiler.generic_string(), &core::defaultCpuMemoryResource());
    pluginDesc.moduleDirectoryLayout = true;
    AotToolHostBindings bindings(std::move(pluginDesc));
    if (!script::configureAotOnlyBoundCallV5(instance, &AotToolHostBindings::invoke, &bindings).ok()
        || !script::configureAotOnlyModuleExportV5(
            instance, &AotToolHostBindings::loadExport, &bindings)
            .ok()) {
        result.diagnostics = "failed to configure dynamic AotOnly host contracts";
        return result;
    }
    script::DirectNativeDispatcherV5 dispatcher(std::move(instance));
    dispatcher.setValueMemoryDescriptor(&AotToolHostBindings::describeValue, &bindings);
    core::pmr::String functionId("arp-fn:", &core::defaultCpuMemoryResource());
    functionId += moduleId;
    functionId += "/";
    functionId += functionName;
    script::VmError error;
    result.value = dispatcher.invoke(functionId.c_str(), args.data(), args.size(), &error);
    if (error.code != script::ScriptDiagnosticCode::None) {
        result.diagnostics = aotDiagnostic(error);
        return result;
    }
    result.success = true;
    return result;
}

ScriptRunResult ScriptToolRunner::runFile(
    const std::filesystem::path& scriptPath, const core::pmr::Vector<script::Value>& args)
{
    return runFileFunction(scriptPath, "main", args);
}

ScriptRunResult ScriptToolRunner::runFileFunction(const std::filesystem::path& scriptPath,
    const char* functionName,
    const core::pmr::Vector<script::Value>& args)
{
    ScriptRunResult result;
    const auto filename = scriptPath.filename().generic_string();
    if (invocationObserver_) {
        result.diagnostics = "SCRIPT-INVOCATION-AUDIT-AOT-UNSUPPORTED";
        return result;
    }
    if (filename != "unity_import.arp" && filename != "script_unity_import.arp") {
        result.diagnostics = "AotOnly tool script is not declared by the unity-import package";
        return result;
    }
    script::ScriptAotPackageRegistry registry;
    auto host = registry.registrationHost();
    if (arp_register_script_aot_package_v5(&host) != 1) {
        result.diagnostics = "failed to register the static unity-import AOT v5 package";
        return result;
    }
    // The generated package is the sole registry entry. Its identity is
    // obtained through registration capture rather than inferred from source.
    const script::AotPackageDescriptorV5* registered = nullptr;
    script::AotRegistrationHostV5 captureHost{script::kAotContractVersion,
        [](const script::AotPackageDescriptorV5* value, void* userData) {
            *static_cast<const script::AotPackageDescriptorV5**>(userData) = value;
            return value != nullptr;
        },
        &registered};
    if (arp_register_script_aot_package_v5(&captureHost) != 1 || registered == nullptr) {
        result.diagnostics = "failed to resolve the static unity-import package identity";
        return result;
    }
    script::ScriptAotModuleInstanceV5 instance;
    const auto created = script::createAotOnlyModuleInstanceV5(
        registry, registered->packageIdentity, "unity_import", instance);
    if (!created.ok()) {
        result.diagnostics = created.diagnostic().message;
        return result;
    }
    script::CppPluginImporterDesc pluginDesc;
    configureScriptToolPluginSources(pluginDesc);
    pluginDesc.sourceRoot =
        std::filesystem::exists(pluginRoot_) ? pluginRoot_ : projectRoot_ / "modules";
    pluginDesc.cacheRoot = cacheRoot_;
    pluginDesc.includeRoot = projectRoot_ / "src";
    pluginDesc.additionalIncludeRoots.push_back(projectRoot_ / "3rd" / "fkYAML" / "include");
    pluginDesc.hostLibrary = hostLibrary_;
    // AOT-only execution must use the immutable toolchain selected by the
    // build, rather than relying on the process PATH to resolve `g++`.
    pluginDesc.compilerCommand = core::pmr::String(
        aotToolchain_.cxxCompiler.generic_string(), &core::defaultCpuMemoryResource());
    pluginDesc.moduleDirectoryLayout = true;
    AotToolHostBindings bindings(std::move(pluginDesc));
    if (!script::configureAotOnlyBoundCallV5(instance, &AotToolHostBindings::invoke, &bindings).ok()
        || !script::configureAotOnlyModuleExportV5(
            instance, &AotToolHostBindings::loadExport, &bindings)
            .ok()) {
        result.diagnostics = "failed to configure AotOnly host contracts";
        return result;
    }
    script::DirectNativeDispatcherV5 dispatcher(std::move(instance));
    dispatcher.setValueMemoryDescriptor(&AotToolHostBindings::describeValue, &bindings);
    core::pmr::String functionId("arp-fn:unity_import/", &core::defaultCpuMemoryResource());
    functionId += functionName;
    script::VmError error;
    result.value = dispatcher.invoke(functionId.c_str(), args.data(), args.size(), &error);
    if (error.code != script::ScriptDiagnosticCode::None) {
        result.diagnostics = aotDiagnostic(error);
        return result;
    }
    result.success = true;
    return result;
}

#else

namespace {

struct SourceModuleLifetime final {
    script::ValidatedInterpreterProgram program;
};

using detail::diagnosticText;
core::pmr::String diagnosticText(const script::VmError& error);
constexpr std::uint64_t bytecodeBundleMagic = 0x31444e42505241ull;
constexpr std::size_t maxBundleModules = 1024;
constexpr std::size_t maxBundleExports = 65536;

void bindBytecodeExports(const std::shared_ptr<SourceModuleLifetime>& lifetime,
    const std::shared_ptr<script::ModuleExports>& exports,
    script::ModuleRegistry& modules,
    const std::shared_ptr<const script::ScriptInvocationAudit>& audit,
    const core::storage::Storage& storage)
{
    for (const auto& [name, index] : lifetime->program.program().funcIndex) {
        if (name == "__module_init__" || name == "__entry__")
            continue;
        script::HostFn function =
            [lifetime, index = index, registry = &modules, audit, storage](
                const core::pmr::Vector<script::Value>& args) -> script::Value {
            const auto evaluated =
                script::runFunction(lifetime->program, index, args, registry, audit, storage);
            if (!evaluated.ok()) {
                const auto diagnostic = diagnosticText(evaluated.error);
                throw script::ScriptHostException(
                    diagnostic.empty() ? "source module function failed" : diagnostic.c_str());
            }
            return evaluated.value;
        };
        exports->symbols[name] = script::Value{script::HostCallable(std::move(function))};
    }
    exports->nativeLifetime = lifetime;
}

enum class ConstantTag : std::uint8_t { Int, Int64, Float, Bool, String };

void writeBytecodeModule(core::encoding::BinaryWriter& bundle,
    core::StringView name,
    const script::Program& program,
    const script::ModuleExports* constants)
{
    core::encoding::BinaryWriter record(script::kBytecodeArchiveLimit);
    const auto image = script::writeBytecodeArchive(program);
    record.integer(image.size());
    record.raw({image.data(), image.size()});
    record.integer(constants ? constants->symbols.size() : 0);
    if (constants)
        for (const auto& [key, value] : constants->symbols) {
            record.text(key);
            const auto tag = [&](ConstantTag type) {
                record.integer(static_cast<std::uint8_t>(type), 1);
            };
            if (const auto* integer = script::checkedValuePayload<int>(value)) {
                tag(ConstantTag::Int);
                record.integer(static_cast<std::uint32_t>(*integer), 4);
            } else if (const auto* wide = script::checkedValuePayload<std::int64_t>(value)) {
                tag(ConstantTag::Int64);
                record.integer(static_cast<std::uint64_t>(*wide));
            } else if (const auto* real = script::checkedValuePayload<double>(value)) {
                tag(ConstantTag::Float);
                std::uint64_t bits;
                std::memcpy(&bits, real, sizeof(bits));
                record.integer(bits);
            } else if (const auto* boolean = script::checkedValuePayload<bool>(value)) {
                tag(ConstantTag::Bool);
                record.integer(*boolean, 1);
            } else if (const auto* text = script::checkedValuePayload<core::pmr::String>(value)) {
                tag(ConstantTag::String);
                record.text(*text);
            } else
                throw std::runtime_error("SCRIPT-BYTECODE-CONSTANT-TYPE");
        }
    bundle.text(name);
    bundle.integer(record.bytes().size());
    bundle.raw({record.bytes().data(), record.bytes().size()});
}

script::Value readBytecodeConstant(core::encoding::BinaryReader& record)
{
    switch (static_cast<ConstantTag>(record.integer(1))) {
    case ConstantTag::Int: {
        const auto bits = static_cast<std::uint32_t>(record.integer(4));
        std::int32_t value;
        std::memcpy(&value, &bits, sizeof(value));
        return script::makeInt(value);
    }
    case ConstantTag::Int64: {
        const auto bits = record.integer();
        std::int64_t value;
        std::memcpy(&value, &bits, sizeof(value));
        return script::makeInt64(value);
    }
    case ConstantTag::Float: {
        const auto bits = record.integer();
        double value;
        std::memcpy(&value, &bits, sizeof(value));
        return script::makeFloat(value);
    }
    case ConstantTag::Bool: {
        const auto value = record.integer(1);
        if (value > 1)
            throw std::runtime_error("SCRIPT-BYTECODE-CONSTANT-BOOL");
        return script::makeBool(value != 0);
    }
    case ConstantTag::String:
        return script::Value{record.text(1024u * 1024u)};
    }
    throw std::runtime_error("SCRIPT-BYTECODE-CONSTANT-TYPE");
}

std::shared_ptr<SourceModuleLifetime> readBytecodeModule(
    core::ArrayView<const std::uint8_t> bytes, script::ModuleExports& exports)
{
    core::encoding::BinaryReader record(bytes);
    auto lifetime = core::makeShared<SourceModuleLifetime>();
    {
        script::Program program;
        const auto decoded = script::readBytecodeArchive(record.raw(record.integer()), program);
        if (!decoded.ok())
            throw std::runtime_error(decoded.diagnostic().message.c_str());
        const auto validated =
            script::ValidatedInterpreterProgram::create(program, lifetime->program);
        if (!validated.ok())
            throw std::runtime_error(validated.diagnostic().message.c_str());
    }
    const auto count = record.integer();
    if (count > maxBundleExports)
        throw std::runtime_error("SCRIPT-BYTECODE-EXPORT-COUNT");
    for (std::uint64_t i = 0; i < count; ++i) {
        auto name = record.text(1024);
        if (name.empty()
            || !exports.symbols.emplace(std::move(name), readBytecodeConstant(record)).second)
            throw std::runtime_error("SCRIPT-BYTECODE-EXPORT-DUPLICATE");
    }
    if (record.remaining())
        throw std::runtime_error("SCRIPT-BYTECODE-MODULE-TRAILING");
    const auto& identity = lifetime->program.program().artifactIdentity;
    exports.moduleVersion = identity.moduleVersion;
    exports.exportContractHash = identity.typedIrFingerprint;
    exports.reflectionRegistryHash = identity.reflectionRegistryHash;
    return lifetime;
}

core::pmr::String sha256Contract(const core::pmr::String& text)
{
    return core::Sha256::hexDigest(text);
}

bool buildModuleInputHashes(const std::shared_ptr<script::Module>& module,
    script::ModuleRegistry& registry,
    const core::pmr::String& sourceDependencyContract,
    core::pmr::String& dependencyGraphHash,
    core::pmr::String& reflectionRegistryHash,
    core::pmr::String& diagnostics)
{
    core::pmr::Vector<core::pmr::String> moduleNames{&core::defaultCpuMemoryResource()};
    for (const auto& declaration : module->decls) {
        if (declaration->kind != script::StmtKind::ImportDecl || declaration->importModule.empty())
            continue;
        if (std::find(moduleNames.begin(), moduleNames.end(), declaration->importModule)
            == moduleNames.end())
            moduleNames.push_back(declaration->importModule);
    }
    std::sort(moduleNames.begin(), moduleNames.end());

    core::pmr::String dependencyContract(
        "script-dependency-graph-v1\n", &core::defaultCpuMemoryResource());
    dependencyContract += sourceDependencyContract;
    core::pmr::String reflectionContract(
        "script-reflection-registry-v1\n", &core::defaultCpuMemoryResource());
    for (const auto& moduleName : moduleNames) {
        const auto exports = registry.loadModule(moduleName);
        if (exports == nullptr || exports->moduleVersion == 0u
            || exports->exportContractHash.empty() || exports->reflectionRegistryHash.empty()) {
            diagnostics = "imported module has incomplete identity contract: ";
            diagnostics += moduleName;
            return false;
        }
        dependencyContract += moduleName;
        dependencyContract += "\nversion=";
        dependencyContract += std::to_string(exports->moduleVersion);
        dependencyContract += "\nexports=";
        dependencyContract += exports->exportContractHash;
        dependencyContract += "\n";
        reflectionContract += moduleName;
        reflectionContract += "=";
        reflectionContract += exports->reflectionRegistryHash;
        reflectionContract += "\n";
    }
    dependencyGraphHash = sha256Contract(dependencyContract);
    reflectionRegistryHash = sha256Contract(reflectionContract);
    return true;
}

core::pmr::String diagnosticText(const script::VmError& error)
{
    core::pmr::String result{&core::defaultCpuMemoryResource()};
    result += error.message;
    if (!error.traceback.empty()) {
        if (!result.empty()) {
            result += "\n";
        }
        result += error.traceback;
    }
    return result;
}

bool constantValue(const script::StmtPtr& declaration, script::Value& value)
{
    if (!declaration || declaration->kind != script::StmtKind::VarDecl || !declaration->isConst
        || !declaration->expr) {
        return false;
    }
    auto literal = declaration->expr;
    const bool signedLiteral = literal->kind == script::ExprKind::Unary;
    bool negative = false;
    if (signedLiteral) {
        if ((literal->op != "-" && literal->op != "+") || !literal->left)
            return false;
        negative = literal->op == "-";
        literal = literal->left;
    }
    switch (literal->kind) {
    case script::ExprKind::IntLit:
        if (negative && literal->intVal == std::numeric_limits<std::int64_t>::min())
            return false;
        if (const auto number = negative ? -literal->intVal : literal->intVal;
            number >= std::numeric_limits<int>::min()
            && number <= std::numeric_limits<int>::max()) {
            value = script::makeInt(static_cast<int>(number));
            return true;
        }
        return false;
    case script::ExprKind::Int64Lit:
        if (negative && literal->intVal == std::numeric_limits<std::int64_t>::min())
            return false;
        value = script::makeInt64(negative ? -literal->intVal : literal->intVal);
        return true;
    case script::ExprKind::FloatLit:
        value = script::makeFloat(negative ? -literal->floatVal : literal->floatVal);
        return true;
    case script::ExprKind::StringLit:
        if (signedLiteral)
            return false;
        value = script::Value{literal->strVal};
        return true;
    case script::ExprKind::BoolLit:
        if (signedLiteral)
            return false;
        value = script::Value{literal->boolVal};
        return true;
    default:
        return false;
    }
}

bool hasClassDeclaration(const std::shared_ptr<script::Module>& module)
{
    for (const auto& declaration : module->decls) {
        if (declaration->kind == script::StmtKind::ClassDecl)
            return true;
    }
    return false;
}

bool containsModule(
    const core::pmr::Vector<core::pmr::String>& modules, const core::pmr::String& name)
{
    for (const auto& module : modules) {
        if (module == name)
            return true;
    }
    return false;
}

// Declaration identity preserves the first-definition order of the previous
// bundler, without rescanning every previously merged declaration.
class UniqueSourceDeclarations final {
public:
    void append(const script::StmtPtr& declaration)
    {
        core::pmr::String key{&core::defaultCpuMemoryResource()};
        const auto part = [&](core::StringView value) {
            key.append(value.data(), value.size());
            key.push_back('\0');
        };
        switch (declaration->kind) {
        case script::StmtKind::ImportDecl:
            key = "I";
            part(declaration->importModule);
            key.push_back(declaration->importIsModuleImport ? '1' : '0');
            part(declaration->importAlias);
            for (const auto& name : declaration->importNames) {
                part(name.name);
                part(name.alias);
            }
            break;
        case script::StmtKind::ClassDecl:
            key = "C";
            part(declaration->className);
            break;
        case script::StmtKind::FuncDecl:
            key = "F";
            part(declaration->funcName);
            break;
        case script::StmtKind::VarDecl:
            key = "V";
            part(declaration->varName);
            break;
        default:
            declarations_.push_back(declaration);
            return;
        }
        if (keys_.insert(std::move(key)).second)
            declarations_.push_back(declaration);
    }

    auto take() { return std::move(declarations_); }

private:
    core::pmr::Vector<script::StmtPtr> declarations_{&core::defaultCpuMemoryResource()};
    core::pmr::Set<core::pmr::String> keys_{&core::defaultCpuMemoryResource()};
};

// Cache only inside this bundle operation. A later run must re-read changed
// source files, and analyzed ASTs must never be shared between Programs.
class SourceClassDependencyBundler final {
public:
    SourceClassDependencyBundler(const ToolScriptSources& sources,
        core::pmr::Vector<core::pmr::String>& resolving,
        core::pmr::String& dependencyContract,
        core::pmr::String& diagnostics)
        : sources_(sources), resolving_(resolving), dependencyContract_(dependencyContract),
          diagnostics_(diagnostics)
    {
        dependencyContract_ += "arp.source-class-dependency-graph/v2\n";
    }

    bool merge(const std::shared_ptr<script::Module>& module)
    {
        UniqueSourceDeclarations merged;
        for (const auto& declaration : module->decls) {
            if (declaration->kind != script::StmtKind::ImportDecl
                || declaration->importModule.empty()) {
                merged.append(declaration);
                continue;
            }
            const auto* observed = sources_.find(declaration->importModule);
            if (!observed) {
                diagnostics_ = "TOOL-SOURCE-MODULE-NOT-OBSERVED";
                return false;
            }
            if (observed->absent) {
                merged.append(declaration);
                continue;
            }
            const auto* source = observed->source();
            if (!source) {
                diagnostics_ = "TOOL-SOURCE-MODULE-INCOMPLETE";
                return false;
            }
            // Check the active recursion stack before the completed cache.
            // A cached sibling must not hide an actual cycle.
            if (containsModule(resolving_, declaration->importModule)) {
                diagnostics_ = "circular source module import: ";
                diagnostics_ += declaration->importModule;
                return false;
            }
            auto found = prepared_.find(declaration->importModule);
            if (found == prepared_.end()) {
                dependencyContract_ += declaration->importModule;
                dependencyContract_ += "=";
                dependencyContract_ += source->textHash;
                dependencyContract_ += "\n";
                auto parsed = script::parseSource(source->text, observed->displayName);
                if (!parsed.ok() || !parsed.module) {
                    diagnostics_ = parsed.ok()
                        ? core::pmr::String("source dependency parser returned no module",
                              &core::defaultCpuMemoryResource())
                        : diagnosticText(parsed.error);
                    return false;
                }
                resolving_.push_back(declaration->importModule);
                const bool ready = merge(parsed.module);
                resolving_.pop_back();
                if (!ready)
                    return false;
                found =
                    prepared_.emplace(declaration->importModule, std::move(parsed.module)).first;
            }
            if (!hasClassDeclaration(found->second)) {
                merged.append(declaration);
                continue;
            }
            for (const auto& dependencyDeclaration : found->second->decls)
                merged.append(dependencyDeclaration);
        }
        module->decls = merged.take();
        return true;
    }

private:
    const ToolScriptSources& sources_;
    core::pmr::Vector<core::pmr::String>& resolving_;
    core::pmr::String& dependencyContract_;
    core::pmr::String& diagnostics_;
    core::pmr::Map<core::pmr::String, std::shared_ptr<script::Module>, std::less<>> prepared_{
        &core::defaultCpuMemoryResource()};
};

bool mergeSourceClassDependencies(const ToolScriptSources& sources,
    const std::shared_ptr<script::Module>& module,
    core::pmr::Vector<core::pmr::String>& resolving,
    core::pmr::String& dependencyContract,
    core::pmr::String& diagnostics)
{
    return SourceClassDependencyBundler(sources, resolving, dependencyContract, diagnostics)
        .merge(module);
}

} // namespace

ScriptToolRunner::ScriptToolRunner(std::filesystem::path projectRoot,
    std::filesystem::path pluginRoot,
    std::filesystem::path cacheRoot,
    std::filesystem::path hostLibrary,
    ScriptAotToolchain aotToolchain,
    std::filesystem::path sourceModuleRoot)
    : projectRoot_(std::move(projectRoot)), pluginRoot_(std::move(pluginRoot)),
      cacheRoot_(std::move(cacheRoot)), hostLibrary_(std::move(hostLibrary)),
      sourceModuleRoot_(sourceModuleRoot.empty() ? projectRoot_ / "tools" / "unity_import"
                                                 : std::move(sourceModuleRoot)),
      aotToolchain_(std::move(aotToolchain))
{
    script::CppPluginImporterDesc pluginDesc;
    configureScriptToolPluginSources(pluginDesc);
    pluginDesc.sourceRoot =
        std::filesystem::exists(pluginRoot_) ? pluginRoot_ : projectRoot_ / "modules";
    pluginDesc.cacheRoot = cacheRoot_;
    pluginDesc.includeRoot = projectRoot_ / "src";
    pluginDesc.additionalIncludeRoots.push_back(projectRoot_ / "3rd" / "fkYAML" / "include");
    pluginDesc.hostLibrary = hostLibrary_;
#if defined(ARP_SCRIPT_CPP_COMPILER_PATH)
    pluginDesc.compilerCommand =
        core::pmr::String(ARP_SCRIPT_CPP_COMPILER_PATH, &core::defaultCpuMemoryResource());
#endif
    pluginDesc.moduleDirectoryLayout = true;
    pluginImporter_ = core::makeUnique<script::CppPluginImporter>(std::move(pluginDesc));
}

ScriptRunResult ScriptToolRunner::runFile(
    const std::filesystem::path& scriptPath, const core::pmr::Vector<script::Value>& args)
{
    return runFileFunction(scriptPath, "main", args);
}

ScriptRunResult ScriptToolRunner::runFileFunction(const std::filesystem::path& scriptPath,
    const char* functionName,
    const core::pmr::Vector<script::Value>& args)
{
    ScriptRunResult result;
    auto prepared = ToolScriptSourceHost::prepareNative(scriptPath, sourceModuleRoot_);
    if (!prepared.sources) {
        result.diagnostics = std::move(prepared.diagnostics);
        return result;
    }
    return runPreparedFunction(*prepared.sources, functionName, args);
}

ScriptRunResult ScriptToolRunner::runPreparedFunction(const ToolScriptSources& sources,
    const char* functionName,
    const core::pmr::Vector<script::Value>& args)
{
    return runPreparedFunctionImpl(sources, functionName, args, nullptr);
}

ScriptRunResult ScriptToolRunner::compilePreparedBytecode(
    const ToolScriptSources& sources, core::pmr::Vector<std::uint8_t>& output)
{
    try {
        return runPreparedFunctionImpl(sources, "main", {}, &output);
    } catch (const std::exception& error) {
        ScriptRunResult result;
        result.diagnostics = error.what();
        return result;
    }
}

ScriptRunResult ScriptToolRunner::runPreparedFunctionImpl(const ToolScriptSources& sources,
    const char* functionName,
    const core::pmr::Vector<script::Value>& args,
    core::pmr::Vector<std::uint8_t>* output)
{
    ScriptRunResult result;
    if (!sources.ready() || !sources.entry() || !sources.entry()->source() || !functionName
        || !*functionName) {
        result.diagnostics = "TOOL-SOURCE-CLOSURE-NOT-READY";
        return result;
    }
    const auto& source = *sources.entry()->source();
    const auto& sourceName = sources.entry()->displayName;
    core::encoding::BinaryWriter bundle(script::kBytecodeArchiveLimit);
    if (output)
        bundle.integer(bytecodeBundleMagic);

    // Cold compilation telemetry identifies which representation owns the
    // wasm32 peak; it does not authorize a different compilation path.
    const auto traceColdCompilation = [](const core::pmr::String& module, const char* stage) {
#ifdef __EMSCRIPTEN__
        const auto memory = core::defaultCpuAllocator().stats();
        std::fprintf(stderr,
            "ARP browser script compile; version=1; module=%s; stage=%s; live_bytes=%llu; peak_bytes=%llu\n",
            module.c_str(),
            stage,
            static_cast<unsigned long long>(memory.liveBytes),
            static_cast<unsigned long long>(memory.peakBytes));
#else
        (void)module;
        (void)stage;
#endif
    };

    std::shared_ptr<const script::ScriptInvocationAudit> audit;
    if (invocationObserver_) {
        auto configured = core::makeShared<script::ScriptInvocationAudit>();
        configured->observer = invocationObserver_;
        configured->run = core::makeShared<script::ScriptExecutionRun>();
        audit = std::move(configured);
    }
    const auto observeProgram = [audit](const script::ValidatedInterpreterProgram& program,
                                    const core::pmr::String& module,
                                    bool entry,
                                    core::pmr::String& diagnostic) {
        if (!audit)
            return true;
        script::VmError error;
        try {
            if (!audit->observer->linkedProgram({audit->run, program.owner(), module, entry}, error)
                || error.code != script::ScriptDiagnosticCode::None) {
                diagnostic =
                    error.message.empty() ? "SCRIPT-LINKED-PROGRAM-REJECTED" : error.message;
                return false;
            }
        } catch (const std::bad_alloc&) {
            throw;
        } catch (const std::exception& exception) {
            diagnostic = exception.what();
            return false;
        } catch (...) {
            diagnostic = "SCRIPT-LINKED-PROGRAM-OBSERVER-THREW";
            return false;
        }
        return true;
    };

    auto& pluginImporter = *pluginImporter_;
    script::ModuleRegistry modules;
    modules.setCppPluginImporter(&pluginImporter);
    core::pmr::String sourceModuleDiagnostics{&core::defaultCpuMemoryResource()};
    const auto executionStorage = executionStorage_;
    auto sourceResolver =
        [&sources,
            &modules,
            &sourceModuleDiagnostics,
            &pluginImporter,
            &bundle,
            output,
            audit,
            observeProgram,
            executionStorage,
            traceColdCompilation](
            const core::pmr::String& moduleName) -> std::shared_ptr<script::ModuleExports> {
        sourceModuleDiagnostics.clear();
        const auto fail = [&](const char* message) -> std::shared_ptr<script::ModuleExports> {
            sourceModuleDiagnostics = message;
            return nullptr;
        };
        const auto* observed = sources.find(moduleName);
        if (!observed)
            return fail("TOOL-SOURCE-MODULE-NOT-OBSERVED");
        if (observed->absent)
            return nullptr;
        const auto* captured = observed->source();
        if (!captured)
            return fail("TOOL-SOURCE-MODULE-INCOMPLETE");
        const auto& source = *captured;
        traceColdCompilation(moduleName, "parse");
        auto parsed = script::parseSource(source.text, observed->displayName);
        if (!parsed.ok() || !parsed.module) {
            sourceModuleDiagnostics = parsed.ok()
                ? core::pmr::String(
                      "source module parser returned no module", &core::defaultCpuMemoryResource())
                : diagnosticText(parsed.error);
            return nullptr;
        }
        core::pmr::Vector<core::pmr::String> resolving{&core::defaultCpuMemoryResource()};
        core::pmr::String sourceDependencyContract{&core::defaultCpuMemoryResource()};
        resolving.push_back(moduleName);
        if (!mergeSourceClassDependencies(sources,
                parsed.module,
                resolving,
                sourceDependencyContract,
                sourceModuleDiagnostics)) {
            return nullptr;
        }
        traceColdCompilation(moduleName, "analyze");
        const auto analyzed = script::analyze(parsed.module, &modules);
        if (!analyzed.ok()) {
            sourceModuleDiagnostics = diagnosticText(analyzed.error);
            if (!modules.lastDiagnostics().empty()) {
                sourceModuleDiagnostics += "\nmodule loader: ";
                sourceModuleDiagnostics += modules.lastDiagnostics();
            }
            if (!pluginImporter.lastDiagnostics().empty()) {
                sourceModuleDiagnostics += "\nC++ plugin: ";
                sourceModuleDiagnostics += pluginImporter.lastDiagnostics();
            }
            return nullptr;
        }
        core::pmr::String dependencyGraphHash{&core::defaultCpuMemoryResource()};
        core::pmr::String reflectionRegistryHash{&core::defaultCpuMemoryResource()};
        if (!buildModuleInputHashes(parsed.module,
                modules,
                sourceDependencyContract,
                dependencyGraphHash,
                reflectionRegistryHash,
                sourceModuleDiagnostics)) {
            return nullptr;
        }
        auto frontend =
            script::ScriptFrontend::adoptAnalyzedSyntax(parsed.module, moduleName, &modules);
        if (!frontend.ok()) {
            sourceModuleDiagnostics = diagnosticText(frontend.error);
            return nullptr;
        }
        script::ScriptInterpreterPreparedBuildRequest buildRequest;
        buildRequest.source = source.text;
        buildRequest.module = std::move(frontend.module);
        buildRequest.moduleVersion = 1u;
        buildRequest.dependencyGraphHash = dependencyGraphHash;
        buildRequest.reflectionRegistryHash = reflectionRegistryHash;
        traceColdCompilation(moduleName, "lower");
        auto compiled = script::ScriptInterpreterPipeline::buildPrepared(buildRequest);
        if (!compiled.ok()) {
            sourceModuleDiagnostics = diagnosticText(compiled.error);
            return nullptr;
        }

        auto lifetime = core::makeShared<SourceModuleLifetime>();
        auto exports = core::makeShared<script::ModuleExports>();
        exports->moduleVersion = 1u;
        exports->exportContractHash = compiled.typedIr.fingerprint;
        exports->reflectionRegistryHash = reflectionRegistryHash;
        for (const auto& declaration : parsed.module->decls) {
            script::Value value;
            if (constantValue(declaration, value)) {
                exports->symbols[declaration->varName] = std::move(value);
            }
        }
        for (const auto& declaration : parsed.module->decls) {
            if (declaration->kind != script::StmtKind::FuncDecl) {
                continue;
            }
            script::ScriptFunctionContract contract;
            contract.isVariadic = declaration->variadicParam;
            const std::size_t fixedCount = declaration->variadicParam
                ? static_cast<std::size_t>(std::max(0, declaration->variadicParamIndex))
                : declaration->paramTypes.size();
            for (std::size_t index = 0;
                index < fixedCount && index < declaration->paramTypes.size();
                ++index) {
                contract.params.push_back(declaration->paramTypes[index]);
            }
            if (declaration->variadicParam && declaration->variadicParamIndex >= 0
                && static_cast<std::size_t>(declaration->variadicParamIndex)
                    < declaration->paramTypes.size()) {
                contract.params.push_back(declaration
                        ->paramTypes[static_cast<std::size_t>(declaration->variadicParamIndex)]);
            }
            contract.result = declaration->retType;
            exports->scriptFunctionContracts.emplace(declaration->funcName, std::move(contract));
        }
        // Export metadata is now owned independently. Retire construction-only
        // syntax and Typed IR before the required private bytecode snapshot;
        // large class closures must not retain all three representations.
        parsed.module.reset();
        buildRequest.module = {};
        compiled.typedIr = {};
        traceColdCompilation(moduleName, "validate");
        const auto validation =
            script::ValidatedInterpreterProgram::create(compiled.program, lifetime->program);
        if (!validation.ok()) {
            sourceModuleDiagnostics = diagnosticText(validation.diagnostic());
            return nullptr;
        }
        compiled.program = {};
        traceColdCompilation(moduleName, "ready");
        if (!observeProgram(lifetime->program, moduleName, false, sourceModuleDiagnostics))
            return nullptr;
        if (output)
            writeBytecodeModule(bundle, moduleName, lifetime->program.program(), exports.get());
        bindBytecodeExports(lifetime, exports, modules, audit, executionStorage);
        return exports;
    };
    modules.setDeclaredSourceResolver(
        [resolver = std::move(sourceResolver), &sourceModuleDiagnostics](
            const core::pmr::String& name) -> script::ModuleResolution {
            auto exports = resolver(name);
            if (exports)
                return {script::ModuleResolutionStatus::Ready, std::move(exports), {}};
            if (!sourceModuleDiagnostics.empty())
                return {script::ModuleResolutionStatus::Failed, {}, sourceModuleDiagnostics};
            // Only the closed input's observed MissingFile can reach Absent.
            // A late undeclared name is a failure, never permission to read.
            return {};
        });

    traceColdCompilation(sourceName, "parse");
    auto parsed = script::parseSource(source.text, sourceName);
    if (!parsed.ok()) {
        result.diagnostics = diagnosticText(parsed.error);
        return result;
    }
    // The entry script keeps source-module imports as module bindings. Class
    // dependencies are expanded only while compiling the imported source
    // module itself, where inheritance needs one shared Program.
    traceColdCompilation(sourceName, "analyze");
    const auto analyzed = script::analyze(parsed.module, &modules);
    if (!analyzed.ok()) {
        result.diagnostics = diagnosticText(analyzed.error);
        if (!sourceModuleDiagnostics.empty()) {
            result.diagnostics += "\nsource module: ";
            result.diagnostics += sourceModuleDiagnostics;
        }
        if (!modules.lastDiagnostics().empty()) {
            result.diagnostics += "\nmodule loader: ";
            result.diagnostics += modules.lastDiagnostics();
        }
        return result;
    }
    core::pmr::String dependencyGraphHash{&core::defaultCpuMemoryResource()};
    core::pmr::String reflectionRegistryHash{&core::defaultCpuMemoryResource()};
    core::pmr::String sourceDependencyContract{&core::defaultCpuMemoryResource()};
    if (!buildModuleInputHashes(parsed.module,
            modules,
            sourceDependencyContract,
            dependencyGraphHash,
            reflectionRegistryHash,
            result.diagnostics)) {
        return result;
    }
    auto frontend =
        script::ScriptFrontend::adoptAnalyzedSyntax(parsed.module, sourceName, &modules);
    if (!frontend.ok()) {
        result.diagnostics = diagnosticText(frontend.error);
        return result;
    }
    script::ScriptInterpreterPreparedBuildRequest buildRequest;
    buildRequest.source = source.text;
    buildRequest.module = std::move(frontend.module);
    buildRequest.moduleVersion = 1u;
    buildRequest.dependencyGraphHash = dependencyGraphHash;
    buildRequest.reflectionRegistryHash = reflectionRegistryHash;
    traceColdCompilation(sourceName, "lower");
    auto compiled = script::ScriptInterpreterPipeline::buildPrepared(buildRequest);
    if (!compiled.ok()) {
        result.diagnostics = diagnosticText(compiled.error);
        return result;
    }

    parsed.module.reset();
    buildRequest.module = {};
    compiled.typedIr = {};
    traceColdCompilation(sourceName, "validate");
    script::ValidatedInterpreterProgram program;
    const auto validation = script::ValidatedInterpreterProgram::create(compiled.program, program);
    if (!validation.ok()) {
        result.diagnostics = diagnosticText(validation.diagnostic());
        return result;
    }
    compiled.program = {};
    traceColdCompilation(sourceName, "ready");
    if (!observeProgram(program, sourceName, true, result.diagnostics))
        return result;
    if (output) {
        if (!program.program().funcIndex.count(functionName)) {
            result.diagnostics = "SCRIPT-BYTECODE-ENTRY-FUNCTION";
            return result;
        }
        writeBytecodeModule(bundle, {}, program.program(), nullptr);
        *output = bundle.take();
        result.success = true;
        return result;
    }
    script::EvalResult evaluated;
    try {
        evaluated = script::runFunctionByName(program,
            core::pmr::String(functionName, &core::defaultCpuMemoryResource()),
            args,
            &modules,
            audit,
            executionStorage);
    } catch (const std::exception& error) {
        result.diagnostics = error.what();
        return result;
    }
    if (!evaluated.ok()) {
        result.diagnostics = diagnosticText(evaluated.error);
        if (!sourceModuleDiagnostics.empty()) {
            result.diagnostics += "\nsource module: ";
            result.diagnostics += sourceModuleDiagnostics;
        }
        if (evaluated.error.code == script::ScriptDiagnosticCode::HostError
            && !pluginImporter.lastDiagnostics().empty()) {
            if (!result.diagnostics.empty()) {
                result.diagnostics += "\n";
            }
            result.diagnostics += pluginImporter.lastDiagnostics();
        }
        return result;
    }
    result.success = true;
    result.value = evaluated.value;
    return result;
}

ScriptRunResult ScriptToolRunner::runBytecodeFunction(core::ArrayView<const std::uint8_t> bytes,
    const char* functionName,
    const core::pmr::Vector<script::Value>& args)
{
    ScriptRunResult result;
    try {
        if (invocationObserver_)
            throw std::runtime_error("SCRIPT-BYTECODE-INVOCATION-OBSERVER-UNSUPPORTED");
        core::encoding::BinaryReader bundle(bytes);
        if (bytes.size() > script::kBytecodeArchiveLimit || bundle.integer() != bytecodeBundleMagic)
            throw std::runtime_error("SCRIPT-BYTECODE-BUNDLE-VERSION");
        using Image = core::ArrayView<const std::uint8_t>;
        core::pmr::Map<core::pmr::String, Image> images{&core::defaultCpuMemoryResource()};
        Image entry;
        while (bundle.remaining()) {
            auto name = bundle.text(1024);
            auto image = bundle.raw(bundle.integer());
            if (name.empty()) {
                if (bundle.remaining())
                    throw std::runtime_error("SCRIPT-BYTECODE-ENTRY-ORDER");
                entry = image;
                break;
            }
            if (images.size() == maxBundleModules || !images.emplace(std::move(name), image).second)
                throw std::runtime_error("SCRIPT-BYTECODE-MODULE-INDEX");
        }
        if (entry.empty())
            throw std::runtime_error("SCRIPT-BYTECODE-ENTRY-MISSING");
        script::ModuleRegistry modules;
        modules.setCppPluginImporter(pluginImporter_.get());
        const auto storage = executionStorage_;
        modules.setDeclaredSourceResolver(
            [&](const core::pmr::String& name) -> script::ModuleResolution {
                const auto found = images.find(name);
                if (found == images.end())
                    return {script::ModuleResolutionStatus::Failed,
                        {},
                        "SCRIPT-BYTECODE-IMPORT-MISSING"};
                auto exports = core::makeShared<script::ModuleExports>();
                auto lifetime = readBytecodeModule(found->second, *exports);
                if (lifetime->program.program().artifactIdentity.moduleId != name)
                    throw std::runtime_error("SCRIPT-BYTECODE-MODULE-IDENTITY");
                bindBytecodeExports(lifetime, exports, modules, {}, storage);
                return {script::ModuleResolutionStatus::Ready, std::move(exports), {}};
            });
        script::ModuleExports unused;
        const auto program = readBytecodeModule(entry, unused);
        const auto evaluated = script::runFunctionByName(
            program->program, core::pmr::String(functionName), args, &modules, {}, storage);
        if (!evaluated.ok()) {
            result.diagnostics = diagnosticText(evaluated.error);
            if (!modules.lastDiagnostics().empty()) {
                result.diagnostics += "\nmodule loader: ";
                result.diagnostics += modules.lastDiagnostics();
            }
            return result;
        }
        result.success = true;
        result.value = evaluated.value;
    } catch (const std::exception& error) {
        result.diagnostics = error.what();
    }
    return result;
}

ScriptRunResult ScriptToolRunner::runPackageFunction(
    const std::filesystem::path&, const char*, const char*, const core::pmr::Vector<script::Value>&)
{
    ScriptRunResult result;
    result.diagnostics = "dynamic AOT packages require an AotOnly Windows tool build";
    return result;
}

#endif

} // namespace arp::tools::asset_importer
