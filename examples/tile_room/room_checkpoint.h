#pragma once

#include "common/native_startup_files.h"
#include "core/encoding/yaml_contract.h"

namespace arp::examples {
// One immutable arrival per slot. Only a missing record can start a new run.
class RoomCheckpoint final {
public:
    ~RoomCheckpoint();
    bool open(const std::filesystem::path& directory, core::StringView boot);
    bool save(std::uint32_t moves, const core::YamlContract::Node& fields);
    bool poll();
    bool finish();

    bool resumed() const { return resumed_; }

    std::uint32_t moves() const { return moves_; }

    const auto& fields() const { return fields_; }

private:
    void read(core::io::FileReadResult result) noexcept;
    core::pmr::String bootDigest_;
    core::YamlContract::Node fields_;
    core::io::FileVersionToken expected_;
    core::UniquePtr<NativeStartupFiles> files_;
    std::uint32_t moves_ = 0;
    bool pending_ = false, resumed_ = false;
    const char* error_ = nullptr;
};
} // namespace arp::examples
