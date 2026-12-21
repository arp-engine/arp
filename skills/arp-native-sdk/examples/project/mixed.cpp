#if defined(ARP_CHECK_SCRIPT_SOURCE)
#include "core/io/file_io.h"
#else
#include "logic.h"
#endif
#include "core/encoding/json_document.h"
#include "core/hash/sha256.h"
#include "core/io/filesystem_path.h"
#include "scene/script_world_bindings.h"
#include "script/runtime/script_session.h"

#include <algorithm>
#include <charconv>
#include <cstdio>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>
#include <string_view>
#include <tuple>

namespace {
using namespace arp;
using namespace arp::script;

// Report the compiled contract, not a second parser for the source language.
int describe(const ScriptSession& session, const ModuleExports& scene, std::string_view source)
{
    using Allocator = core::json::CoreJsonAllocator;
    using Buffer = rapidjson::GenericStringBuffer<rapidjson::UTF8<>, Allocator>;
    Buffer buffer(&core::json::jsonAllocator());
    rapidjson::Writer<Buffer, rapidjson::UTF8<>, rapidjson::UTF8<>, Allocator> out(
        buffer, &core::json::jsonAllocator());
    const auto type = [&](const TypedIrTypeRef& value) {
        out.StartObject();
        out.Key("kind");
        switch (value.kind) {
        case TypedIrType::Any:
            out.String("any");
            break;
        case TypedIrType::Int:
            out.String("int");
            break;
        case TypedIrType::Int64:
            out.String("int64");
            break;
        case TypedIrType::Float:
            out.String("float");
            break;
        case TypedIrType::Bool:
            out.String("bool");
            break;
        case TypedIrType::String:
            out.String("string");
            break;
        case TypedIrType::Bytes:
            out.String("bytes");
            break;
        case TypedIrType::Object:
            out.String("object");
            break;
        case TypedIrType::List:
            out.String("list");
            break;
        case TypedIrType::Dict:
            out.String("dict");
            break;
        case TypedIrType::Function:
            out.String("function");
            break;
        case TypedIrType::Class:
            out.String("class");
            break;
        }
        out.Key("nullable");
        out.Bool(value.nullable);
        if (!value.className.empty()) {
            out.Key("className");
            out.String(value.className.c_str());
        }
        out.EndObject();
    };
    const auto& module = session.typedIr();
    out.StartObject();
    out.Key("type");
    out.String("arp.mixed-entries/1");
    out.Key("module");
    out.String(module.moduleId.c_str());
    out.Key("initializer");
    out.String(module.moduleInitFunctionId.c_str());
    out.Key("sourceSha256");
    out.String(core::Sha256::hexDigest(source).c_str());
    out.Key("sceneContract");
    out.String(scene.exportContractHash.c_str());
    out.Key("host");
    out.String("mixed");
    out.Key("sceneVersion");
    out.Uint(scene.moduleVersion);
    out.Key("sceneRegistry");
    out.String(scene.reflectionRegistryHash.c_str());
    out.Key("imports");
    out.StartArray();
    for (const auto& name : module.dependencies)
        out.String(name.c_str());
    out.EndArray();
    // The module-wide binding table also contains unused exports. Only an
    // instruction carrying the exact binding is evidence of a static reference.
    out.Key("sceneReferences");
    out.StartArray();
    using Contract = decltype(scene.reflectionCallableContracts)::value_type;
    core::pmr::Map<std::string_view, const Contract*> symbols;
    for (const auto& item : scene.reflectionCallableContracts) {
        if (!symbols.emplace(item.second.bindingId, &item).second) {
            std::fputs("ARP-GAME-SCRIPT-BINDING-DUPLICATE\n", stderr);
            return 1;
        }
    }
    for (const auto& f : module.functions) {
        core::pmr::Set<std::tuple<std::string_view, int, int>> sites;
        for (const auto& block : f.blocks) {
            for (const auto& op : block.operations) {
                if (op.callableBindingId.empty())
                    continue;
                const auto symbol = symbols.find(op.callableBindingId);
                if (symbol == symbols.end()
                    || !sites.emplace(op.callableBindingId, op.source.line, op.source.column)
                        .second)
                    continue;
                const auto& [name, binding] = *symbol->second;
                out.StartObject();
                out.Key("symbol");
                out.String(name.c_str());
                out.Key("bindingId");
                out.String(binding.bindingId.c_str());
                out.Key("signatureHash");
                out.String(binding.signatureHash.c_str());
                out.Key("function");
                out.String(f.id.c_str());
                out.Key("line");
                out.Int(op.source.line);
                out.Key("column");
                out.Int(op.source.column);
                out.EndObject();
            }
        }
    }
    out.EndArray();
    out.Key("functions");
    out.StartArray();
    for (const auto& f : module.functions) {
        if (f.id == module.moduleInitFunctionId)
            continue;
        ScriptSession::Entry entry;
        out.StartObject();
        out.Key("id");
        out.String(f.id.c_str());
        out.Key("name");
        out.String(f.name.c_str());
        out.Key("resolved");
        out.Bool(session.resolve(f.id, entry));
        out.Key("generator");
        out.Bool(f.isGenerator);
        out.Key("captures");
        out.Int(f.captureCount);
        out.Key("parameters");
        out.StartArray();
        for (const auto& p : f.signature.parameters)
            type(p);
        out.EndArray();
        out.Key("variadic");
        out.Bool(f.signature.variadic);
        if (f.signature.variadic) {
            out.Key("variadicElement");
            type(f.signature.variadicElement);
        }
        out.Key("result");
        type(f.signature.result);
        out.EndObject();
    }
    out.EndArray();
    out.EndObject();
    return std::puts(buffer.GetString()) < 0 ? 1 : 0;
}

int reward(ScriptSession& session, const core::pmr::Vector<Value>& arguments)
{
    const auto& functions = session.typedIr().functions;
    const auto found = std::find_if(functions.begin(), functions.end(), [](const auto& f) {
        return f.id == "arp-fn:logic/reward";
    });
    ScriptSession::Entry entry;
    if (found == functions.end() || !session.resolve(found->id, entry)) {
        std::fputs("ARP-GAME-SCRIPT-ENTRY logic.arp missing reward\n", stderr);
        return 1;
    }
    const auto& signature = found->signature;
    const auto integer = [](const auto& type) {
        return type.kind == TypedIrType::Int && !type.nullable;
    };
    if (found->isGenerator || found->captureCount || signature.variadic
        || signature.parameters.size() != 2 || !integer(signature.parameters[0])
        || !integer(signature.parameters[1]) || !integer(signature.result)) {
        std::fputs("ARP-GAME-SCRIPT-SIGNATURE logic.arp expected reward(int,int) -> int\n", stderr);
        return 1;
    }
    Value result;
    if (!session.invoke(entry, arguments, result)) {
        std::fprintf(stderr, "ARP-GAME-SCRIPT-REWARD logic.arp %s\n", session.diagnostic().c_str());
        return 1;
    }
    if (!result.is<int>()) {
        std::fputs("ARP-GAME-SCRIPT-RESULT logic.arp reward must return int\n", stderr);
        return 1;
    }
    std::printf("ARP-GAME-REWARD value=%d\n", result.cast<int>());
    return 0;
}
} // namespace

