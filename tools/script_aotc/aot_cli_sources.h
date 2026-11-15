#pragma once

#include "core/io/file_service.h"
#include "script/aot/aot_package.h"

namespace arp::tools::script_aotc {

struct AotCliPreparedSources {
    script::ScriptAotPackageLoadResult loaded;
    core::UniquePtr<script::ScriptSourceSnapshot> sources;
    core::io::FileBackendCapability backend;
    core::io::FileServiceTelemetry telemetry;

    bool ok() const noexcept { return loaded.ok() && sources && sources->sealed(); }
};

// Only prepares input through FileService. The original builder owns all
// compilation, identity, generated contents and output publication semantics.
class AotCliSourcePreparation final {
public:
    static core::UniquePtr<AotCliPreparedSources> load(const std::filesystem::path& manifest,
        std::uint64_t maxManifestBytes,
        script::ScriptSourceBudget sourceBudget);
};

} // namespace arp::tools::script_aotc
