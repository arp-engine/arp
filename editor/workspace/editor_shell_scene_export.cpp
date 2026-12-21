#include "editor/workspace/editor_scene_script_codec.h"
#include "editor/workspace/editor_scene_script_policy.h"
#include "editor/workspace/editor_shell.h"
#include "scene/script_component_persistence.h"

namespace arp::editor {

EditorCommandOutcome EditorShell::sceneExportTaskSnapshot(std::uint64_t taskId) const
{
    const auto& task = sceneExport_.result();
    if (!taskId || task.taskId != taskId)
        return {false, false, EditorDiagnosticCode::InvalidCommandPayload};
    EditorCommandOutcome result;
    result.stateChanged = false;
    result.hasSnapshot = true;
    appendProjectSnapshot(result.snapshot);
    result.snapshot.workspace = presentationState_.workspace();
    result.snapshot.scene = presentationState_.scene();
    result.snapshot.selection = presentationState_.selection();
    result.snapshot.sceneExportTask = task;
    return result;
}

EditorCommandOutcome EditorShell::exportScene(std::string_view relativeDirectory)
{
    const auto gate = sceneReplacementGate(true);
    if (!gate.success)
        return gate;
    if (!projectManifest_) {
        projectDiagnostic_ = "EDITOR-SCENE-EXPORT-PROJECT-REQUIRED";
        return {false, false, EditorDiagnosticCode::ProjectOperationFailed};
    }
    const auto& id = sceneDocument_.runtimeSceneId();
    if (!resource::isResourceUuid(id)) {
        projectDiagnostic_ = "EDITOR-SCENE-EXPORT-IDENTITY-REQUIRED";
        return {false, false, EditorDiagnosticCode::ProjectOperationFailed};
    }
    if (projectResources_.manager().recordSnapshot(id)) {
        projectDiagnostic_ =
            "EDITOR-SCENE-EXPORT-IDENTITY-CONFLICT: use scene.duplicate for an independent scene; existing package updates require an explicit update transaction";
        return {false, false, EditorDiagnosticCode::ProjectOperationFailed};
    }
    core::pmr::String hash;
    EditorCommandOutcome result;
    result.stateChanged = true;
    result.hasSnapshot = true;
    appendProjectSnapshot(result.snapshot);
    result.snapshot.workspace = presentationState_.workspace();
    result.snapshot.scene = presentationState_.scene();
    result.snapshot.selection = presentationState_.selection();
    ProjectSceneAuthoring::Snapshot snapshot;
    const auto factory = ProjectSceneAuthoring::factory(
        projectResources_.manager(), projectResources_.physicsWorld2D(), projectDiagnostic_);
    core::SharedPtr<script::ScriptComponentModule> module;
    const auto catalog = sceneDocument_.scriptCatalog();
    if (factory && catalog) {
        const auto& modules = catalog->modules();
        const auto& entries = modules.entries();
        if (modules.isHybrid() || entries.size() != 1
            || !modules.matchesManifest(*projectManifest_)) {
            projectDiagnostic_ = "EDITOR-SCENE-EXPORT-SCRIPT-PROFILE-UNSUPPORTED";
            return {false, false, EditorDiagnosticCode::ProjectOperationFailed};
        }
        auto inputs = EditorSceneScriptPolicy::inputs(projectRoot(), *projectManifest_);
        inputs.sources = sceneDocument_.retainedScriptSources();
        if (!EditorSceneScriptCodec::contentHash(sceneDocument_, inputs, hash, projectDiagnostic_))
            return {false, false, EditorDiagnosticCode::ProjectOperationFailed};
        const auto& scene = sceneDocument_.scene();
        if (std::any_of(
                scene.components().begin(), scene.components().end(), [&](const auto& item) {
                    return item.get() != &scene.transform();
                })) {
            projectDiagnostic_ = "EDITOR-SCENE-EXPORT-ROOT-COMPONENTS-UNSUPPORTED";
            return {false, false, EditorDiagnosticCode::ProjectOperationFailed};
        }
        module = entries.front().module;
        if (!script::registerScriptComponentPersistence(*factory, module)) {
            projectDiagnostic_ = "EDITOR-SCENE-EXPORT-SCRIPT-PERSISTENCE";
            return {false, false, EditorDiagnosticCode::ProjectOperationFailed};
        }
    }
    if (!factory
        || (!catalog
            && !EditorSceneAuthoringCodec::contentHash(sceneDocument_, hash, projectDiagnostic_))
        || !ProjectSceneAuthoring::snapshot(
            sceneDocument_.scene(), *factory, id, snapshot, projectDiagnostic_)
        || !sceneExport_.start(projectRoot(),
            *projectManifest_,
            relativeDirectory,
            sceneDocumentEpoch_,
            hash,
            std::move(snapshot),
            projectDiagnostic_,
            &result.snapshot.sceneExportTask,
            std::move(module)))
        return {false, false, EditorDiagnosticCode::ProjectOperationFailed};
    // Acceptance changes observable task/busy state, not the authoring save point.
    result.snapshot.sceneExportPending = true;
    return result;
}

EditorCommandOutcome EditorShell::completeSceneExport()
{
    if (!sceneExport_.finish())
        return {false, false, EditorDiagnosticCode::InvalidCommandPayload};
    // Completion only publishes the worker result. In particular it never saves
    // a later draft or registers resources in a possibly changed project owner.
    return {true, true, EditorDiagnosticCode::None};
}

} // namespace arp::editor
