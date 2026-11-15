#include "source_audio_synthesis.h"

#include "source_random.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <initializer_list>
#include <limits>
#include <tuple>
#include <type_traits>
#include <utility>

namespace arp::jimao::native {
namespace {
constexpr double pi = 3.14159265358979323846, vt = pi * 2;

void require(bool value, const char* id)
{
    if (!value)
        throw core::DiagnosticError(id);
}

double jsRound(double value)
{
    return std::floor(value + .5);
}

double sign(double value)
{
    return value == 0 ? value : value > 0 ? 1 : -1;
}

template <class... T> double minimum(T... values)
{
    return std::min({double(values)...});
}

template <class... T> double maximum(T... values)
{
    return std::max({double(values)...});
}

std::int32_t toInt32(double value)
{
    if (!std::isfinite(value) || value == 0)
        return 0;
    double wrapped = std::fmod(std::trunc(value), 4294967296.);
    if (wrapped < 0)
        wrapped += 4294967296.;
    return wrapped >= 2147483648. ? std::int32_t(wrapped - 4294967296.) : std::int32_t(wrapped);
}

std::int32_t shiftRight(double a, double b)
{
    const auto count = std::uint32_t(toInt32(b)) & 31u;
    const auto value = toInt32(a);
    if (!count)
        return value;
    return value >= 0
        ? std::int32_t(std::uint32_t(value) >> count)
        : std::int32_t((std::uint32_t(value) >> count) | (~std::uint32_t(0) << (32 - count)));
}

class Rng final {
public:
    Rng() = default;

    explicit Rng(std::uint32_t seed) : state_(core::makeShared<SourceRandom>(seed)) {}

    double operator()()
    {
        require(bool(state_), "JIMAO-AUDIO-RANDOM-BINDING");
        return state_->next();
    }

    explicit operator bool() const { return bool(state_); }

private:
    core::SharedPtr<SourceRandom> state_;
};

struct SampleLedger {
    SourceAudioSynthesisBudget budget;
    std::size_t live = 0;
};

class Samples final {
    struct Storage {
        core::SharedPtr<SampleLedger> ledger;
        core::pmr::Vector<float> values{&core::defaultCpuMemoryResource()};

        Storage(core::SharedPtr<SampleLedger> owner, std::size_t count) : ledger(std::move(owner))
        {
            require(count && count <= ledger->budget.maximumBufferSamples
                    && count <= ledger->budget.maximumLiveSamples - ledger->live,
                "JIMAO-AUDIO-SAMPLE-BUDGET");
            values.resize(count);
            ledger->live += count;
        }

        ~Storage() { ledger->live -= values.size(); }
    };

public:
    Samples(core::SharedPtr<SampleLedger> ledger, double count)
    {
        require(std::isfinite(count) && count >= 1 && count == std::floor(count)
                && count <= double(ledger->budget.maximumBufferSamples),
            "JIMAO-AUDIO-SAMPLE-COUNT");
        data_ = core::makeShared<Storage>(std::move(ledger), std::size_t(count));
    }

    std::size_t size() const { return data_->values.size(); }

    float& operator[](double index)
    {
        require(index >= 0 && index == std::floor(index) && index < double(size()),
            "JIMAO-AUDIO-SAMPLE-INDEX");
        return data_->values[std::size_t(index)];
    }

    float operator[](double index) const
    {
        require(index >= 0 && index == std::floor(index) && index < double(size()),
            "JIMAO-AUDIO-SAMPLE-INDEX");
        return data_->values[std::size_t(index)];
    }

