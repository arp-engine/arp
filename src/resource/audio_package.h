#pragma once

#include "audio/audio_importer.h"
#include "core/memory/cpu_allocator.h"

#include <cstdint>
#include <filesystem>

namespace arp::resource {

constexpr std::uint32_t kAudioPackageVersion = 1u;

struct AudioPackagePlayback {
    bool loop = false;
    std::uint64_t loopStartFrame = 0u;
    std::uint64_t loopEndFrame = 0u;
};

struct AudioPackageData {
    core::pmr::Vector<float> samples{&core::defaultCpuMemoryResource()};
    std::uint32_t channels = 0u;
    AudioPackagePlayback playback{};
};

struct AudioPackageResult {
    bool success = false;
    AudioPackageData data{};
    core::pmr::String diagnostics{&core::defaultCpuMemoryResource()};
};

ARP_API AudioPackageResult readAudioPackage(
    const std::filesystem::path& path, std::size_t maxPayloadBytes);
ARP_API AudioPackageResult readAudioPackage(
    core::ArrayView<const std::uint8_t> bytes, std::size_t maxPayloadBytes);
ARP_API core::pmr::String writeAudioPackage(
    const std::filesystem::path& path, const AudioPackageData& data);

// Store the source bitstream intact. Decode to mixer PCM only at admission.
ARP_API core::pmr::String writeEncodedAudioPackage(
    const std::filesystem::path& path, const audio::AudioMemoryImportDesc& source);

} // namespace arp::resource
