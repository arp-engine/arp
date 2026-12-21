#include "resource/audio_package.h"

#include "audio/audio_system.h"
#include "core/hash/stable_hash.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <fstream>
#include <limits>

namespace arp::resource {
namespace {
constexpr std::size_t kHeaderBytes = 64u;
constexpr char kMagic[8] = {'A', 'R', 'P', 'A', 'U', 'D', '0', '1'};
constexpr std::uint32_t kEncodedVersion = 2u;
constexpr std::uint32_t kWave = 1u, kMp3 = 2u;
constexpr auto kFrameBytes = audio::kAudioOutputChannels * sizeof(float);
constexpr std::size_t kEncodedDecoderBudget = 8u * 1024u * 1024u;

void appendU32(core::pmr::Vector<std::uint8_t>& bytes, std::uint32_t value)
{
    for (int i = 0; i < 4; ++i)
        bytes.push_back(static_cast<std::uint8_t>(value >> (i * 8)));
}

void appendU64(core::pmr::Vector<std::uint8_t>& bytes, std::uint64_t value)
{
    for (int i = 0; i < 8; ++i)
        bytes.push_back(static_cast<std::uint8_t>(value >> (i * 8)));
}

using PackageHeader = std::array<std::uint8_t, kHeaderBytes>;

bool readU32(const PackageHeader& bytes, std::size_t& at, std::uint32_t& value)
{
    if (at + 4u > bytes.size())
        return false;
    value = 0u;
    for (int i = 0; i < 4; ++i)
        value |= static_cast<std::uint32_t>(bytes[at++]) << (i * 8);
    return true;
}

bool readU64(const PackageHeader& bytes, std::size_t& at, std::uint64_t& value)
{
    if (at + 8u > bytes.size())
        return false;
    value = 0u;
    for (int i = 0; i < 8; ++i)
        value |= static_cast<std::uint64_t>(bytes[at++]) << (i * 8);
    return true;
}

std::uint64_t payloadHash(const void* data, std::size_t bytes)
{
    core::StableHash64 hash;
    hash.appendBytes(data, bytes);
    return hash.value();
}

core::pmr::String writeBytes(const std::filesystem::path& path,
    const core::pmr::Vector<std::uint8_t>& header,
    core::ArrayView<const std::uint8_t> payload)
{
    if (payload.size() > static_cast<std::size_t>(std::numeric_limits<std::streamsize>::max()))
        return "audio package payload exceeds stream budget";
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    if (!output)
        return "cannot open audio package output path";
    output.write(
        reinterpret_cast<const char*>(header.data()), static_cast<std::streamsize>(header.size()));
    output.write(reinterpret_cast<const char*>(payload.data()),
        static_cast<std::streamsize>(payload.size()));
    return output
        ? core::pmr::String(&core::defaultCpuMemoryResource())
        : core::pmr::String("cannot write audio package", &core::defaultCpuMemoryResource());
}
} // namespace

core::pmr::String writeAudioPackage(const std::filesystem::path& path, const AudioPackageData& data)
{
    if (data.channels != audio::kAudioOutputChannels || data.samples.empty()
        || data.samples.size() % data.channels != 0u)
        return "audio package requires non-empty 48 kHz stereo PCM";
    const auto frames = data.samples.size() / data.channels;
    if (data.playback.loop
        && (data.playback.loopEndFrame <= data.playback.loopStartFrame
            || data.playback.loopEndFrame > frames))
        return "audio package loop bounds are invalid";
    core::pmr::Vector<std::uint8_t> bytes{&core::defaultCpuMemoryResource()};
    bytes.insert(bytes.end(), kMagic, kMagic + 8);
    appendU32(bytes, kAudioPackageVersion);
    appendU32(bytes, static_cast<std::uint32_t>(kHeaderBytes));
    appendU32(bytes, audio::kAudioSampleRate);
    appendU32(bytes, data.channels);
    appendU32(bytes, data.playback.loop ? 1u : 0u);
    appendU32(bytes, 0u);
    appendU64(bytes, frames);
    appendU64(bytes, data.playback.loopStartFrame);
    appendU64(bytes, data.playback.loop ? data.playback.loopEndFrame : frames);
    appendU64(bytes, payloadHash(data.samples.data(), data.samples.size() * sizeof(float)));
    const auto* pcm = reinterpret_cast<const std::uint8_t*>(data.samples.data());
    return writeBytes(path, bytes, {pcm, data.samples.size() * sizeof(float)});
}

core::pmr::String writeEncodedAudioPackage(
    const std::filesystem::path& path, const audio::AudioMemoryImportDesc& source)
{
    const auto codec = source.format == audio::AudioSourceFormat::Wave ? kWave
        : source.format == audio::AudioSourceFormat::Mp3               ? kMp3
                                                                       : 0;
    if (!codec)
        return "unsupported encoded audio package format";
    auto request = source;
    request.maxDecoderBytes = std::min(request.maxDecoderBytes, kEncodedDecoderBudget);
    const auto pcm = audio::importAudioMemory(request);
    if (!pcm.success())
        return pcm.diagnostics;
    for (const auto sample : pcm.samples)
        if (!std::isfinite(sample))
            return "encoded audio package decodes nonfinite samples";
    const auto frames = pcm.samples.size() / audio::kAudioOutputChannels;
    core::pmr::Vector<std::uint8_t> header{&core::defaultCpuMemoryResource()};
    header.insert(header.end(), kMagic, kMagic + 8);
    appendU32(header, kEncodedVersion);
    appendU32(header, kHeaderBytes);
    appendU32(header, audio::kAudioSampleRate);
    appendU32(header, audio::kAudioOutputChannels);
    appendU32(header, 0);
    appendU32(header, codec);
    appendU64(header, frames);
    appendU64(header, 0);
    appendU64(header, source.bytes.size());
    appendU64(header, payloadHash(source.bytes.data(), source.bytes.size()));
    return writeBytes(path, header, source.bytes);
}

namespace {
class AudioPackageBytes final {
public:
    explicit AudioPackageBytes(core::ArrayView<const std::uint8_t> bytes) : bytes_(bytes) {}

