#include "editor/workspace/editor_script_hybrid_baselines.h"

#include "core/hash/sha256.h"
#include "core/io/staged_directory.h"
#include "core/runtime/work_service.h"
#include "core/text/number_format.h"
#include "scene/script_component_module.h"
#include "script/aot/aot_codegen_v5.h"

#include <fstream>
#include <thread>

namespace arp::editor {
using namespace script;

struct EditorScriptHybridBaselines::Impl final {
    struct Job {
        Config config;
        core::pmr::String key;
        DirectNativeGeneratedModuleV5 generated;
        core::SharedPtr<Artifact> artifact;
        core::pmr::String diagnostic;
        bool complete = false;
    };

    Config config;
    std::thread::id owner = std::this_thread::get_id();
    core::runtime::CompletionQueue completions{{1}};
    core::runtime::WorkService worker{{&completions, 1, 1, false}};
    core::pmr::Vector<core::SharedPtr<Job>> jobs;

    explicit Impl(Config value) : config(std::move(value)) {}

    ~Impl()
    {
        worker.shutdown(core::runtime::WorkShutdownPolicy::Drain);
        completions.dispatch(1);
    }

    static core::runtime::WorkStatus execute(void* context)
    {
        auto& job = *static_cast<Job*>(context);
        try {
            core::CpuMemoryQuotaScope quota(
                core::makeShared<core::CpuMemoryQuota>(job.config.maxBuildBytes));
            auto descriptor = job.config.toolchain;
            const auto input = descriptor.cacheRoot / "editor-input" / std::string(job.key);
            std::filesystem::create_directories(input.parent_path());
            if (!std::filesystem::exists(input)) {
                core::io::StagedDirectory staging;
                if (!staging.begin(input)) {
                    job.diagnostic = staging.diagnostic();
                    return core::runtime::WorkStatus::Failed;
                }
                const auto write = [&](const char* name, const core::pmr::String& bytes) {
                    std::ofstream file(staging.path() / name, std::ios::binary);
                    file.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
                    file.close();
                    return bool(file);
                };
                if (!write("package.aot-v5.yaml", job.generated.manifestYaml)
                    || !write("module.gen.cpp", job.generated.source)
                    || !write("script_aot_v5.gen.h", job.generated.header)) {
                    job.diagnostic = "EDITOR-SCRIPT-HYBRID-GENERATED-INPUT-WRITE";
                    return core::runtime::WorkStatus::Failed;
                }
                if (!staging.publish(std::chrono::milliseconds(500))) {
                    job.diagnostic = "EDITOR-SCRIPT-HYBRID-GENERATED-INPUT-PUBLISH: ";
                    job.diagnostic += staging.diagnostic();
                    return core::runtime::WorkStatus::Failed;
                }
            }
            // The directory name is an identity, not evidence of its contents.
            // Refuse stale/tampered generated inputs before the loader sees them.
            const auto matches = [&](const char* name, const core::pmr::String& expected) {
                std::ifstream file(input / name, std::ios::binary | std::ios::ate);
                if (!file || file.tellg() != static_cast<std::streamoff>(expected.size()))
                    return false;
                file.seekg(0);
                core::pmr::String actual(expected.size(), '\0');
                file.read(actual.data(), static_cast<std::streamsize>(actual.size()));
                return bool(file) && actual == expected;
            };
            if (!matches("package.aot-v5.yaml", job.generated.manifestYaml)
                || !matches("module.gen.cpp", job.generated.source)
                || !matches("script_aot_v5.gen.h", job.generated.header)) {
                job.diagnostic = "EDITOR-SCRIPT-HYBRID-GENERATED-INPUT-MISMATCH";
                return core::runtime::WorkStatus::Failed;
            }
            descriptor.generatedInput = true;
            descriptor.manifest = input / "package.aot-v5.yaml";
            const auto result =
                WindowsDynamicScriptAotPackageLoader().load(descriptor, job.artifact->registry);
            if (!result.status.ok()) {
                job.diagnostic = result.status.diagnostic().message;
                return core::runtime::WorkStatus::Failed;
            }
            job.artifact->identity = result.packageIdentity;
            return core::runtime::WorkStatus::Completed;
        } catch (const std::exception& error) {
            core::CpuMemoryQuotaScope diagnostics(nullptr);
            job.diagnostic = error.what();
            return core::runtime::WorkStatus::Failed;
        }
    }

    static void complete(void* context, core::runtime::WorkResult result)
    {
        auto& job = *static_cast<Job*>(context);
        if (result.status != core::runtime::WorkStatus::Completed && job.diagnostic.empty())
            job.diagnostic = "EDITOR-SCRIPT-HYBRID-BUILD-FAILED";
        job.complete = true;
        job.generated = {};
    }

