#include "room_checkpoint.h"

#include "core/encoding/yaml_contract.h"
#include "core/hash/sha256.h"
#include "core/io/file_save_contract.h"

#include <chrono>
#include <cstdio>
#include <thread>

namespace arp::examples {
using namespace core::io;
using Y = core::YamlContract;

namespace {
constexpr std::size_t recordBudget = 4096;
constexpr const char* filename = "arrival.yaml";
constexpr const char* type = "arp.tile-room-checkpoint";

core::pmr::String encode(
    const core::pmr::String& digest, std::uint32_t moves, const Y::Node& fields)
{
    auto record = Y::Node::mapping();
    record["type"] = type;
    record["contractVersion"] = fields.is_null() ? 1 : 2;
    if (!fields.is_null())
        record["scriptFields"] = fields;
    record["bootSha256"] = digest.c_str();
    record["checkpoint"] = "Arrival";
    record["moves"] = moves;
    record["checksum"] = core::Sha256::hexDigest(Y::serialize(record)).c_str();
    return Y::serialize(record);
}
} // namespace

RoomCheckpoint::~RoomCheckpoint()
{
    // Dispatch callbacks target this object, not scene objects or the renderer.
    if (files_)
        files_->runtime().shutdown();
}

bool RoomCheckpoint::open(const std::filesystem::path& directory, core::StringView boot)
{
    bootDigest_ = core::Sha256::hexDigest(boot);
    std::error_code error;
    std::filesystem::create_directories(directory, error);
    if (error)
        return false;
    NativeStartupFileDesc desc;
    desc.directory = directory;
    desc.mountName = "tile-room-save";
    desc.maxFileBytes = recordBudget;
    desc.allowObservedBaselineReplace = true;
    desc.maxBackendSaveScratchBytes = 65536;
    files_ = core::makeUnique<NativeStartupFiles>(std::move(desc),
        NativeStartupFileDiagnostics{
            "PLAYER-SAVE-CONFIG", "PLAYER-SAVE-MOUNT", "PLAYER-SAVE-RUNTIME"});
    FileReadRequest request;
    request.contractVersion = 1;
    request.pathScope = FilePathScope::MountedResource;
    request.mount = files_->mount();
    request.path = filename;
    request.maxBytes = recordBudget;
    pending_ = true;
    const auto status = files_->runtime().fileService().read(request,
        {[](void* context, FileReadResult result) {
             static_cast<RoomCheckpoint*>(context)->read(std::move(result));
         },
            this});
    return status == FileIoStatus::Accepted && finish();
}

void RoomCheckpoint::read(FileReadResult result) noexcept
{
    pending_ = false;
    if (result.status == FileIoStatus::MissingFile)
        return;
    if (result.status != FileIoStatus::Success) {
        error_ = "PLAYER-SAVE-READ";
        return;
    }
    error_ = "PLAYER-SAVE-CORRUPT";
    try {
        const core::StringView bytes(
            reinterpret_cast<const char*>(result.bytes.data()), result.bytes.size());
        const auto record = Y::parseSingleDocument(bytes);
        Y::onlyKeys(record,
            {"type",
                "contractVersion",
                "bootSha256",
                "checkpoint",
                "moves",
                "checksum",
                "scriptFields"});
        const bool hasFields = record.contains("scriptFields");
        if (Y::text(record, "type") != type
            || Y::uint32(record, "contractVersion") != (hasFields ? 2u : 1u)
            || Y::text(record, "checkpoint") != "Arrival") {
            error_ = "PLAYER-SAVE-CONTRACT";
            return;
        }
        if (hasFields) {
            fields_ = Y::required(record, "scriptFields");
            if (!fields_.is_mapping() || fields_.empty())
                return;
        }
        const auto digest = Y::text(record, "bootSha256");
        const auto moves = Y::uint32(record, "moves");
        constexpr core::StringView prefix = "sha256:";
        if (digest.compare(0, prefix.size(), prefix) != 0
            || !core::Sha256::isHexDigest(core::StringView(digest).substr(prefix.size())) || !moves
            || encode(digest, moves, fields_) != bytes)
            return;
        if (digest != bootDigest_) {
            error_ = "PLAYER-SAVE-RELEASE-MISMATCH";
            return;
        }
        moves_ = moves;
        resumed_ = true;
        error_ = nullptr;
    } catch (...) {
        error_ = "PLAYER-SAVE-CORRUPT";
    }
}

bool RoomCheckpoint::save(std::uint32_t moves, const Y::Node& fields)
{
    if (!moves || resumed_ || pending_ || moves_ || error_)
        return false;
    const auto text = encode(bootDigest_, moves, fields);
    if (text.size() > recordBudget) {
        std::fputs("PLAYER-SAVE-BUDGET\n", stderr);
        return false;
    }
    FileSaveRequest request;
    request.pathScope = FilePathScope::MountedResource;
    request.mount = files_->mount();
    request.path = filename;
    request.maxWriteBytes = recordBudget;
    request.precondition = FileSavePrecondition::MustBeMissing;
    request.bytes.assign(text.begin(), text.end());
    expected_ = FileSaveContract::contentVersion(request);
    moves_ = moves;
    pending_ = true;
    const auto status = files_->runtime().fileService().save(std::move(request),
        {[](void* context, FileSaveResult result) {
             auto& self = *static_cast<RoomCheckpoint*>(context);
             self.pending_ = false;
             if (result.status != FileIoStatus::Success
                 || result.deliveryStatus != FileIoStatus::Success
                 || result.commitState != FileCommitState::Committed || result.receipt.valid()
                 || result.committedVersion != self.expected_)
                 self.error_ = "PLAYER-SAVE-COMMIT";
             else
                 std::printf("PLAYER-SAVE-COMMITTED checkpoint=Arrival moves=%u\n", self.moves_);
         },
            this});
    if (status != FileIoStatus::Accepted) {
        pending_ = false;
        error_ = "PLAYER-SAVE-SUBMIT";
        return false;
    }
    return true;
}

bool RoomCheckpoint::poll()
{
    if (pending_ && !files_->runtime().dispatch().success())
        error_ = "PLAYER-SAVE-DISPATCH";
    if (error_)
        std::fprintf(stderr, "%s\n", error_);
    return !error_;
}

bool RoomCheckpoint::finish()
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (pending_) {
        if (!poll())
            return false;
        if (std::chrono::steady_clock::now() >= deadline) {
            std::fputs("PLAYER-SAVE-TIMEOUT\n", stderr);
            return false;
        }
        std::this_thread::yield();
    }
    return !error_;
}
} // namespace arp::examples
