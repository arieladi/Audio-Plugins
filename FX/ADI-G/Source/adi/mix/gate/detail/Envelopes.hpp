// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <limits>

namespace adi::mix::gate::detail::envelopes {
inline constexpr float epsilon = std::numeric_limits<float>::epsilon();
inline float f(double x) noexcept { return static_cast<float>(x); }
inline float expReduced(float r) noexcept {
    float y = .00019875691214110702f;
    y = y * r + .001398199936375022f;
    y = y * r + .008333452045917511f;
    y = y * r + .04166579619050026f;
    y = y * r + .1666666567325592f;
    y = y * r + .5f;
    return ((y * r) * r + r) + 1.0f;
}
inline float exp32(float x) noexcept {
    x = std::clamp(x, -88.37625885009766f, 88.37625885009766f);
    const float n = std::floor(x * 1.4426950216293335f + .5f);
    float r = x - n * .693359375f;
    r -= n * -.00021219444170128554f;
    const auto bits = static_cast<std::uint32_t>(static_cast<std::int32_t>(n) + 127) << 23;
    return expReduced(r) * std::bit_cast<float>(bits);
}
// The response near unity needs neither exponent reduction nor rescaling.
inline float envelopeExp(float x) noexcept {
    if (std::abs(x) < 0x1p-26f)
        return 1.f;
    if (std::abs(x) < .34f)
        return expReduced(x);
    return exp32(x);
}
inline float log32(float x) noexcept {
    auto bits = std::bit_cast<std::uint32_t>(std::max(x, std::numeric_limits<float>::min()));
    float e = static_cast<float>(static_cast<int>(bits >> 23) - 126);
    bits = (bits & 0x007fffffu) | 0x3f000000u;
    const float m = std::bit_cast<float>(bits);
    float r = m - 1.0f;
    if (m < .7071067690849304f) {
        --e;
        r += m;
    }
    float y = .07037683576345444f;
    y = y * r - .11514610052108765f;
    y = y * r + .11676998436450958f;
    y = y * r - .12420140951871872f;
    y = y * r + .14249323308467865f;
    y = y * r - .16668057441711426f;
    y = y * r + .2000071406364441f;
    y = y * r - .24999994039535522f;
    y = y * r + .3333333134651184f;
    y = ((y * r) * r) * r;
    y += e * -.00021219444170128554f;
    y -= (r * r) * .5f;
    y += r;
    return y + e * .693359375f;
}
inline float simpleCoefficient(float seconds, float rate) noexcept {
    const float n = seconds * rate;
    return n > epsilon ? 1.0f - envelopeExp(-2.3025851249694824f / n) : 1.0f;
}
inline double generalCoefficient(float n) noexcept {
    return n > epsilon ? 1.0 - static_cast<double>(f(std::exp(static_cast<double>(-2.3025851249694824f / n))))
                       : 1.0;
}
struct ExpTable {
    std::array<double, 8193> values{};
    void prepare() noexcept {
        constexpr double increment = 25.0 / 8191.0;
        double x = -25;
        values[0] = std::exp(x);
        for (std::size_t i = 1; i < 8191; ++i) {
            x += increment;
            values[i] = std::exp(x);
        }
        values[8191] = values[8192] = 1;
    }
    float lookup(double x) const noexcept {
        const double position = std::clamp(x, -25.0, 0.0) * (8191.0 / 25.0) + 8191.0;
        const auto index = static_cast<std::uint32_t>(position) & 8191u;
        return f((values[index + 1] - values[index]) * (position - index) + values[index]);
    }
};
inline const ExpTable &sharedTable() noexcept {
    // Called only during stopped preparation. Audio retains the address and
    // never encounters this static initialization guard.
    static const ExpTable table = [] {
        ExpTable value;
        value.prepare();
        return value;
    }();
    return table;
}
struct EnvelopePlan {
    float attack = 0, release = 0, smoothing = 0, rate = 0;
    float simpleAttack = 1, simpleRelease = 1;
    double generalAttack = 1;
    bool general = false;
    void prepare(float a, float r, float s, float fs) noexcept {
        const bool shaped = std::abs(s) > epsilon;
        const bool rebuild = fs != rate || general != shaped;
        if (shaped) {
            if (rebuild || a != attack)
                generalAttack = generalCoefficient(a * fs);
        } else {
            if (rebuild || a != attack)
                simpleAttack = simpleCoefficient(a, fs);
            if (rebuild || r != release)
                simpleRelease = simpleCoefficient(r, fs);
        }
        attack = a;
        release = r;
        smoothing = s;
        general = shaped;
        rate = fs;
    }
};
// Provenance belongs to a producer/request, not to equality of sample values.
// Aliasing carries the complete view through without relabeling its source.
struct RequestView {
    float *samples;
    std::int32_t frames;
    const void *source;
    std::uint64_t generation;
    bool constant;
};
struct Envelope {
    double state = 0, releaseCoefficient = 0;
    float previousDelta = 0, cachedLut = 1, previousN = -1;
    float resetInitial = 0;
    bool resetPending = true;
    void requestReset(float initial) noexcept {
        resetInitial = initial;
        resetPending = true;
    }
    float step(float input, const EnvelopePlan &p, const ExpTable &table, std::int32_t offset) noexcept {
        if (resetPending) {
            state = resetInitial;
            resetPending = false;
        }
        const double delta = static_cast<double>(input) - state;
        if (!p.general) {
            state += delta * (delta > 0 ? p.simpleAttack : p.simpleRelease);
        } else if (delta <= -static_cast<double>(epsilon)) {
            float seconds = p.release;
            if (delta > -10) {
                const double tolerance = ((delta * delta) * delta) * delta * static_cast<double>(1e-5f) +
                                         static_cast<double>(4e-5f);
                if ((offset & 15) == 0 || std::abs(static_cast<double>(previousDelta) - delta) > tolerance) {
                    previousDelta = f(delta);
                    cachedLut = table.lookup(delta);
                }
                seconds += cachedLut * p.smoothing;
            }
            const float n = seconds * p.rate;
            if (n != previousN) {
                previousN = n;
                releaseCoefficient = generalCoefficient(n);
            }
            state += delta * releaseCoefficient;
        } else {
            state += delta * p.generalAttack;
        }
        return f(state);
    }
    RequestView request(RequestView input, const EnvelopePlan &plan, const ExpTable &table) noexcept {
        constexpr float tolerance = 1e-9f;
        bool alias = std::abs(f(state) - resetInitial) <= tolerance;
        if (alias) {
            for (std::int32_t i = 0; i < input.frames; ++i) {
                if (std::abs(input.samples[i] - resetInitial) > tolerance) {
                    alias = false;
                    break;
                }
            }
        }
        if (alias)
            return input;
        for (std::int32_t i = 0; i < input.frames; ++i)
            input.samples[i] = step(input.samples[i], plan, table, i);
        return {input.samples, input.frames, this, input.generation, false};
    }
};
} // namespace adi::mix::gate::detail::envelopes
