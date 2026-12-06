// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "../adi/mix/compressor/HoldStorage.hpp"
#include "EnvelopeMath.h"

namespace adic {

// Protect the signed stereo key monitor after mixing its channels. The working
// range is shared between the mutually exclusive processing-rate banks.
class KeyMonitor {
public:
    bool prepare(double rate) noexcept {
        if (!peaks.prepare(rate, 50.f, 1)) return false;
        capacityRate = rate;
        return activate(rate);
    }
    bool activate(double rate) noexcept {
        if (!(rate >= 8000. && rate <= capacityRate)) return false;
        window = static_cast<std::uint32_t>(rate * .05);
        const auto processingRate = static_cast<float>(rate);
        attack = envelope_math::plainCoefficient(.001f, processingRate);
        release = envelope_math::plainCoefficient(.5f, processingRate);
        reset();
        return true;
    }
    void reset() noexcept {
        attenuation = 0.;
        peaks.activate(this, ++epoch, window);
    }
    void apply(float &left, float &right) noexcept {
        constexpr float ceiling = .8912509381337456f;
        const float peak = std::max(std::abs(left), std::abs(right));
        if (attenuation == 0. && peak <= ceiling) return;
        const float target = peak > ceiling ? 1.f - ceiling / peak : 0.f;
        const float held = peaks.push(0, target, window);
        attenuation += (held > attenuation ? attack : release) * (held - attenuation);
        if (attenuation < 1.e-15 && held == 0.f) {
            reset();
            return;
        }
        const float gain = static_cast<float>(1. - attenuation);
        left *= gain;
        right *= gain;
    }
private:
    adi::mix::compressor::HoldStorage peaks;
    std::uint64_t epoch = 0;
    std::uint32_t window = 0;
    double capacityRate = 0., attack = 1., release = 1., attenuation = 0.;
};
} // namespace adic