    explicit operator bool() const { return true; }

private:
    core::SharedPtr<Storage> data_;
};

struct FilterOptions {
    double hp = 0, lp = 0, bp = 0, q = 1, att = 0, from = 0, fall = 1, minLen = .001, maxLen = .004,
           ampFall = 0;
};

FilterOptions options(std::initializer_list<std::pair<std::string_view, double>> values)
{
    FilterOptions result;
    for (const auto& [name, value] : values) {
        if (name == "hp")
            result.hp = value;
        else if (name == "lp")
            result.lp = value;
        else if (name == "bp")
            result.bp = value;
        else if (name == "q")
            result.q = value;
        else if (name == "att")
            result.att = value;
        else if (name == "from")
            result.from = value;
        else if (name == "fall")
            result.fall = value;
        else if (name == "minLen")
            result.minLen = value;
        else if (name == "maxLen")
            result.maxLen = value;
        else if (name == "ampFall")
            result.ampFall = value;
        else
            throw core::DiagnosticError("JIMAO-AUDIO-FILTER-OPTION");
    }
    return result;
}

using Coefficients = std::array<double, 5>;

struct Mix {
    Samples samples;
    double gain;
};

struct Chord {
    double root;
    std::array<double, 5> tones;
    double base;
};

struct MusicTiming {
    double bpm = 100, bar = 2.4, loopBars = 8, sr = 32000;
};

constexpr MusicTiming Fr;
constexpr std::array<Chord, 4> Cv{{{38, {0, 3, 7, 12, 10}, 50},
    {34, {0, 4, 7, 12, 11}, 46},
    {31, {0, 3, 7, 12, 10}, 43},
    {33, {0, 5, 7, 12, 10}, 45}}};
constexpr std::array<double, 8> jb{0, 1, .435, .268, .19, .145, .116, .097};

template <class T, std::size_t N, class F> bool forEach(std::array<T, N> values, F callback)
{
    for (std::size_t i = 0; i < N; ++i)
        callback(values[i], double(i));
    return true;
}

template <class T, std::size_t N, class F> auto map(std::array<T, N> values, F callback)
{
    using R = decltype(callback(values[0], 0.));
    std::array<R, N> result{};
    for (std::size_t i = 0; i < N; ++i)
        result[i] = callback(values[i], double(i));
    return result;
}

template <class T> bool append(core::pmr::Vector<T>& values, T value)
{
    values.push_back(std::move(value));
    return true;
}

// Generated recipes only call this finite, reviewed DSP vocabulary. JS numeric
// temporaries are double; Samples writes preserve Float32Array rounding.
class AudioRecipeCompilerOutput final {
public:
    explicit AudioRecipeCompilerOutput(SourceAudioSynthesisBudget budget)
        : ledger_(core::makeShared<SampleLedger>(SampleLedger{budget}))
    {}

    static std::span<const SourceSoundDefinition> definitions() { return catalog_; }

    SourceSynthesizedSound synthesize(unsigned index, unsigned variant, unsigned rate)
    {
        return generate(index, variant, rate);
    }

private:
    Samples buffer(double count) { return Samples(ledger_, count); }

    Samples St(double rate, double seconds) { return buffer(maximum(1., jsRound(rate * seconds))); }

    static Rng ao(double seed) { return Rng(std::uint32_t(toInt32(seed))); }

    static double Xt(Rng random, double low, double high) { return low + (high - low) * random(); }

    static double Ns(double midi) { return 440 * std::pow(2., (midi - 69) / 12); }

    static double Tv(double value, double resolution)
    {
        return jsRound(value * resolution) / resolution;
    }

    static std::uint32_t hash(std::string_view name)
    {
        std::uint32_t result = 2166136261u;
        // Go names are ASCII; reject inputs outside this explicit UTF16 subset.
        for (unsigned char c : name) {
            require(c < 128, "JIMAO-AUDIO-HASH-ASCII");
            result = (result ^ c) * 16777619u;
        }
        return result;
    }

    Samples Qn(double rate, double seconds, Rng random)
    {
        auto out = St(rate, seconds);
        for (std::size_t i = 0; i < out.size(); ++i)
            out[double(i)] = float(random() * 2 - 1);
        return out;
    }

    static Coefficients Av(std::string_view type, double frequency, double q, double rate)
    {
        const double w = vt * maximum(10., minimum(frequency, rate * .47)) / rate, c = std::cos(w),
                     s = std::sin(w), alpha = s / (2 * q), a0 = 1 + alpha;
        double b0, b1, b2;
        if (type == "lp") {
            b0 = (1 - c) / 2;
            b1 = 1 - c;
            b2 = b0;
        } else if (type == "hp") {
            b0 = (1 + c) / 2;
            b1 = -(1 + c);
            b2 = b0;
        } else {
            require(type == "bp", "JIMAO-AUDIO-FILTER-KIND");
            b0 = alpha;
            b1 = 0;
            b2 = -alpha;
        }
        return {b0 / a0, b1 / a0, b2 / a0, -2 * c / a0, (1 - alpha) / a0};
    }