    static bool imports(void* context, const AotPluginDependencyV5& dependency, VmError*)
    {
        const auto& artifact = *static_cast<Artifact*>(context);
        for (const auto& item : artifact.imports)
            if (item.moduleId == dependency.moduleId
                && item.moduleVersion == dependency.moduleVersion
                && item.exportContractHash == dependency.exportContractHash
                && item.reflectionRegistryHash == dependency.reflectionRegistryHash)
                return true;
        return false;
    }
};

EditorScriptHybridBaselines::EditorScriptHybridBaselines(Config config)
    : impl_(core::makeUnique<Impl>(std::move(config)))
{}

EditorScriptHybridBaselines::~EditorScriptHybridBaselines() = default;

void EditorScriptHybridBaselines::poll()
{
    if (std::this_thread::get_id() == impl_->owner)
        impl_->completions.dispatch(1);
}

bool EditorScriptHybridBaselines::request(const ProjectScriptModule& declaration,
    const core::pmr::String& source,
    ModuleRegistry& registry,
    core::SharedPtr<const Artifact>& output,
    core::pmr::String& diagnostic)
{
    auto& state = *impl_;
    diagnostic.clear();
    if (std::this_thread::get_id() != state.owner || !state.config.maxPackages
        || !state.config.maxBuildBytes || !declaration.authoring) {
        diagnostic = "EDITOR-SCRIPT-HYBRID-HOST-CONFIGURATION";
        return false;
    }
    poll();
    const auto& authoring = *declaration.authoring;
    DirectNativeCodegenOptionsV5 options;
    const auto composed = ScriptComponentModule::compose(source);
    options.packageId = "editor-hybrid";
    options.sourceHash = core::Sha256::hexDigest(composed);
    options.platforms = AotPlatform::Windows;
    options.budget = authoring.execution;
    core::pmr::String graph, bindings;
    for (const auto& import : authoring.imports) {
        const auto module = registry.findLoadedModule(import);
        if (!module) {
            diagnostic = "EDITOR-SCRIPT-HYBRID-IMPORT-UNAVAILABLE";
            return false;
        }
        graph += import + ":";
        core::appendUnsigned(graph, module->moduleVersion);
        graph += ';';
        bindings += module->exportContractHash + module->reflectionRegistryHash;
        AotPluginDependencyManifestV5 dependency;
        dependency.moduleId = import;
        dependency.moduleVersion = module->moduleVersion;
        dependency.exportContractHash = module->exportContractHash;
        dependency.reflectionRegistryHash = module->reflectionRegistryHash;
        options.pluginDependencies.push_back(std::move(dependency));
    }
    options.dependencyGraphHash = core::Sha256::hexDigest(graph);
    options.reflectionRegistryHash = core::Sha256::hexDigest(bindings);
    options.hostContractHash = options.reflectionRegistryHash;
    core::pmr::String identity(declaration.id + ":" + options.sourceHash
        + options.dependencyGraphHash + options.reflectionRegistryHash);
    identity += kDirectNativeLoweringRevisionV5;
    for (const std::uint64_t budget : {options.budget.instructionLimit,
             std::uint64_t(options.budget.recursionLimit),
             std::uint64_t(options.budget.maxFrameValues),
             std::uint64_t(options.budget.maxContainerValues),
             std::uint64_t(options.budget.maxCallArguments),
             std::uint64_t(options.budget.maxContinuationFrames),
             options.budget.maxMemoryBytes}) {
        identity += ':';
        core::appendUnsigned(identity, budget);
    }
    // Sha256's public textual identity is prefixed "sha256:"; directory names
    // use its exact hexadecimal payload, never the colon-bearing identity.
    const auto key = core::Sha256::hexDigest(identity).substr(7);
    for (const auto& job : state.jobs) {
        if (job->key != key)
            continue;
        if (!job->complete)
            diagnostic = pendingDiagnostic;
        else if (!job->diagnostic.empty())
            diagnostic = job->diagnostic;
        else {
            output = job->artifact;
            return true;
        }
        return false;
    }
    for (const auto& job : state.jobs)
        if (!job->complete) {
            diagnostic = pendingDiagnostic;
            return false;
        }
    if (state.jobs.size() >= state.config.maxPackages) {
        diagnostic = "EDITOR-SCRIPT-HYBRID-PACKAGE-BUDGET";
        return false;
    }
    core::CpuMemoryQuotaScope quota(
        core::makeShared<core::CpuMemoryQuota>(state.config.maxBuildBytes));
    const auto frontend =
        ScriptFrontend::compile(composed, declaration.id + ".arp", declaration.id, &registry);
    if (!frontend.ok()) {
        diagnostic = frontend.error.message;
        return false;
    }
    const auto lowered = ScriptLowerer::lower(frontend.module);
    if (!lowered.ok()) {
        diagnostic = lowered.error.message;
        return false;
    }
    HybridModuleContract contract;
    const auto built = HybridModuleContract::build(frontend.module, lowered.module, contract);
    if (!built.ok()) {
        diagnostic = built.diagnostic().message;
        return false;
    }
    options.hybridContract = &contract;
    options.packageIdentity = "editor-hybrid-" + key;
    auto job = core::makeShared<Impl::Job>();
    job->config = state.config;
    job->key = key;
    job->generated = generateDirectNativeModuleV5(lowered.module, options);
    if (!job->generated.ok()) {
        diagnostic = job->generated.error.message;
        return false;
    }
    job->artifact = core::makeShared<Artifact>();
    job->artifact->imports = options.pluginDependencies;
    job->artifact->registry.setPluginDependencyResolver(&Impl::imports, job->artifact.get());
    state.jobs.push_back(job);
    if (!state.worker.submit({&Impl::execute, job.get(), &Impl::complete, job.get(), {}})
            .accepted()) {
        state.jobs.pop_back();
        diagnostic = "EDITOR-SCRIPT-HYBRID-WORK-REJECTED";
        return false;
    }
    diagnostic = pendingDiagnostic;
    return false;
}
} // namespace arp::editor
