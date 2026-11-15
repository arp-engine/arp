#pragma once

#include "core/math.h"
#include "source_audio_synthesis.h"

namespace arp::jimao::native {
enum class SourceAudioNodeKind { Gain, Compressor, Shaper, LowPass, Convolver, Panner };
enum class SourceAudioParameter {
    Gain,
    Frequency,
    Quality,
    Threshold,
    Knee,
    Ratio,
    Attack,
    Release
};
enum class SourceAudioAutomation { Immediate, Cancel, Value, Target, Linear };

struct SourceAudioDeviceBudget {
    unsigned nodes, buffers, voices, liveSources;
    std::size_t pcmSamples;
};

// Private browser audio adapter. Its only JS operations are native WebAudio
// object creation, PCM copying, connections, parameters and source scheduling.
// No game state, source recipes, action rules or original JS execute here.
class SourceAudioDevice final {
public:
    explicit SourceAudioDevice(SourceAudioDeviceBudget);
    ~SourceAudioDevice();
    SourceAudioDevice(const SourceAudioDevice&) = delete;
    SourceAudioDevice& operator=(const SourceAudioDevice&) = delete;
    unsigned node(SourceAudioNodeKind);
    void connect(unsigned from, unsigned to);
    void disconnect(unsigned);
    void output(unsigned);
    void parameter(unsigned,
        SourceAudioParameter,
        double value,
        SourceAudioAutomation = SourceAudioAutomation::Immediate,
        double time = 0,
        double constant = 0);
    unsigned upload(const SourceSynthesizedSound&);
    void impulse(unsigned convolver, unsigned buffer);
    void curve(unsigned shaper, std::span<const float>, bool oversample);
    void panner(unsigned, core::Vec3, double reference, double rolloff, bool hrtf);
    void listener(core::Vec3 position, core::Vec3 forward, core::Vec3 up);
    void play(unsigned slot,
        unsigned buffer,
        unsigned destination,
        double start,
        double pitch,
        bool loop,
        double offset);
    void stop(unsigned slot, double when);
    void pitch(unsigned slot, double);
    void resume();
    void visibility(bool visible);
    bool running() const;
    double time() const;
    unsigned sampleRate() const;

private:
    void requireNode(unsigned) const;
    void requireKind(unsigned, SourceAudioNodeKind) const;

    struct BufferMetadata {
        unsigned frames, channels, rate;
    };

    core::pmr::Vector<SourceAudioNodeKind> nodeKinds_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<BufferMetadata> bufferMetadata_{&core::defaultCpuMemoryResource()};
    SourceAudioDeviceBudget budget_;
    unsigned handle_ = 0, nodes_ = 0, buffers_ = 0;
    std::size_t samples_ = 0;
};
} // namespace arp::jimao::native
