#include "resource/sealed_asset_sources.h"

#include "core/encoding/yaml_contract.h"
#include "core/hash/sha256.h"
#include "core/io/file_io.h"
#include "core/io/filesystem_path.h"

namespace arp::resource {
bool SealedAssetSources::load(
    const std::filesystem::path& directory, Budget budget, core::pmr::String& diagnostic)
try {
    using Y = core::YamlContract;
    const auto fail = [&](const char* id, core::StringView path) {
        diagnostic = id;
        if (!path.empty()) {
            diagnostic += ' ';
            diagnostic += path;
        }
        return false;
    };
    const auto root = std::filesystem::canonical(directory);
    const auto indexPath = std::filesystem::canonical(root / manifest);
    if (!core::FilePath::contains(root, indexPath) || !budget.metadataBytes || !budget.files
        || !budget.fileBytes || !budget.totalBytes)
        return fail("ARP-ASSET-SOURCES-CONTRACT", {});
    const auto metadata = core::readBinaryFile(indexPath, budget.metadataBytes);
    if (!metadata.success || metadata.bytes.empty())
        return fail("ARP-ASSET-SOURCES-INDEX", {});
    const auto index = Y::parseSingleDocument(
        {reinterpret_cast<const char*>(metadata.bytes.data()), metadata.bytes.size()});
    Y::onlyKeys(index, {"type", "contractVersion", "files"});
    const auto& files = Y::sequence(index, "files");
    if (Y::text(index, "type") != "arp.sealed-asset-sources"
        || Y::uint32(index, "contractVersion") != 1 || files.empty() || files.size() > budget.files)
        return fail("ARP-ASSET-SOURCES-CONTRACT", {});
    ResourceSourceSet candidate;
    auto remaining = budget.totalBytes;
    for (const auto& file : files) {
        Y::onlyKeys(file, {"path", "bytes", "sha256"});
        const auto path = Y::text(file, "path");
        const auto sha = Y::text(file, "sha256");
        const auto size = Y::uint64(Y::required(file, "bytes"));
        if (path.find('\0') != path.npos || !core::FilePath::isSafeRelativePath(path, 512u)
            || path == manifest || candidate.find(path) || !core::Sha256::isHexDigest(sha))
            return fail("ARP-ASSET-SOURCES-BINDING", path);
        if (size > budget.fileBytes || size > remaining)
            return fail("ARP-ASSET-SOURCES-BUDGET", path);
        std::error_code error;
        const auto physical =
            std::filesystem::canonical(root / std::filesystem::u8path(path), error);
        if (error || !core::FilePath::contains(root, physical))
            return fail("ARP-ASSET-SOURCES-READ", path);
        auto read = core::readBinaryFile(physical, size ? static_cast<std::size_t>(size) : 1);
        if (!read.success || read.bytes.size() != size
            || !core::Sha256::matchesHexDigest(
                {read.bytes.empty() ? "" : reinterpret_cast<const char*>(read.bytes.data()),
                    read.bytes.size()},
                sha))
            return fail("ARP-ASSET-SOURCES-FINGERPRINT", path);
        ResourceSourceBuffer source;
        source.path = path;
        source.pathScope = core::io::FilePathScope::HostFilesystem;
        source.bytes = std::move(read.bytes);
        if (!candidate.add(std::move(source)))
            return fail("ARP-ASSET-SOURCES-BINDING", path);
        remaining -= static_cast<std::size_t>(size);
    }
    sources_ = std::move(candidate);
    diagnostic.clear();
    return true;
} catch (...) {
    diagnostic = "ARP-ASSET-SOURCES-CONTRACT";
    return false;
}
} // namespace arp::resource