    bool read(char* destination, std::size_t size)
    {
        if (size > bytes_.size() - position_)
            return false;
        if (size)
            std::memcpy(destination, bytes_.data() + position_, size);
        position_ += size;
        return true;
    }

private:
    core::ArrayView<const std::uint8_t> bytes_;
    std::size_t position_ = 0;
};

template <class Reader>
AudioPackageResult decodeAudioPackage(
    Reader& input, std::uint64_t size, std::size_t maxPayloadBytes)
{
    AudioPackageResult result;
    PackageHeader bytes{};
    if (!input.read(reinterpret_cast<char*>(bytes.data()), bytes.size())) {
        result.diagnostics = "audio package header is truncated";
        return result;
    }
    std::size_t at = 0u;
    if (std::memcmp(bytes.data(), kMagic, 8) != 0) {
        result.diagnostics = "audio package magic is invalid";
        return result;
    }
    at = 8u;
    std::uint32_t version = 0u, headerBytes = 0u, rate = 0u, channels = 0u, flags = 0u,
                  reserved = 0u;
    std::uint64_t frames = 0u, loopStart = 0u, loopEnd = 0u, hash = 0u;
    if (!readU32(bytes, at, version) || !readU32(bytes, at, headerBytes)
        || !readU32(bytes, at, rate) || !readU32(bytes, at, channels) || !readU32(bytes, at, flags)
        || !readU32(bytes, at, reserved) || !readU64(bytes, at, frames)
        || !readU64(bytes, at, loopStart) || !readU64(bytes, at, loopEnd)
        || !readU64(bytes, at, hash)) {
        result.diagnostics = "audio package header is truncated";
        return result;
    }
    if (headerBytes != kHeaderBytes || rate != audio::kAudioSampleRate
        || channels != audio::kAudioOutputChannels || size < kHeaderBytes
        || frames > maxPayloadBytes / kFrameBytes
        || frames > std::numeric_limits<std::streamsize>::max() / kFrameBytes) {
        result.diagnostics = "audio package header or payload contract is invalid";
        return result;
    }
    const auto payloadBytes = size - kHeaderBytes;
    if (version == kEncodedVersion) {
        if ((reserved != kWave && reserved != kMp3) || flags || loopStart || !frames
            || !payloadBytes || payloadBytes != loopEnd || payloadBytes > maxPayloadBytes
            || payloadBytes > std::numeric_limits<std::streamsize>::max()) {
            result.diagnostics = "encoded audio package header or payload contract is invalid";
            return result;
        }
        core::pmr::Vector<std::uint8_t> encoded(
            static_cast<std::size_t>(payloadBytes), &core::defaultCpuMemoryResource());
        if (!input.read(reinterpret_cast<char*>(encoded.data()), encoded.size())
            || payloadHash(encoded.data(), encoded.size()) != hash) {
            result.diagnostics = "encoded audio package payload hash does not match";
            return result;
        }
        auto pcm = audio::importAudioMemory({{encoded.data(), encoded.size()},
            reserved == kWave ? audio::AudioSourceFormat::Wave : audio::AudioSourceFormat::Mp3,
            encoded.size(),
            static_cast<std::size_t>(frames * kFrameBytes),
            kEncodedDecoderBudget});
        if (!pcm.success() || pcm.channels != channels || pcm.samples.size() != frames * channels) {
            result.diagnostics = "encoded audio package PCM contract differs";
            return result;
        }
        for (const auto sample : pcm.samples)
            if (!std::isfinite(sample)) {
                result.diagnostics = "encoded audio package decodes nonfinite samples";
                return result;
            }
        result.data.samples = std::move(pcm.samples);
        result.data.channels = channels;
        result.data.playback.loopEndFrame = frames;
        result.success = true;
        return result;
    }
    if (version != kAudioPackageVersion || reserved || payloadBytes != frames * kFrameBytes) {
        result.diagnostics = "audio package header or payload contract is invalid";
        return result;
    }
    if ((flags & ~1u) != 0u || ((flags & 1u) != 0u && (loopEnd <= loopStart || loopEnd > frames))) {
        result.diagnostics = "audio package loop contract is invalid";
        return result;
    }
    // Read directly into the resident PCM allocation: no second full-size buffer.
    result.data.samples.resize(static_cast<std::size_t>(frames * channels));
    if (!input.read(reinterpret_cast<char*>(result.data.samples.data()),
            static_cast<std::streamsize>(frames * kFrameBytes))) {
        result.data.samples.clear();
        result.diagnostics = "cannot read audio package payload";
        return result;
    }
    if (payloadHash(result.data.samples.data(), result.data.samples.size() * sizeof(float))
        != hash) {
        result.data.samples.clear();
        result.diagnostics = "audio package payload hash does not match";
        return result;
    }
    result.data.channels = channels;
    result.data.playback = {(flags & 1u) != 0u, loopStart, loopEnd};
    result.success = true;
    return result;
}
} // namespace

AudioPackageResult readAudioPackage(const std::filesystem::path& path, std::size_t maxPayloadBytes)
{
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    const auto size = input.tellg();
    if (size < 0) {
        AudioPackageResult result;
        result.diagnostics = "cannot open audio package";
        return result;
    }
    input.seekg(0);
    return decodeAudioPackage(input, static_cast<std::uint64_t>(size), maxPayloadBytes);
}

AudioPackageResult readAudioPackage(
    core::ArrayView<const std::uint8_t> bytes, std::size_t maxPayloadBytes)
{
    AudioPackageBytes input(bytes);
    return decodeAudioPackage(input, bytes.size(), maxPayloadBytes);
}

} // namespace arp::resource
