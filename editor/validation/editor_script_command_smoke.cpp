#include "editor/validation/editor_script_command_smoke.h"

#include "editor/tests/fixtures/recovery_fixture.h"
#include "editor/tests/fixtures/source_scene_shell_fixture.h"
#include "editor/workspace/editor_shell.h"

#include <cstdio>
#include <thread>

namespace arp::editor {
namespace {
// Owns the temporary source and FileService until after the rendered Shell dies.
// A short-lived smoke-local fixture would leave the Shell's borrowed IO invalid.
class HybridCaptureFixture final {
public:
    testfixtures::sources::FixtureSource source;
    std::optional<testfixtures::sources::Host> host;

    HybridCaptureFixture()
    {
        for (auto& module : source.fixture.files.manifest.scriptModules) {
            module.authoring->executionMode = ProjectScriptAuthoring::Mode::Hybrid;
            module.authoring->maxRetainedVersions = 8;
        }
        core::pmr::String encoded;
        ProjectDiagnostic diagnostic;
        testfixtures::check(
            ProjectManifestCodec::encode(source.fixture.files.manifest, encoded, diagnostic));
        source.write("project.arp.yaml", encoded);
        host.emplace(source, 1, std::string_view{}, true);
    }

    bool finish(EditorShell& shell, core::pmr::String& diagnostic, std::uint64_t sceneTask = 0)
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(300);
        do {
            host->queue.dispatch(8);
            shell.pollTasks();
            auto state = testfixtures::sources::Host::state(shell);
            if (sceneTask) {
                auto result = testfixtures::sources::Host::command(
                    shell, GetScenePersistenceTaskQuery{sceneTask})
                                  .snapshot;
                if (result.scenePersistenceTaskStatus != ScenePersistenceTaskStatus::Pending) {
                    diagnostic = result.scenePersistenceTaskDiagnostic;
                    return result.scenePersistenceTaskStatus
                        == ScenePersistenceTaskStatus::Succeeded;
                }
            } else if (state.projectIoTaskStatus != ProjectIoStatus::Pending) {
                diagnostic = state.projectIoDiagnostic;
                return state.projectIoTaskStatus == ProjectIoStatus::Succeeded;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        } while (std::chrono::steady_clock::now() < deadline);
        diagnostic = "EDITOR-HYBRID-CAPTURE-PREPARATION-DEADLINE";
        return false;
    }
};
} // namespace

bool EditorScriptCommandSmoke::runHybrid(EditorShell& shell,
    std::string_view scenario,
    std::shared_ptr<void>& fixtureLifetime,
    core::pmr::String& diagnostic)
{
    if (scenario != "script_hybrid_before" && scenario != "script_hybrid_after")
        return false;
    auto fixture = core::makeShared<HybridCaptureFixture>();
    fixtureLifetime = fixture;
    fixture->host->open(shell);
    const auto task = testfixtures::sources::Host::begin(shell, "scene.yaml");
    if (!fixture->finish(shell, diagnostic, task))
        return false;
    auto catalog = shell.sceneDocument().scriptCatalog();
    auto* module = catalog->modules().entries().front().module.get();
    auto& session = module->session();
    auto receiver = shell.sceneDocument()
                        .scene()
                        .findComponent(fixture->source.fixture.scriptId)
                        ->scriptInstance();
    script::Value result;
    if (!session.call("hybrid_a", {}, result)) {
        diagnostic = session.diagnostic();
        return false;
    }
    if (shell.sceneDocument().scene().name() != "Hybrid before") {
        diagnostic = "EDITOR-HYBRID-CAPTURE-BASELINE-RESULT";
        return false;
    }
    if (scenario == "script_hybrid_after") {
        testfixtures::sources::Host::command(shell, OpenScriptCommand{"primary.arp"});
        if (!fixture->finish(shell, diagnostic))
            return false;
        core::pmr::String patched(testfixtures::Fixture::primarySource);
        const auto site = patched.find("return hybrid_c()");
        if (site == core::pmr::String::npos)
            return false;
        patched.replace(
            site, std::string_view("return hybrid_c()").size(), "return \"Hybrid after\"");
        testfixtures::sources::Host::command(
            shell, ReplaceScriptTextCommand(shell.activeScriptDocumentId(), patched));
        testfixtures::sources::Host::command(
            shell, SaveScriptCommand{shell.activeScriptDocumentId()});
        if (!fixture->finish(shell, diagnostic))
            return false;
        testfixtures::sources::Host::command(shell, ReloadSceneScriptsCommand{});
        if (!fixture->finish(shell, diagnostic))
            return false;
        auto* current =
            shell.sceneDocument().scene().findComponent(fixture->source.fixture.scriptId);
        if (!current || current->scriptInstance().storageIdentity() != receiver.storageIdentity()) {
            diagnostic = "EDITOR-HYBRID-CAPTURE-INSTANCE-REPLACED";
            return false;
        }
        if (!session.call("hybrid_a", {}, result)) {
            diagnostic = session.diagnostic();
            return false;
        }
        if (shell.sceneDocument().scene().name() != "Hybrid after") {
            diagnostic = "EDITOR-HYBRID-CAPTURE-PATCH-RESULT";
            return false;
        }
    }
    const auto* hybrid = session.hybrid();
    if (!hybrid || !hybrid->nativeInvocations()
        || (scenario == "script_hybrid_after" && !hybrid->interpreterInvocations()))
        return false;
    for (const auto& plan : hybrid->executionPlan())
        std::printf("HYBRID_CAPTURE version=%llu function=%s backend=%s reason=%s artifact=%s\n",
            static_cast<unsigned long long>(hybrid->version()),
            plan.functionId.c_str(),
            plan.backend == script::HybridFunctionBackend::Native ? "Native" : "Interpreter",
            plan.reason.c_str(),
            plan.nativeArtifact.c_str());
    std::printf(
        "HYBRID_CAPTURE_PASS scenario=%.*s native=%llu interpreter=%llu instance=preserved\n",
        int(scenario.size()),
        scenario.data(),
        static_cast<unsigned long long>(hybrid->nativeInvocations()),
        static_cast<unsigned long long>(hybrid->interpreterInvocations()));
    shell.activate("workspace_3D");
    shell.selectSceneObject(shell.sceneDocument().scene().rootId().value());
    diagnostic.clear();
    return true;
}

bool EditorScriptCommandSmoke::run(
    EditorShell& shell, std::string_view scenario, core::pmr::String& diagnostic)
{
    diagnostic = "script fixture open rejected: project root must contain the isolated fixture";
    tests::RecoveryFixture files;
    const auto path = files.root / "commands.arp";
    tests::RecoveryFixture::write(path, "# old\n");
    if (!shell.openScriptFile(path))
        return false;
    const auto id = shell.activeScriptDocumentId();
    diagnostic = "script fixture text replacement rejected";
    core::pmr::String contents(8192, ' ');
    constexpr std::string_view prefix =
        "# Saved document fixture (not executed).\n\n\nclass ReceiptProbe:\n    pass\n";
    contents.replace(0, prefix.size(), prefix.data(), prefix.size());
    if (shell.submitCommand(ReplaceScriptTextCommand(id, contents)).status
        != EditorResponseStatus::Completed)
        return false;
    diagnostic = "script fixture output control setup failed";
    if (!shell.runtime()
            .setValue(shell.id("output_status"),
                ui::UiControlValue::fromText(core::pmr::String(32768, 'f')))
            .ok())
        return false;
    const auto before = shell.stateVersion();
    diagnostic =
        "script save did not preserve the committed state and presentation failure receipt";
    EditorResponse saved;
    {
        const auto quota = core::makeShared<core::CpuMemoryQuota>(30000);
        core::CpuMemoryQuotaScope scope(quota);
        saved = shell.submitCommand(SaveScriptCommand{id});
    }
    if (saved.status != EditorResponseStatus::Completed
        || saved.diagnostic != EditorDiagnosticCode::ScriptPresentationFailed
        || saved.stateVersion != before + 1 || shell.scriptDirty()
        || !shell.scriptPresentationFailed() || core::readTextFile(path).text != contents)
        return false;
    if (scenario == "script_closed") {
        diagnostic =
            "script close did not preserve the committed state and presentation failure receipt";
        EditorResponse closed;
        {
            const auto quota = core::makeShared<core::CpuMemoryQuota>(512);
            core::CpuMemoryQuotaScope scope(quota);
            closed = shell.submitCommand(CloseScriptCommand{id, false});
        }
        if (closed.status != EditorResponseStatus::Completed
            || closed.diagnostic != EditorDiagnosticCode::ScriptPresentationFailed
            || shell.openScriptCount() || shell.workspace() != "Game"
            || closed.stateVersion != before + 2 || !shell.scriptPresentationFailed())
            return false;
    } else if (scenario == "script_retry") {
        diagnostic = "script display button retry failed or changed document state";
        const auto version = shell.stateVersion();
        ui::UiControlInteraction click;
        click.kind = ui::UiControlInteractionKind::Click;
        click.widgetId = shell.id("script_presentation_retry");
        if (!shell.runtime().interact(click).ok() || shell.scriptPresentationFailed()
            || shell.stateVersion() != version || shell.scriptDirty())
            return false;
    } else if (scenario != "script_failed")
        return false;
    const bool failed = scenario != "script_retry";
    diagnostic = "script presentation visibility does not match the actual failure state";
    if (shell.runtime().canvas().findWidget(shell.id("script_presentation_failed"))->visible()
            != failed
        || shell.runtime().canvas().findWidget(shell.id("script_presentation_retry"))->visible()
            != failed
        || shell.runtime().canvas().findWidget(shell.id("output_status"))->visible() == failed)
        return false;
    const auto query = shell.submitCommand(GetEditorStateQuery{});
    diagnostic = "script presentation snapshot does not match the actual failure state";
    if (!query.hasSnapshot || query.snapshot.scriptPresentationFailed != failed)
        return false;
    diagnostic.clear();
    std::printf(
        "PASS script native scenario=%.*s: committed state retained, failure/retry visible, no operation replay\n",
        static_cast<int>(scenario.size()),
        scenario.data());
    return true;
}
} // namespace arp::editor
