#pragma once

#include "editor/workspace/editor_scene_script_codec.h"
#include "editor/workspace/editor_script_hybrid_baselines.h"

namespace arp::editor {

// Initial bounded Editor authoring profile, not a runtime/game budget and not
// inferred from file size. Project modules keep their own explicit budgets.
class EditorSceneScriptPolicy final {
public:
    // Set by the desktop host before opening projects, never by project YAML.
    inline static core::SharedPtr<EditorScriptHybridBaselines> hybridBaselines;

    static EditorScriptArchiveBudget fields()
    {
        return {256 * 1024, 64, 4 * 1024 * 1024, reflection::SerializationOptions{}};
    }

    static constexpr std::uint64_t documentPreparationBytes = 64 * 1024 * 1024;
    // Exact public Scene script configuration limits shared with REST/MCP.
    static constexpr std::size_t resourceIdentityBytes = 36, scriptTypeBytes = 128;

    static EditorSceneScriptInputs inputs(
        const std::filesystem::path& root, const ProjectManifest& project)
    {
        return {root,
            project,
            {16 * 1024 * 1024, {4, 1024 * 1024}, hybridBaselines},
            fields(),
            documentPreparationBytes};
    }
};

} // namespace arp::editor
