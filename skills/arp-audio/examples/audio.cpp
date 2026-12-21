#include "audio/audio_cue_presenter.h"
#include "core/io/filesystem_path.h"
#include "resource/audio_playback_registry.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <thread>

namespace {
using namespace arp;
using namespace arp::audio;
constexpr auto musicId = "cb812271-f235-4c58-8f7c-0b4b7b026512";
constexpr auto cueId = "2b730142-349c-4902-b124-6295bffe4ecb";
constexpr unsigned contact = 1, confirm = 2;
constexpr unsigned blockFrames = 512;
using Block = std::array<float, blockFrames * kAudioOutputChannels>;

int fail(const char* id, const char* detail = "")
{
    std::fprintf(stderr, "%s %s\n", id, detail);
    return 1;
}

struct Settings {
    bool device = false;
    float master = .5f;
    float music = .5f;
    float sfx = .5f;
    float ui = .25f;
    float x = 2;
    unsigned event = contact;
};

template <class T> bool parse(const wchar_t* arg, T& value)
{
    const auto text = core::FilePath::utf8(arg);
    const auto end = text.data() + text.size();
    const auto result = std::from_chars(text.data(), end, value);
    return result.ec == std::errc{} && result.ptr == end && std::isfinite(value);
}

// Offline only: compare both channels against package PCM across two loop
// boundaries, including any intro preceding the first loop point.
bool verifyMusic(AudioSystem& mixer, AudioClipView clip, float gain, float& peak)
{
    Block output{};
    const auto period = clip.loopEndFrame - clip.loopStartFrame;
    const auto total = clip.loopEndFrame + period + 1;
    for (std::uint64_t at = 0; at < total;) {
        const auto count =
            static_cast<std::uint32_t>(std::min<std::uint64_t>(total - at, blockFrames));
        mixer.render(output.data(), count);
        for (unsigned i = 0; i < count; ++i) {
            const auto frame = at + i;
            const auto source = frame < clip.loopEndFrame
                ? frame
                : clip.loopStartFrame + (frame - clip.loopEndFrame) % period;
            for (unsigned channel = 0; channel < kAudioOutputChannels; ++channel) {
                const auto sample = output[i * kAudioOutputChannels + channel];
                if (sample != gain * clip.samples[source * clip.channels + channel])
                    return false;
                peak = std::max(peak, std::abs(sample));
            }
        }
        at += count;
    }
    return true;
}

int play(resource::ResourceManager& resources, const Settings& settings)
{
    auto music = resources.find<resource::AudioClipResource>(musicId);
    auto cue = resources.find<resource::AudioClipResource>(cueId);
    const auto track = music.get()->view();
    AudioSystem mixer({4, false});
    resource::AudioPlaybackRegistry playing(resources, mixer);
    AudioCuePresenter events(mixer);
    if (!events.registerCue(
            contact, {cue.get()->view(), 1, false, AudioBus::Sfx, {{settings.x, 0, 0}, 1, 3, 1}})
        || !events.registerCue(confirm, {cue.get()->view(), 1, false, AudioBus::Ui}))
        return fail("ARP-SOUND-CUE-BIND");
    if (mixer.setListener({{0, 0, 0}}) != AudioStatus::Ready
        || mixer.setBusVolume(AudioBus::Master, settings.master) != AudioStatus::Ready
        || mixer.setBusVolume(AudioBus::Music, settings.music) != AudioStatus::Ready
        || mixer.setBusVolume(AudioBus::Sfx, settings.sfx) != AudioStatus::Ready
        || mixer.setBusVolume(AudioBus::Ui, settings.ui) != AudioStatus::Ready)
        return fail("ARP-SOUND-MIXER");
    AudioPlayRequest request;
    request.bus = AudioBus::Music;
    const auto song = playing.play(music, request);
    if (!song.valid())
        return fail("ARP-SOUND-PLAY");
    float peak = 0;
    if (!settings.device) {
        if (!verifyMusic(mixer, track, settings.master * settings.music, peak))
            return fail("ARP-SOUND-LOOP-MISMATCH");
        // Isolate the cue without stopping the music voice.
        if (mixer.setBusVolume(AudioBus::Music, 0) != AudioStatus::Ready)
            return fail("ARP-SOUND-MIXER");
    }
    const auto signal = events.present(settings.event);
    if (!signal.valid())
        return fail("ARP-SOUND-EVENT");
    Block block{};
    float left = 0, right = 0;
    if (settings.device) {
        if (!mixer.startDevice())
            return fail("ARP-SOUND-DEVICE");
        // Wait for the longer of the first music loop and the one-shot, plus device startup.
        const auto frames = std::max(track.loopEndFrame, cue.get()->view().frameCount);
        const auto playback =
            std::chrono::seconds((frames + kAudioSampleRate - 1) / kAudioSampleRate);
        const auto deadline = std::chrono::steady_clock::now() + playback + std::chrono::seconds(8);
        while (mixer.telemetry().renderedFrames <= track.loopEndFrame
            || !mixer.completionObserved(signal)) {
            if (std::chrono::steady_clock::now() >= deadline)
                return fail("ARP-SOUND-DEVICE-TIMEOUT");
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    } else {
        auto remaining = cue.get()->view().frameCount + 1;
        while (remaining) {
            const auto n = static_cast<unsigned>(std::min<std::uint64_t>(blockFrames, remaining));
            mixer.render(block.data(), n);
            for (unsigned i = 0; i < n; ++i) {
                left = std::max(left, std::abs(block[2 * i]));
                right = std::max(right, std::abs(block[2 * i + 1]));
            }
            remaining -= n;
        }
    }
    if (!mixer.completionObserved(signal) || mixer.completionObserved(song)
        || mixer.stop(song) != AudioStatus::Ready)
        return fail("ARP-SOUND-VOICE");
    if (settings.device) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (!mixer.completionObserved(song)) {
            if (std::chrono::steady_clock::now() >= deadline)
                return fail("ARP-SOUND-STOP-TIMEOUT");
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    } else {
        mixer.render(block.data(), 1);
    }
    const auto stats = mixer.telemetry();
    mixer.stopDevice();
    if (stats.deviceRunning != settings.device || stats.droppedCommands || stats.activeVoices
        || !mixer.completionObserved(song))
        return fail("ARP-SOUND-COMPLETION");
    if (settings.device)
        std::printf("{\"device\":true,\"renderedFrames\":%llu,\"dropped\":0,\"active\":0}\n",
            static_cast<unsigned long long>(stats.renderedFrames));
    else
        std::printf("{\"device\":false,\"event\":%u,\"loopStart\":%llu,\"loopEnd\":%llu,"
                    "\"musicPeak\":%.9g,\"left\":%.9g,\"right\":%.9g,\"active\":0}\n",
            settings.event,
            static_cast<unsigned long long>(track.loopStartFrame),
            static_cast<unsigned long long>(track.loopEndFrame),
            peak,
            left,
            right);
    return 0;
}
} // namespace

int wmain(int argc, wchar_t** argv)
{
    Settings settings;
    const bool check = argc == 4 && std::wstring_view(argv[1]) == L"--check-package";
    const std::wstring_view profile = check ? argv[2] : L"audio";
    const bool withMusic = profile == L"audio" || profile == L"skyrelay";
    if (!withMusic && profile != L"sprite2d" && profile != L"mixed2d")
        return fail("ARP-SOUND-ARGS");
    for (int i = 1; !check && i < argc; ++i) {
        const std::wstring_view arg(argv[i]);
        if (arg == L"--device")
            settings.device = true;
        else if (arg == L"--master-volume" || arg == L"--music-volume" || arg == L"--sfx-volume"
            || arg == L"--ui-volume") {
            float volume = 0;
            if (i + 1 == argc || !parse(argv[++i], volume) || volume < 0 || volume > 1)
                return fail("ARP-SOUND-VOLUME");
            if (arg == L"--master-volume")
                settings.master = volume;
            else if (arg == L"--music-volume")
                settings.music = volume;
            else if (arg == L"--sfx-volume")
                settings.sfx = volume;
            else
                settings.ui = volume;
        } else if (arg == L"--x" && i + 1 < argc) {
            if (!parse(argv[++i], settings.x))
                return fail("ARP-SOUND-POSITION");
        } else if (arg == L"--event" && i + 1 < argc) {
            if (!parse(argv[++i], settings.event))
                return fail("ARP-SOUND-EVENT");
        } else
            return fail("ARP-SOUND-ARGS");
    }
    const auto assets = check ? std::filesystem::absolute(argv[3])
                              : std::filesystem::absolute(argv[0]).parent_path() / "assets";
    resource::ResourceManager resources;
    resource::ResourceLoadContext limits;
    limits.maxDecodedBytes = (profile == L"skyrelay" ? 16u : 64u) * 1024 * 1024;
    if (withMusic) {
        const auto loaded =
            resources.load<resource::AudioClipResource>(limits, musicId, assets / "music.arpaudio");
        if (!loaded.success)
            return fail("ARP-SOUND-MUSIC", loaded.diagnostics.c_str());
        const auto music = resources.find<resource::AudioClipResource>(musicId);
        if (!music.ready() || !music.get()->view().hasLoopPoints
            || (profile == L"audio" && music.get()->channels() != audio::kAudioOutputChannels))
            return fail("ARP-SOUND-MUSIC-LOOP");
    }
    {
        const auto loaded =
            resources.load<resource::AudioClipResource>(limits, cueId, assets / "cue.arpaudio");
        if (!loaded.success)
            return fail("ARP-SOUND-CUE", loaded.diagnostics.c_str());
        const auto cue = resources.find<resource::AudioClipResource>(cueId);
        if (!cue.ready() || cue.get()->view().hasLoopPoints)
            return fail("ARP-SOUND-CUE-LOOP");
    }
    // The presenter borrows clip views. Its entire lifetime and the device
    // callback must end before either resource is released.
    const auto result = check ? 0 : play(resources, settings);
    if ((withMusic && !resources.unload(musicId).success) || !resources.unload(cueId).success)
        return fail("ARP-SOUND-UNLOAD");
    if (check)
        std::puts("ARP-SOUND-PACKAGE-READY");
    return result;
}
