#pragma once

// Runtime-only parser for the generated AOT v5 package manifest.  This
// header deliberately depends on the stable descriptor contract, not on the
// source compiler, parser, semantic analyzer, typed IR, or AOT code generator.

#include "script/aot/aot_v5.h"

namespace arp::script {

ARP_API ScriptResult parseAotPackageManifestV5(
    const core::pmr::String& yaml, AotPackageManifestV5& output, AotPlatform requiredPlatform);

} // namespace arp::script
