#include "core/io/file_io.h"
#include "editor/project/project_scene_authoring.h"
#include "scene/script_component_persistence.h"
#include "tests/fixtures/script_component_fixture.h"

#include <cstdio>

int wmain(int argc, wchar_t** argv)
{
    using namespace arp;
    if (argc != 3 && argc != 4)
        return 2;
    tests::ScriptComponentFixture fixture;
    if (!fixture.install())
        return 1;
    const auto source = core::readTextFile(std::filesystem::path(argv[1]), 65536);
    auto module = core::makeShared<script::ScriptComponentModule>();
    if (!source.success
        || !module->load(source.text,
            "demo",
            "d7b5db04-cca7-444a-8ed7-20c96fff9f6a",
            1,
            fixture.scope.modules(),
            {"arp_scene"},
            tests::ScriptComponentFixture::budget(),
            8)) {
        std::fprintf(stderr, "%s\n", module->diagnostic().c_str());
        return 1;
    }
    scene::Scene authored(
        "Before runtime", scene::SceneId::fromValue(1), scene::SceneExecutionMode::Passive);
    auto& owner = authored.createObject("Test owner");
    scene::SceneComponentFactory factory;
    auto component = module->create(owner, "DemoBehaviour", false);
    if (!component || !script::registerScriptComponentPersistence(factory, module))
        return 1;
    if (argc == 4) {
        const auto input = core::readTextFile(std::filesystem::path(argv[3]), 4096);
        auto state = component->scriptInstance();
        const auto* entry = factory.persistence(*component);
        const auto fields = entry && entry->descriptor ? entry->descriptor(*component) : nullptr;
        reflection::SerializationArchive archive;
        try {
            if (!input.success || !fields
                || !archive.readValue(
                    *fields, core::YamlContract::parseSingleDocument(input.text), state)) {
                std::fprintf(stderr, "ARP-ROOM-STATE-INITIAL %s\n", archive.diagnostics().c_str());
                return 1;
            }
        } catch (...) {
            std::fputs("ARP-ROOM-STATE-INITIAL\n", stderr);
            return 1;
        }
    }
    owner.addComponent(std::move(component));
    core::pmr::String diagnostic;
    if (!editor::ProjectSceneAuthoring::exportScene(authored,
            factory,
            "53d7c757-565d-4cec-9e76-f0e4e3c3fdfe",
            std::filesystem::path(argv[2]),
            diagnostic)) {
        std::fprintf(stderr, "%s\n", diagnostic.c_str());
        return 1;
    }
    return 0;
}
