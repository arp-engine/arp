#pragma once

#include "core/cpu_allocator.h"

#include <span>
#include <string_view>

namespace arp::jimao::native {
enum class SourceSoundBus { Near, World, Dry, Music, Ambient };

struct SourceSoundDefinition {
    std::string_view name;
    unsigned variants, sampleRate;
    double peak;
    SourceSoundBus bus;
    unsigned maxVoices, priority;
    double referenceDistance, rolloff;
    bool loop, music, impulseResponse, boot;
};

struct SourceAudioSynthesisBudget {
    std::size_t maximumBufferSamples, maximumLiveSamples, maximumOutputSamples;
};

struct SourceSynthesizedSound {
    unsigned sampleRate = 0, channels = 0;
    bool loop = false;
    core::pmr::Vector<float> samples{&core::defaultCpuMemoryResource()};

    std::size_t frames() const { return channels ? samples.size() / channels : 0; }
};

// Original ao/Kb/St..Q1 DSP and Go synthesis recipes. All oscillator/filter,
// random, Float32 writes and sample-rate choices execute in native C++/Wasm.
class SourceAudioSynthesizer final {
public:
    explicit SourceAudioSynthesizer(SourceAudioSynthesisBudget);
    static std::span<const SourceSoundDefinition> definitions();
    static const SourceSoundDefinition& definition(std::string_view);
    SourceSynthesizedSound synthesize(
        std::string_view, unsigned variant = 0, unsigned sampleRateOverride = 0) const;

private:
    SourceAudioSynthesisBudget budget_;
};
} // namespace arp::jimao::native
