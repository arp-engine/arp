#include "core/encoding/json_document.h"
#include "core/hash/sha256.h"
#include "core/io/file_io.h"
#include "core/io/filesystem_path.h"
#include "physics/2d/physics_world_2d.h"
#include "scene/script_component_module.h"
#include "scene/script_world_bindings.h"
#include "script/runtime/script_session.h"

#include <algorithm>
#include <cstdio>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>
#include <string_view>

namespace {
using namespace arp;
using Allocator = core::json::CoreJsonAllocator;
using Buffer = rapidjson::GenericStringBuffer<rapidjson::UTF8<>, Allocator>;
using Writer = rapidjson::Writer<Buffer, rapidjson::UTF8<>, rapidjson::UTF8<>, Allocator>;

// Compile the template without calling its initializer. Map only instructions
// with a concrete native binding back to the user's uncomposed logic.arp.
bool references(Writer& out,
    const std::filesystem::path& path,
    script::ModuleRegistry& registry,
    std::string_view host)
{
    const auto source = core::readTextFile(path, 1024u * 1024u);
    if (!source.success || source.text.find('\0') != core::pmr::String::npos)
        return false;
    auto code = host == "mixed" ? source.text : script::ScriptComponentModule::compose(source.text);
    const auto prefix = code.size() - source.text.size();
    const auto lines = std::count(code.begin(), code.begin() + prefix, '\n');
    core::pmr::Vector<core::pmr::String> imports{"arp_scene"};
    if (host == "mixed2d")
        imports.emplace_back("arp_scene2d");
    if (host == "component")
        imports.emplace_back("arp_core");
    script::ScriptSession session;
    script::AotExecutionBudgetV5 budget;
    budget.instructionLimit = 100000;
    budget.recursionLimit = 64;
    budget.maxContainerValues = 1024;
    budget.maxCallArguments = 16;
    budget.maxFrameValues = 1024;
    budget.maxMemoryBytes = 16 * 1024 * 1024;
    budget.maxContinuationFrames = 64;
    if (!session.build(code, "logic", registry, imports, budget, nullptr)) {
        std::fprintf(stderr, "ARP-API-BUILD %s\n", session.diagnostic().c_str());
        return false;
    }
    out.StartObject();
    out.Key("sourceSha256");
    out.String(core::Sha256::hexDigest(source.text).c_str());
    out.Key("sites");
    out.StartArray();
    for (const auto& function : session.typedIr().functions)
        for (const auto& block : function.blocks)
            for (const auto& op : block.operations) {
                // Imports and field loads can carry the same binding as a call.
                if (op.opcode != script::TypedIrOpcode::CallValue || op.callableBindingId.empty()
                    || op.source.line <= lines)
                    continue;
                out.StartObject();
                out.Key("bindingId");
                out.String(op.callableBindingId.c_str());
                out.Key("function");
                out.String(function.id.c_str());
                out.Key("line");
                out.Int(int(op.source.line - lines));
                out.EndObject();
            }
    out.EndArray();
    out.EndObject();
    return true;
}

bool describe(Writer& out, const script::ModuleExports& module)
{
    if (!module.moduleVersion || module.exportContractHash.empty()
        || module.reflectionRegistryHash.empty())
        return false;
    out.StartObject();
    out.Key("moduleVersion");
    out.Uint(module.moduleVersion);
    out.Key("exportContractHash");
    out.String(module.exportContractHash.c_str());
    out.Key("reflectionRegistryHash");
    out.String(module.reflectionRegistryHash.c_str());
    out.Key("requiredServices");
    out.StartObject();
    for (const auto& service : module.requiredServices) {
        out.Key(service.serviceId.c_str());
        out.Uint(service.version);
    }
    out.EndObject();
    out.Key("exports");
    out.StartArray();
    for (const auto& entry : module.symbols)
        out.String(entry.first.c_str());
    out.EndArray();
    out.Key("callables");
    out.StartObject();
    for (const auto& [name, contract] : module.reflectionCallableContracts) {
        if (!contract.valid())
            return false;
        out.Key(name.c_str());
        out.StartObject();
        out.Key("bindingId");
        out.String(contract.bindingId.c_str());
        out.Key("signatureHash");
        out.String(contract.signatureHash.c_str());
        out.Key("arity");
        out.Int(contract.fixedArity);
        out.Key("maySuspend");
        out.Bool(contract.maySuspend);
        out.Key("lifetimeVersion");
        out.Uint(contract.lifetimeVersion);
        out.EndObject();
    }
    out.EndObject();
    out.EndObject();
    return true;
}
} // namespace

int wmain(int argc, wchar_t** argv)
{
    using namespace arp;
    if (argc != 2 && (argc != 4 || std::wstring_view(argv[2]) != L"--references"))
        return 2;
    const auto host = core::FilePath::utf8(argv[1]);
    if (argc == 4 && host != "mixed" && host != "mixed2d" && host != "component")
        return 2;
    const bool physics = host == "mixed2d" || host == "survivors";
    if (!physics && host != "mixed" && host != "component" && host != "window2d"
        && host != "skyrelay") {
        std::fputs("ARP-API-UNKNOWN-HOST\n", stderr);
        return 2;
    }
    scene::MainSceneRegistry scenes;
    scene::Scene scene("Catalog");
    physics2d::WorldConfig config{{0, 0}, 32, 32, 8, 32, 64, 32, 16, 4, 1.f / 60};
    physics2d::PhysicsWorld2D world(config);
    script::ScriptPluginRuntimeScope scope;
    const bool installed = physics
        ? scene::ScriptWorldBindings::install2D(scope, scene, scenes, world)
        : host == "component" ? scene::ScriptWorldBindings::installWithCore(scope, scene, scenes)
                              : scene::ScriptWorldBindings::install(scope, scene, scenes);
    if (!installed) {
        std::fputs("ARP-API-REGISTRATION\n", stderr);
        return 1;
    }
    Buffer buffer(&core::json::jsonAllocator());
    Writer out(buffer, &core::json::jsonAllocator());
    if (argc == 4) {
        if (!references(out, argv[3], scope.modules(), host)) {
            std::fputs("ARP-API-SCRIPT-REFERENCES\n", stderr);
            return 1;
        }
        return std::fwrite(buffer.GetString(), 1, buffer.GetSize(), stdout) == buffer.GetSize() ? 0
                                                                                                : 1;
    }
    out.StartObject();
    for (const auto* name : {"arp_scene", "arp_scene2d", "arp_core"}) {
        const auto module = scope.modules().findLoadedModule(name);
        if (!module)
            continue;
        out.Key(name);
        if (!describe(out, *module)) {
            std::fputs("ARP-API-BINDING-CONTRACT\n", stderr);
            return 1;
        }
    }
    out.EndObject();
    return std::fwrite(buffer.GetString(), 1, buffer.GetSize(), stdout) == buffer.GetSize() ? 0 : 1;
}
