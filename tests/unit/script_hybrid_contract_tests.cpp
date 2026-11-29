#include "script/hybrid/hybrid_contract.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>

using namespace arp::script;

namespace {
void require(bool condition, const char* message)
{
    if (!condition) {
        std::fprintf(stderr, "%s\n", message);
        std::exit(1);
    }
}

HybridModuleContract build(const char* source, bool reorder = false)
{
    const auto frontend = ScriptFrontend::compile(source, "contract.arp", "contract");
    require(frontend.ok(), frontend.error.message.c_str());
    auto ir = ScriptLowerer::lower(frontend.module);
    require(ir.ok(), ir.error.message.c_str());
    if (reorder) {
        std::reverse(ir.module.functions.begin(), ir.module.functions.end());
        ir.module.moduleVersion = 2;
        for (auto& function : ir.module.functions)
            for (auto& block : function.blocks)
                for (auto& operation : block.operations)
                    operation.source = {"relocated.arp", 100, 50};
        ir.module.fingerprint = computeTypedIrFingerprint(ir.module);
    }
    HybridModuleContract result;
    const auto contract = HybridModuleContract::build(frontend.module, ir.module, result);
    require(contract.ok(), contract.diagnostic().message.c_str());
    return result;
}
} // namespace

int main()
{
    const char* original = "def a(x: int) -> int:\n    return b(x)\n"
                           "def b(x: int) -> int:\n    return x + 1\n";
    auto first = build(original);
    const auto reordered = build(original, true);
    require(first.accepts(reordered).ok(), "reordered artifact remains compatible");
    require(first.find("arp-fn:contract/a")->implementationHash
            == reordered.find("arp-fn:contract/a")->implementationHash,
        "source position, vector position and module version do not affect function identity");
    const auto reorderedSource = build("def b(x: int) -> int:\n    return x + 1\n"
                                       "def a(x: int) -> int:\n    return b(x)\n");
    require(first.accepts(reorderedSource).ok(),
        "harmless source declaration reordering is compatible");
    require(first.find("arp-fn:contract/a")->implementationHash
            == reorderedSource.find("arp-fn:contract/a")->implementationHash,
        "source declaration reordering preserves stable implementation targets");
    const auto changed = build("def a(x: int) -> int:\n    return b(x)\n"
                               "def b(x: int) -> int:\n    return x + 2\n");
    require(first.accepts(changed).ok(), "body-only patch accepted");
    require(first.find("arp-fn:contract/a")->implementationHash
            == changed.find("arp-fn:contract/a")->implementationHash,
        "caller remains unchanged");
    require(first.find("arp-fn:contract/b")->implementationHash
            != changed.find("arp-fn:contract/b")->implementationHash,
        "callee body changes identity");
    const auto loopBreak = build("def probe(n: int) -> int:\n"
                                 "    var i: int = 0\n"
                                 "    while i < n:\n"
                                 "        i = i + 1\n"
                                 "        if i == 2:\n"
                                 "            break\n"
                                 "    return i\n");
    const auto loopContinue = build("def probe(n: int) -> int:\n"
                                    "    var i: int = 0\n"
                                    "    while i < n:\n"
                                    "        i = i + 1\n"
                                    "        if i == 2:\n"
                                    "            continue\n"
                                    "    return i\n");
    require(loopBreak.accepts(loopContinue).ok(), "control-flow body replacement is compatible");
    require(loopBreak.find("arp-fn:contract/probe")->implementationHash
            != loopContinue.find("arp-fn:contract/probe")->implementationHash,
        "branch targets participate in implementation fingerprints");
    const auto incompatible = build("def a(x: int) -> int:\n    return b(x)\n"
                                    "def b(x: int) -> int:\n    return x\n"
                                    "def added() -> int:\n    return 3\n");
    require(!first.accepts(incompatible).ok(), "function set change rejected");
    const auto layout1 = build("class Box:\n    value: int\n");
    const auto layout2 = build("class Box:\n    value: string\n");
    require(!layout1.accepts(layout2).ok(), "field type change rejected");
    const auto async = build("def a(value: any) -> any:\n    return b(value)\n"
                             "def b(value: any) -> any:\n    return await value\n");
    require(async.find("arp-fn:contract/a")->interpreterChain, "await effect propagates to caller");
    for (const auto& function : changed.functions)
        std::printf("HYBRID_DIFF function=%s changed=%d interpreter-chain=%d\n",
            function.id.c_str(),
            first.find(function.id)->implementationHash != function.implementationHash,
            function.interpreterChain);
    return 0;
}
