#include "audio/audio_importer.h"
#include "audio/audio_system.h"
#include "core/io/file_io.h"
#include "core/io/filesystem_path.h"
#include "resource/audio_package.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <string_view>

int wmain(int argc, wchar_t** argv)
{
    using namespace arp;
    const bool loop = argc == 8 && std::wstring_view(argv[5]) == L"--loop";
    const bool cook = (argc == 5 || loop) && std::wstring_view(argv[3]) == L"--cook";
    const bool encoded = (argc == 5 || loop) && std::wstring_view(argv[3]) == L"--cook-encoded";
    if ((argc != 3 && !cook && !encoded)
        || (std::wstring_view(argv[1]) != L"wav" && std::wstring_view(argv[1]) != L"mp3")) {
        std::fputs(
            "Usage: <wav|mp3> <source-file> [--cook <output> [--loop startFrame endFrame] | --cook-encoded <output>]\n",
            stderr);
        return 2;
    }
    if (encoded && loop) {
        std::fputs("ARP-AUDIO-ENCODED-LOOP use --cook for loop points\n", stderr);
        return 2;
    }
    if ((cook || encoded) && std::filesystem::exists(argv[4])) {
        std::fputs("ARP-AUDIO-COOK-EXISTS\n", stderr);
        return 2;
    }
    constexpr std::size_t encodedBudget = 16u * 1024u * 1024u;
    constexpr std::size_t pcmBudget = 64u * 1024u * 1024u;
    constexpr std::size_t decoderBudget = 16u * 1024u * 1024u;
    const auto input = core::readBinaryFile(argv[2], encodedBudget);
    if (!input.success) {
        std::fprintf(stderr, "ARP-AUDIO-PREVIEW-SOURCE %s\n", input.diagnostics.c_str());
        return 1;
    }
    const auto format = std::wstring_view(argv[1]) == L"wav" ? audio::AudioSourceFormat::Wave
                                                             : audio::AudioSourceFormat::Mp3;
    const audio::AudioMemoryImportDesc source{
        {input.bytes.data(), input.bytes.size()}, format, encodedBudget, pcmBudget, decoderBudget};
    if (encoded) {
        const auto diagnostic = resource::writeEncodedAudioPackage(argv[4], source);
        if (!diagnostic.empty()) {
            std::fprintf(stderr, "ARP-AUDIO-COOK-ENCODED %s\n", diagnostic.c_str());
            return 1;
        }
        return 0;
    }
    auto pcm = audio::importAudioMemory(source);
    if (!pcm.success()) {
        std::fprintf(stderr, "ARP-AUDIO-PREVIEW-DECODE %s\n", pcm.diagnostics.c_str());
        return 1;
    }
    if (cook) {
        resource::AudioPackagePlayback playback;
        if (loop) {
            const auto frame = [](const wchar_t* arg, std::uint64_t& result) {
                const auto text = core::FilePath::utf8(arg);
                const auto end = text.data() + text.size();
                const auto parsed = std::from_chars(text.data(), end, result);
                return parsed.ec == std::errc{} && parsed.ptr == end;
            };
            playback.loop = true;
            if (!frame(argv[6], playback.loopStartFrame) || !frame(argv[7], playback.loopEndFrame)
                || playback.loopStartFrame >= playback.loopEndFrame
                || playback.loopEndFrame > pcm.samples.size() / pcm.channels) {
                std::fputs("ARP-AUDIO-COOK-LOOP\n", stderr);
                return 2;
            }
        }
        const auto diagnostic =
            resource::writeAudioPackage(argv[4], {std::move(pcm.samples), pcm.channels, playback});
        if (!diagnostic.empty()) {
            std::fprintf(stderr, "ARP-AUDIO-COOK %s\n", diagnostic.c_str());
            return 1;
        }
        return 0;
    }
    const auto frames = pcm.samples.size() / pcm.channels;
    audio::AudioSystem mixer({2u, false});
    const auto voice = mixer.play(
        audio::AudioClipView{pcm.samples.data(), frames, audio::kAudioSampleRate, pcm.channels});
    if (!voice.valid()) {
        std::fputs("ARP-AUDIO-PREVIEW-VOICE\n", stderr);
        return 1;
    }
    constexpr std::uint32_t blockFrames = 512;
    std::array<float, blockFrames * audio::kAudioOutputChannels> output{};
    float peak = 0;
    for (std::size_t remaining = frames; remaining > 0;) {
        const auto block =
            static_cast<std::uint32_t>(std::min<std::size_t>(blockFrames, remaining));
        mixer.render(output.data(), block);
        for (std::uint32_t sample = 0; sample < block * audio::kAudioOutputChannels; ++sample)
            peak = std::max(peak, std::abs(output[sample]));
        remaining -= block;
    }
    // Consume completion of a clip that ends exactly on the last requested frame.
    mixer.render(output.data(), 1);
    if (!mixer.completionObserved(voice)) {
        std::fputs("ARP-AUDIO-PREVIEW-COMPLETION\n", stderr);
        return 1;
    }
    std::printf("{\"sampleRate\":%u,\"decodedChannels\":%u,\"frames\":%zu,\"peak\":%.9g}\n",
        audio::kAudioSampleRate,
        pcm.channels,
        frames,
        static_cast<double>(peak));
    return 0;
}
