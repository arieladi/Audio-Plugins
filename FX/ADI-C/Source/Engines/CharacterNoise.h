// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "EnvelopeMath.h"
#include "TriangularNoise.h"
#include "../adi/mix/compressor/HoldStorage.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>

namespace adic {
// Programme-dependent noise at the input of a colour circuit. The two
// channels have independent sequences that restart from the instance seeds.
class CharacterNoise {
public:
    using Seeds = std::array<std::uint32_t, 2>;

    bool prepare(double rate, Seeds seeds, adi::mix::compressor::HoldStorage* shared = nullptr) noexcept {
        if (!std::isfinite(rate) || rate < 8000. || rate > 24576000.) return false;
        if (!shared) {
            try { owned = std::make_unique<adi::mix::compressor::HoldStorage>(); }
            catch (...) { return false; }
            if (!owned->prepare(rate, 10.f)) return false;
        }
        peaks = shared ? shared : owned.get();
        const auto fs = static_cast<float>(rate);
        window = static_cast<std::uint32_t>(static_cast<double>(fs * 10.f) * .001);
        if (window > peaks->maximumFrames()) return false;
        attack = envelope_math::plainCoefficient(.0005f, fs);
        release = envelope_math::plainCoefficient(.25f, fs);
        initial = seeds;
        reset();
        return true;
    }

    void setSeeds(Seeds seeds) noexcept { initial = seeds; }

    void reset() noexcept {
        if (peaks) peaks->activate(this, ++generation, window);
        envelope = {};
        seed = initial;
    }

    float process(unsigned channel, float input) noexcept {
        const float peak = peaks->push(channel, std::abs(input), window);
        const double distance = std::clamp(peak, 1.e-9f, 1.f) - envelope[channel];
        envelope[channel] += (distance > 0. ? attack : release) * distance;
        const float noise = triangularNoise(seed[channel]) * 3.16227766e-6f;
        return input + static_cast<float>(envelope[channel]) * noise;
    }
private:
    std::unique_ptr<adi::mix::compressor::HoldStorage> owned;
    adi::mix::compressor::HoldStorage* peaks{};
    Seeds initial{}, seed{};
    std::array<double, 2> envelope{};
    double attack{}, release{};
    std::uint64_t generation{};
    std::uint32_t window{};
};
} // namespace adic