    static Samples tn(Samples out, std::string_view type, double frequency, double q, double rate)
    {
        const auto c = Av(type, frequency, q, rate);
        double z1 = 0, z2 = 0;
        for (std::size_t i = 0; i < out.size(); ++i) {
            double x = out[double(i)], y = c[0] * x + z1;
            z1 = c[1] * x - c[3] * y + z2;
            z2 = c[2] * x - c[4] * y;
            out[double(i)] = float(y);
        }
        return out;
    }

    template <class F, class Q>
    static Samples di(
        Samples out, std::string_view type, F frequency, Q quality, double rate, double passes = 1)
    {
        double saved1 = 0, saved2 = 0;
        for (unsigned pass = 0; pass < unsigned(passes); ++pass) {
            double z1 = pass ? saved1 : 0, z2 = pass ? saved2 : 0;
            Coefficients c{};
            for (std::size_t i = 0; i < out.size(); ++i) {
                if ((i & 31) == 0) {
                    double q;
                    if constexpr (std::is_arithmetic_v<Q>)
                        q = quality;
                    else
                        q = quality(double(i) / out.size());
                    double f;
                    if constexpr (std::is_invocable_v<F, double>)
                        f = frequency(double(i) / out.size());
                    else if constexpr (std::is_invocable_v<F>)
                        f = frequency();
                    else
                        f = frequency;
                    c = Av(type, f, q, rate);
                }
                const double x = out[double(i)], y = c[0] * x + z1;
                z1 = c[1] * x - c[3] * y + z2;
                z2 = c[2] * x - c[4] * y;
                if (pass + 1 == unsigned(passes))
                    out[double(i)] = float(y);
            }
            saved1 = z1;
            saved2 = z2;
        }
        return out;
    }

    static auto Vo(double first, double last, double power = 1)
    {
        return [=](double x) {
            return first * std::pow(last / first, std::pow(x, power));
        };
    }

    template <class F> static Samples lo(Samples out, double rate, F envelope)
    {
        for (std::size_t i = 0; i < out.size(); ++i)
            out[double(i)] = float(double(out[double(i)]) * envelope(double(i) / rate));
        return out;
    }

    static auto co(double decay, double attack = 0)
    {
        return [=](double t) {
            return (attack > 0 ? 1 - std::exp(-t / attack) : 1) * std::exp(-t / decay);
        };
    }

    static Samples Se(Samples out, Samples source, double time, double gain, double rate)
    {
        const auto offset = std::int64_t(jsRound(time * rate));
        const auto count = minimum(double(source.size()), double(out.size()) - offset);
        for (auto i = std::max(std::int64_t(0), -offset); double(i) < count; ++i)
            out[double(offset + i)] =
                float(double(out[double(offset + i)]) + source[double(i)] * gain);
        return out;
    }

    static Samples Us(Samples out, Samples source, double time, double gain, double rate)
    {
        auto index = std::int64_t(jsRound(time * rate)) % std::int64_t(out.size());
        if (index < 0)
            index += out.size();
        for (std::size_t i = 0; i < source.size(); ++i) {
            out[double(index)] = float(double(out[double(index)]) + source[double(i)] * gain);
            if (++index >= std::int64_t(out.size()))
                index = 0;
        }
        return out;
    }

    static double Qb(Samples out)
    {
        double peak = 0;
        for (std::size_t i = 0; i < out.size(); ++i)
            peak = maximum(peak, std::abs(double(out[double(i)])));
        return peak;
    }

    static Samples ml(Samples out, double gain)
    {
        for (std::size_t i = 0; i < out.size(); ++i)
            out[double(i)] = float(out[double(i)] * gain);
        return out;
    }

    static Samples Wo(Samples out, double drive)
    {
        const double scale = 1 / std::tanh(drive);
        for (std::size_t i = 0; i < out.size(); ++i)
            out[double(i)] = float(std::tanh(out[double(i)] * drive) * scale);
        return out;
    }

    static Samples em(Samples out, double rate, double fadeIn, double fadeOut)
    {
        const auto a = std::size_t(minimum(double(out.size() >> 1), jsRound(fadeIn * rate))),
                   b = std::size_t(minimum(double(out.size() >> 1), jsRound(fadeOut * rate)));
        for (std::size_t i = 0; i < a; ++i)
            out[double(i)] = float(double(out[double(i)]) * (double(i) / a));
        for (std::size_t i = 0; i < b; ++i) {
            const double k = double(i) / b;
            const double index = double(out.size() - 1 - i);
            out[index] = float(out[index] * k * k);
        }
        return out;
    }

