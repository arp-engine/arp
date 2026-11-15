#include "../native/source_audio_synthesis.h"
#include "core/diagnostics/diagnostic_error.h"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>

using namespace arp::jimao::native;

namespace {
SourceAudioSynthesizer synthesizer()
{
    return SourceAudioSynthesizer({1048576, 8388608, 2097152});
}

void unit()
{
    assert(SourceAudioSynthesizer::definitions().size() == 57);
    auto synth = synthesizer();
    auto a = synth.synthesize("rifle_shot"), b = synth.synthesize("rifle_shot");
    assert(a.sampleRate == 44100 && a.channels == 1 && !a.loop && a.frames() == 14112);
    assert(a.samples == b.samples);
    float peak = 0;
    for (float v : a.samples) {
        assert(std::isfinite(v));
        peak = std::max(peak, std::abs(v));
    }
    assert(std::abs(peak - .97f) < 1e-6f);
    auto wrap = synth.synthesize("rifle_shot", 4);
    assert(wrap.samples == a.samples);
    bool failed = false;
    try {
        synth.synthesize("unknown");
    } catch (const arp::core::DiagnosticError&) {
        failed = true;
    }
    assert(failed);
    failed = false;
    try {
        SourceAudioSynthesizer({8, 8, 8}).synthesize("rifle_shot");
    } catch (const arp::core::DiagnosticError&) {
        failed = true;
    }
    assert(failed);
}

void smoke()
{
    auto synth = synthesizer();
    std::size_t samples = 0;
    // Headless audio smoke covers each original recipe and variant.
    for (const auto& d : SourceAudioSynthesizer::definitions())
        for (unsigned v = 0; v < d.variants; ++v) {
            auto sound = synth.synthesize(d.name, v);
            assert(sound.loop == d.loop && sound.sampleRate == d.sampleRate);
            assert(sound.channels == 1 || sound.channels == 2);
            assert(sound.frames() > 0);
            for (float x : sound.samples)
                assert(std::isfinite(x));
            samples += sound.samples.size();
        }
    for (auto name : {"ir_outdoor", "ir_shed"}) {
        auto ir = synth.synthesize(name, 0, 48000);
        assert(ir.sampleRate == 48000 && ir.channels == 2);
    }
    std::printf("native audio smoke: %zu samples\n", samples);
}
} // namespace

int main(int argc, char** argv)
{
    if (argc > 1 && std::strcmp(argv[1], "--smoke") == 0)
        smoke();
    else
        unit();
    return 0;
}
