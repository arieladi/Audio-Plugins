// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace adic {
struct RandomModulation {
    struct Seed { std::uint32_t bits; double phase; };
    Seed initial{};
    std::uint32_t bits{};
    float base{}, delta{}, depth{}, speed{}, lower{};
    double phase{}, increment{};
    bool first{};
    float random() noexcept;
    void retarget() noexcept;
    float next() noexcept;
    float nextCubic() noexcept;
    void reset() noexcept;
private:
    void updateSegment() noexcept;
};

inline void RandomModulation::reset() noexcept {
    bits = initial.bits;
    phase = initial.phase;
    increment = 0.;
    base = delta = 0.f;
    first = true;
}
inline float RandomModulation::random() noexcept {
    const auto high = bits & 0x800000U;
    bits <<= 1U;
    if (high) bits ^= 0x11d872bU;
    return static_cast<float>(static_cast<std::int32_t>(bits) - 0x800000) / 16777216.f;
}
inline void RandomModulation::retarget() noexcept {
    base += delta;
    const float upper = lower + depth;
    if (delta > 0.f || std::abs(base - upper) <= 1.1920928955078125e-7f)
        delta = ((random() + .5f) * std::clamp((base - lower) * .9f, 0.f, depth) + lower) - base;
    else
        delta = (upper - (random() + .5f) * std::clamp((upper - base) * .9f, 0.f, depth)) - base;
    increment = static_cast<double>((random() + 1.2999999523162842f) * speed);
}
inline void RandomModulation::updateSegment() noexcept {
    if (phase >= 1.) {
        phase -= 1.;
        if (first) { retarget(); first = false; }
        retarget();
    }
}
inline float RandomModulation::next() noexcept {
    updateSegment();
    const float value = static_cast<float>(base + delta * phase);
    phase += increment;
    return value;
}
inline float RandomModulation::nextCubic() noexcept {
    updateSegment();
    const double position = (3. - (phase + phase)) * (phase * phase);
    const float value = static_cast<float>(base + delta * position);
    phase += increment;
    return value;
}
} // namespace adic