    Samples at(double rate, Rng random, double seconds, double decay, FilterOptions f = {})
    {
        auto out = Qn(rate, seconds, random);
        if (f.hp)
            tn(out, "hp", f.hp, .707, rate);
        if (f.lp)
            tn(out, "lp", f.lp, .707, rate);
        if (f.bp)
            tn(out, "bp", f.bp, f.q ? f.q : 1, rate);
        lo(out, rate, co(decay, f.att));
        const auto peak = Qb(out);
        return peak > 0 ? ml(out, 1 / peak) : out;
    }

    Samples ei(double rate,
        double seconds,
        double start,
        double end,
        double frequencyDecay,
        double amplitudeDecay,
        double attack = .0006)
    {
        auto out = St(rate, seconds);
        double phase = 0;
        for (std::size_t i = 0; i < out.size(); ++i) {
            const double t = double(i) / rate;
            phase += vt * (end + (start - end) * std::exp(-t / frequencyDecay)) / rate;
            out[double(i)] = float(
                std::sin(phase) * std::exp(-t / amplitudeDecay) * (1 - std::exp(-t / attack)));
        }
        return out;
    }

    Samples jc(double rate, double seconds, double start, double end, bool window = true)
    {
        auto out = St(rate, seconds);
        double phase = 0;
        for (std::size_t i = 0; i < out.size(); ++i) {
            const double t = double(i) / out.size();
            phase += vt * start * std::pow(end / start, t) / rate;
            out[double(i)] = float(std::sin(phase) * (window ? std::sin(pi * t) : 1));
        }
        return out;
    }

    template <class Partials>
    Samples dn(double rate, double seconds, Partials partials, Rng random = {})
    {
        auto out = St(rate, seconds);
        for (auto [freq, decay, gain] : partials) {
            if (freq > rate * .46)
                continue;
            const double step = vt * freq / rate, phase = random ? random() * vt : 0,
                         multiplier = std::exp(-1 / (decay * rate));
            double amplitude = gain;
            for (std::size_t i = 0; i < out.size(); ++i) {
                out[double(i)] =
                    float(double(out[double(i)]) + std::sin(step * i + phase) * amplitude);
                amplitude *= multiplier;
                if (amplitude < 1e-5)
                    break;
            }
        }
        const auto fade = std::size_t(minimum(double(out.size()), jsRound(.0004 * rate)));
        for (std::size_t i = 0; i < fade; ++i)
            out[double(i)] = float(double(out[double(i)]) * (double(i) / fade));
        return out;
    }

    Samples Jc(double rate, Rng random, double seconds, double count, FilterOptions f = {})
    {
        auto out = St(rate, seconds);
        for (unsigned j = 0; j < unsigned(count); ++j) {
            const double time =
                f.from + (seconds - f.from - .02) * std::pow(random(), f.fall ? f.fall : 1);
            const auto start = std::int64_t(jsRound(time * rate)),
                       length = std::int64_t(jsRound(
                           Xt(random, f.minLen ? f.minLen : .001, f.maxLen ? f.maxLen : .004)
                           * rate));
            const double amplitude =
                Xt(random, .2, 1) * (f.ampFall ? std::exp(-time / f.ampFall) : 1);
            for (std::int64_t i = 0; i < length && start + i < std::int64_t(out.size()); ++i) {
                const double index = double(start + i);
                out[index] = float(double(out[index])
                    + (random() * 2 - 1) * amplitude * std::exp(-4. * i / length));
            }
        }
        if (f.hp)
            tn(out, "hp", f.hp, .707, rate);
        if (f.lp)
            tn(out, "lp", f.lp, .707, rate);
        if (f.bp)
            tn(out, "bp", f.bp, f.q ? f.q : 1, rate);
        return out;
    }

    Samples Rv(Samples input, double length, bool equalPower)
    {
        require(length > 0 && length <= double(input.size()), "JIMAO-AUDIO-LOOP-LENGTH");
        const auto overlap = input.size() - std::size_t(length);
        require(overlap <= std::size_t(length), "JIMAO-AUDIO-LOOP-OVERLAP");
        auto out = buffer(length);
        for (std::size_t i = 0; i < out.size(); ++i)
            out[double(i)] = input[double(i)];
        for (std::size_t i = 0; i < overlap; ++i) {
            const double t = (double(i) + .5) / overlap, a = equalPower ? std::sin(t * pi / 2) : t,
                         b = equalPower ? std::cos(t * pi / 2) : 1 - t;
            out[double(i)] = float(input[double(i)] * a + input[length + i] * b);
        }
        return out;
    }

