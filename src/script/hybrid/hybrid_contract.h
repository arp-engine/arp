#pragma once

#include "script/compile/frontend.h"

#include <string_view>

namespace arp::script {

inline constexpr std::uint32_t kScriptHybridContractVersion = 1u;

struct HybridFunctionContract {
    core::pmr::String id;
    core::pmr::String implementationHash;
    core::pmr::String compatibilityHash;
    bool interpreterChain = false;
};

// Canonical, cryptographic metadata for body-only replacement. Artifact identity
// remains a separate mandatory check; a matching function hash cannot replace it.
class ARP_API HybridModuleContract final {
public:
    static ScriptResult build(
        const ScriptTypedModule& source, const TypedIrModule& ir, HybridModuleContract& output);
    ScriptResult accepts(const HybridModuleContract& replacement) const;
    const HybridFunctionContract* find(std::string_view id) const;

    core::pmr::String moduleId;
    core::pmr::String compatibilityHash;
    core::pmr::Vector<HybridFunctionContract> functions;
};

} // namespace arp::script
