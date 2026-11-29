#pragma once

#include "core/memory/cpu_allocator.h"
#include "script/interpreter/eval.h"
#include "script/plugin/cpp_plugin_importer.h"
#if !defined(ARP_SCRIPT_AOT_ONLY_TOOL)
#include "tools/asset_importer/tool_script_sources.h"
#endif

#include <filesystem>

namespace arp::tools::asset_importer {

struct ScriptRunResult {
    bool success = false;
    script::Value value;
    core::pmr::String diagnostics{&core::defaultCpuMemoryResource()};
};

struct ScriptAotToolchain {
    std::filesystem::path aotCompiler;
    std::filesystem::path cxxCompiler;
    std::filesystem::path symbolInspector;
    std::filesystem::path objectInspector;
};

class ScriptToolRunner final {
public:
    void setExecutionStorage(core::storage::Storage storage)
    {
        executionStorage_ = std::move(storage);
    }

    void setInvocationObserver(std::shared_ptr<script::ScriptInvocationObserver> observer)
    {
        invocationObserver_ = std::move(observer);
    }

    ScriptToolRunner(std::filesystem::path projectRoot,
        std::filesystem::path pluginRoot,
        std::filesystem::path cacheRoot,
        std::filesystem::path hostLibrary,
        ScriptAotToolchain aotToolchain = {},
        std::filesystem::path sourceModuleRoot = {});

    ScriptRunResult runFile(
        const std::filesystem::path& scriptPath, const core::pmr::Vector<script::Value>& args = {});

    ScriptRunResult runFileFunction(const std::filesystem::path& scriptPath,
        const char* functionName,
        const core::pmr::Vector<script::Value>& args = {});

#if !defined(ARP_SCRIPT_AOT_ONLY_TOOL)
    ScriptRunResult runPreparedFunction(const ToolScriptSources&,
        const char* functionName,
        const core::pmr::Vector<script::Value>& args = {});
    ScriptRunResult compilePreparedBytecode(
        const ToolScriptSources&, core::pmr::Vector<std::uint8_t>& output);
    ScriptRunResult runBytecodeFunction(core::ArrayView<const std::uint8_t> bytes,
        const char* functionName,
        const core::pmr::Vector<script::Value>& args = {});
#endif

    ScriptRunResult runPackageFunction(const std::filesystem::path& packageManifest,
        const char* moduleId,
        const char* functionName,
        const core::pmr::Vector<script::Value>& args = {});

private:
    std::filesystem::path projectRoot_;
    std::filesystem::path pluginRoot_;
    std::filesystem::path cacheRoot_;
    std::filesystem::path hostLibrary_;
    std::filesystem::path sourceModuleRoot_;
    ScriptAotToolchain aotToolchain_;
    std::shared_ptr<script::ScriptInvocationObserver> invocationObserver_;
    core::storage::Storage executionStorage_;
#if !defined(ARP_SCRIPT_AOT_ONLY_TOOL)
    ScriptRunResult runPreparedFunctionImpl(const ToolScriptSources&,
        const char*,
        const core::pmr::Vector<script::Value>&,
        core::pmr::Vector<std::uint8_t>*);
    core::UniquePtr<script::CppPluginImporter> pluginImporter_;
#endif
};

} // namespace arp::tools::asset_importer