    template <class F>
    Samples Zc(double rate, double seconds, Rng random, F filter, double overlap = .4)
    {
        auto out = Qn(rate, seconds + overlap, random);
        filter(out);
        return Rv(out, jsRound(rate * seconds), true);
    }

    template <class... T> Samples Q1(double length, T... pairs)
    {
        auto out = buffer(length);
        for (const auto& pair : {pairs...})
            for (std::size_t i = 0; i < std::min(out.size(), pair.samples.size()); ++i)
                out[double(i)] =
                    float(double(out[double(i)]) + pair.samples[double(i)] * pair.gain);
        return out;
    }

    Samples clone(Samples source)
    {
        auto out = buffer(double(source.size()));
        for (std::size_t i = 0; i < out.size(); ++i)
            out[double(i)] = source[double(i)];
        return out;
    }

    template <std::size_t N>
    SourceSynthesizedSound finish(
        std::array<Samples, N> channels, const SourceSoundDefinition& definition, unsigned rate)
    {
        static_assert(N == 1 || N == 2);
        const auto frames = channels[0].size();
        require(frames <= ledger_->budget.maximumOutputSamples / N, "JIMAO-AUDIO-OUTPUT-BUDGET");
        double peak = 0;
        for (auto channel : channels) {
            require(channel.size() == frames, "JIMAO-AUDIO-CHANNEL-LENGTH");
            if (!definition.loop)
                em(channel,
                    rate,
                    definition.impulseResponse ? 0 : .0003,
                    definition.impulseResponse ? .05 : .012);
            peak = maximum(peak, Qb(channel));
        }
        const double gain = peak > 0 ? definition.peak / peak : 1;
        SourceSynthesizedSound result;
        result.sampleRate = rate;
        result.channels = N;
        result.loop = definition.loop;
        result.samples.resize(frames * N);
        for (std::size_t c = 0; c < N; ++c) {
            ml(channels[c], gain);
            for (std::size_t i = 0; i < frames; ++i) {
                const float value = channels[c][double(i)];
                require(std::isfinite(value), "JIMAO-AUDIO-NONFINITE-PCM");
                result.samples[i * N + c] = value;
            }
        }
        return result;
    }

    SourceSynthesizedSound finish(
        Samples samples, const SourceSoundDefinition& definition, unsigned rate)
    {
        return finish(std::array{samples}, definition, rate);
    }

    core::SharedPtr<SampleLedger> ledger_;
#include "source_audio_recipes.generated.inc"
};
} // namespace

SourceAudioSynthesizer::SourceAudioSynthesizer(SourceAudioSynthesisBudget budget) : budget_(budget)
{
    require(budget.maximumBufferSamples && budget.maximumLiveSamples >= budget.maximumBufferSamples
            && budget.maximumOutputSamples,
        "JIMAO-AUDIO-SYNTHESIS-BUDGET");
}

std::span<const SourceSoundDefinition> SourceAudioSynthesizer::definitions()
{
    return AudioRecipeCompilerOutput::definitions();
}

const SourceSoundDefinition& SourceAudioSynthesizer::definition(std::string_view name)
{
    for (const auto& d : definitions())
        if (d.name == name)
            return d;
    throw core::DiagnosticError("JIMAO-AUDIO-UNKNOWN-SOUND");
}

SourceSynthesizedSound SourceAudioSynthesizer::synthesize(
    std::string_view name, unsigned variant, unsigned rate) const
{
    const auto all = definitions();
    for (unsigned i = 0; i < all.size(); ++i)
        if (all[i].name == name) {
            require(!rate || (rate >= 8000 && rate <= 192000), "JIMAO-AUDIO-SAMPLE-RATE");
            AudioRecipeCompilerOutput recipes(budget_);
            return recipes.synthesize(
                i, variant % all[i].variants, rate ? rate : all[i].sampleRate);
        }
    throw core::DiagnosticError("JIMAO-AUDIO-UNKNOWN-SOUND");
}
} // namespace arp::jimao::native