#if defined(ARP_CHECK_SCRIPT_SOURCE)
int wmain(int argc, wchar_t** argv)
#else
int main(int argc, char** argv)
#endif
{
    using namespace arp::script;
#if defined(ARP_CHECK_SCRIPT_SOURCE)
    if (argc < 2) {
        std::fputs("ARP-GAME-SCRIPT-SOURCE expected logic.arp\n", stderr);
        return 2;
    }
    const auto source = arp::core::readTextFile(argv[1], 1024u * 1024u);
    if (!source.success || source.text.find('\0') != arp::core::pmr::String::npos) {
        std::fprintf(stderr, "ARP-GAME-SCRIPT-SOURCE %s\n", source.diagnostics.c_str());
        return 2;
    }
    const auto& gameScript = source.text;
    constexpr int first = 2;
    const auto argument = [&](int i) {
        return core::FilePath::utf8(argv[i]);
    };
#else
    constexpr int first = 1;
    const auto argument = [&](int i) {
        return std::string_view(argv[i]);
    };
#endif
    const bool setup = argc == first + 1 && argument(first) == "--setup";
    const bool inspect = argc == first + 1 && argument(first) == "--describe";
    const bool evaluate = argc == first + 3 && argument(first) == "--reward";
    if (argc != first && !setup && !inspect && !evaluate) {
        std::fputs("ARP-GAME-SCRIPT-ARGS expected [--setup | --describe | --reward SCORE COUNT]\n",
            stderr);
        return 2;
    }
    core::pmr::Vector<Value> arguments;
    if (evaluate) {
        for (int i = first + 1; i < argc; ++i) {
            const auto input = argument(i);
            const auto end = input.data() + input.size();
            int value = 0;
            const auto parsed = std::from_chars(input.data(), end, value);
            if (parsed.ec != std::errc{} || parsed.ptr != end || value < 0) {
                std::fputs("ARP-GAME-SCRIPT-ARGS expected nonnegative integers\n", stderr);
                return 2;
            }
            arguments.emplace_back(value);
        }
    }
    arp::scene::MainSceneRegistry scenes;
    arp::scene::Scene scene("MyGame");
    ScriptPluginRuntimeScope scope;
    if (!arp::scene::ScriptWorldBindings::install(scope, scene, scenes)) {
        std::fputs("ARP-GAME-SCRIPT-BINDINGS\n", stderr);
        return 1;
    }
    ScriptSession session;
    AotExecutionBudgetV5 budget;
    budget.instructionLimit = 100000;
    budget.recursionLimit = 64;
    budget.maxContainerValues = 1024;
    budget.maxCallArguments = 16;
    budget.maxFrameValues = 1024;
    budget.maxMemoryBytes = 16 * 1024 * 1024;
    budget.maxContinuationFrames = 64;
    Value result;
    const char* entryName = inspect || evaluate ? nullptr : "create";
    if (!session.build(gameScript, "logic", scope.modules(), {"arp_scene"}, budget, entryName)) {
        std::fprintf(stderr, "ARP-GAME-SCRIPT-BUILD logic.arp %s\n", session.diagnostic().c_str());
        return 1;
    }
    if (inspect) {
        const auto module = scope.modules().findLoadedModule("arp_scene");
        if (!module) {
            std::fputs("ARP-GAME-SCRIPT-BINDINGS\n", stderr);
            return 1;
        }
        return describe(session, *module, gameScript);
    }
    if (evaluate)
        return reward(session, arguments);
    if (setup) {
        ScriptSession::Entry entry;
        if (!session.resolve("arp-fn:logic/setup", entry)) {
            std::fputs("ARP-GAME-SCRIPT-ENTRY logic.arp missing setup\n", stderr);
            return 1;
        }
        if (!session.invokeProcedure(entry, {})) {
            std::fprintf(
                stderr, "ARP-GAME-SCRIPT-SETUP logic.arp %s\n", session.diagnostic().c_str());
            return 1;
        }
    }
    if (!session.call("create", {}, result)) {
        std::fprintf(stderr, "ARP-GAME-SCRIPT-CALL logic.arp %s\n", session.diagnostic().c_str());
        return 1;
    }
    if (!result.is<int>()) {
        std::fputs("ARP-GAME-SCRIPT-RESULT logic.arp create must return int\n", stderr);
        return 1;
    }
    std::printf(
        "ARP-GAME-READY mixed value=%d objects=%zu\n", result.cast<int>(), scene.objects().size());
    return 0;
}
