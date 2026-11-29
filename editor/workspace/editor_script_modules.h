#pragma once

#include "core/concurrency/callback.h"
#include "editor/project/project_input_snapshot.h"
#include "editor/project/project_manifest.h"
#include "editor/project/project_source_session.h"
#include "scene/script_component_persistence.h"

namespace arp::editor {
class EditorScriptHybridBaselines;

// Immutable Editor authoring membership/source snapshot. Components remain the
// engine's ScriptBehaviorComponent; no Editor gameplay host or runtime facade.
class EditorScriptModules final {
public:
    struct Import {
        core::pmr::String id, exportContractHash, reflectionRegistryHash;
        std::uint32_t version = 0;
    };

    struct Entry {
        ProjectScriptModule declaration;
        core::pmr::String source;
        core::pmr::Vector<Import> imports;
        core::SharedPtr<script::ScriptComponentModule> module;
    };

    class HybridUpdate final {
        friend class EditorScriptModules;

        struct Patch {
            core::SharedPtr<script::ScriptComponentModule> module;
            script::ScriptHybridSession::PreparedPatch plan;
        };

        core::pmr::Vector<Patch> patches_;

    public:
        // Validation of all owners precedes the first publication. The editor
        // owns the synchronous boundary; no user code runs between these steps.
        bool validate() const;
        bool publish();
    };

    bool isHybrid() const noexcept;

    // Caller supplies an actual prepared domain registry. No filesystem import
    // resolver, guessed engine bindings, source concatenation or script execution.
    // root is canonical; borrowed domain services must outlive all prepared
    // sessions/components. Retaining exports does not retain their Scene owner.
    static bool prepare(const std::filesystem::path& root,
        const ProjectManifest&,
        script::ModuleRegistry&,
        core::SharedPtr<const EditorScriptModules>& destination,
        core::pmr::String& diagnostic,
        EditorScriptHybridBaselines* baselines = nullptr);

    static bool prepareSources(const ProjectSourceSnapshot&,
        core::io::FileService&,
        std::uint64_t currentEpoch,
        const ProjectManifest&,
        script::ModuleRegistry&,
        core::SharedPtr<const EditorScriptModules>& destination,
        core::pmr::String& diagnostic,
        const EditorScriptModules* previous = nullptr,
        HybridUpdate* update = nullptr,
        EditorScriptHybridBaselines* baselines = nullptr);

    const core::pmr::Vector<Entry>& entries() const noexcept { return entries_; }

    const core::pmr::Vector<ProjectInputBinding>& sources() const noexcept { return sources_; }

    script::ScriptComponentModule* find(const script::ScriptComponentIdentity&) const noexcept;
    // Retained declaration comparison only; source freshness is a separate cold
    // admission. Reuse the Project codec for every module and budget field.
    bool matchesManifest(const ProjectManifest&) const;
    bool verifySources(const std::filesystem::path& root, core::pmr::String& diagnostic) const;
    bool verifySources(const ProjectSourceSnapshot&,
        core::io::FileService&,
        std::uint64_t currentEpoch,
        core::pmr::String& diagnostic) const;

private:
    using SourceReader = core::Callback<bool(
        const ProjectScriptModule&, core::pmr::String&, ProjectInputSnapshot&, core::pmr::String&)>;
    using SourceVerifier = core::Callback<bool(core::pmr::String&)>;
    static bool prepareUsing(const ProjectManifest&,
        script::ModuleRegistry&,
        core::SharedPtr<const EditorScriptModules>&,
        core::pmr::String&,
        ProjectInputSnapshot&,
        SourceReader&,
        SourceVerifier&,
        const ProjectSourceLocation*,
        const EditorScriptModules* previous = nullptr,
        HybridUpdate* update = nullptr,
        EditorScriptHybridBaselines* baselines = nullptr);
    core::pmr::Vector<Entry> entries_;
    core::pmr::Vector<ProjectInputBinding> sources_;
    std::optional<ProjectSourceLocation> sourceLocation_;
};

} // namespace arp::editor
