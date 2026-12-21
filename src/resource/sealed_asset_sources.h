#pragma once

#include "resource/resource_manager.h"

#include <filesystem>

namespace arp::resource {

// Relocatable directory of explicit, SHA-256 verified runtime inputs. Consumers
// retain the verified bytes and project them into their own typed loaders.
class ARP_API SealedAssetSources final {
public:
    static constexpr const char* manifest = "asset-sources.json";

    struct Budget {
        std::size_t metadataBytes, files, fileBytes, totalBytes;
    };

    bool load(const std::filesystem::path&, Budget, core::pmr::String& diagnostic);

    const ResourceSourceSet& sources() const noexcept { return sources_; }

private:
    ResourceSourceSet sources_;
};

} // namespace arp::resource
