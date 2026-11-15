#pragma once

#include "core/diagnostics/diagnostic_error.h"

#include <cmath>
#include <cstdint>

namespace arp::jimao::native {
// Original uv(seed), used independently from il by backdrop construction.
class SourceLinearRandom final {
public:
    explicit SourceLinearRandom(std::uint32_t seed) : state_(seed) {}

    double next()
    {
        state_ = state_ * 1664525u + 1013904223u;
        return double(state_) / 4294967296.;
    }

private:
    std::uint32_t state_;
};

// Direct arithmetic port of il(). Unsigned wrap implements JS imul/ToInt32.
class SourceRandom final {
public:
    explicit SourceRandom(std::uint32_t seed = 1337) : state_(seed) {}

    double next()
    {
        state_ += 1831565813u;
        auto value = (state_ ^ (state_ >> 15u)) * (1u | state_);
        value = (value + (value ^ (value >> 7u)) * (61u | value)) ^ value;
        return static_cast<double>(value ^ (value >> 14u)) / 4294967296.0;
    }

    double range(double minimum, double maximum)
    {
        if (!std::isfinite(minimum) || !std::isfinite(maximum) || maximum < minimum)
            throw core::DiagnosticError("JIMAO-NATIVE-RANDOM-RANGE");
        return minimum + (maximum - minimum) * next();
    }

    int integer(int minimum, int maximum)
    {
        if (maximum < minimum)
            throw core::DiagnosticError("JIMAO-NATIVE-RANDOM-INTEGER");
        return static_cast<int>(
            std::floor(minimum + (static_cast<double>(maximum) - minimum + 1.0) * next()));
    }

    int sign() { return next() < 0.5 ? -1 : 1; }

    SourceRandom fork() { return SourceRandom(static_cast<std::uint32_t>(next() * 4294967296.0)); }

private:
    std::uint32_t state_;
};
} // namespace arp::jimao::native
