// SPDX-License-Identifier: AGPL-3.0-or-later
#include "Engines/ModulatedEnvelope.h"
#include "Engines/ModulatedTransfer.h"
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <iostream>
#include <limits>

namespace {
bool testIndependentKeyFilters() {
    using adi::mix::filters::Coefficients;
    using adi::mix::filters::DfiSection;
    adic::DetectorFilterPair pair;
    DfiSection slow, fast;
    Coefficients a{.07, .03, .015, -.65, .12}, b{.81, -.71, .13, -.32, .17};
    for (int index = 0; index < 65536; ++index) {
        if (index == 0 || index == 19013) {
            if (index != 0) std::swap(a, b);
            if (!pair.setCoefficients(a, b) || !slow.setCoefficients(a) || !fast.setCoefficients(b)) return false;
        }
        if (index == 35212) {
            pair.reset();
            slow.reset();
            fast.reset();
        }
        const auto left = static_cast<float>(std::sin(index * .17) * std::cos(index * .007));
        const auto right = index % 163 < 52 ? 0.f : static_cast<float>(std::cos(index * .057));
        const auto values = pair.process(left, right);
        if (std::bit_cast<std::uint32_t>(values[0]) != std::bit_cast<std::uint32_t>(slow.processFinite(left))
            || std::bit_cast<std::uint32_t>(values[1]) != std::bit_cast<std::uint32_t>(fast.processFinite(right))) return false;
    }
    return true;
}
bool testIndependentGainTargets() {
    std::uint32_t state = 73;
    auto sample = [&] {
        state = 1664525U * state + 1013904223U;
        const std::uint32_t signAndMantissa = state & 0x807fffffU;
        const std::uint32_t exponent = 90U + ((state >> 23) & 63U);
        return std::bit_cast<float>(signAndMantissa | (exponent << 23));
    };
    for (const float threshold : {-60.f, -24.f, -.1f, 0.f})
        for (const float knee : {0.f, .0001f, 12.f, 72.f})
            for (const float slope : {0.f, .75f, 1.f})
                for (const float range : {0.f, 3.f, 60.f})
                    for (int i = 0; i < 2048; ++i) {
                        const float a = i % 7 == 0 ? 0.f : sample();
                        const float b = i % 11 == 0 ? 1.f : sample();
                        const auto targets = adic::modulated_transfer::targets(a, b, threshold, knee, slope, range);
                        if (targets[0] != adic::modulated_transfer::scalar(a, threshold, knee, slope, range)
                            || targets[1] != adic::modulated_transfer::scalar(b, threshold, knee, slope, range)) return false;
                    }
    return true;
}
bool testStereoAutomation() {
    using Voice = adic::ModulatedEnvelope;
    Voice left, right, leftReference, rightReference;
    const auto prepare = [](Voice& voice, unsigned channel) {
        return voice.prepare(48000., Voice::makeSeeds(9175, channel))
            && voice.configure(-30.f, 4.f, 60.f, .3f, .4f, 12.f);
    };
    if (!prepare(left, 0) || !prepare(right, 1) || !prepare(leftReference, 0) || !prepare(rightReference, 1))
        return false;
    for (int i = 0; i < 22000; ++i) {
        if (i == 300 || i == 7000) {
            const float width = i == 300 ? 46.f : 12.f;
            for (auto* lane : {&left, &leftReference})
                if (!lane->configure(-30.f, 4.f, 60.f, .3f, .4f, width)) return false;
        }
        if (i == 3200) {
            right.setAutoRelease(true);
            rightReference.setAutoRelease(true);
        }
        const float kl = static_cast<float>(std::sin(i * .062) * .8);
        const float kr = static_cast<float>(std::cos(i * .14) * .45 + std::sin(i * .001));
        const auto both = Voice::rawStereoGains(left, right, kl, kr);
        if (both[0] != leftReference.rawGain(kl) || both[1] != rightReference.rawGain(kr)) return false;
    }
    return true;
}
bool testAutomation(double rate) {
    using Style = adic::ModulatedEnvelope;
    Style moving, steady;
    const auto seed = Style::makeSeeds(87231, 0);
    for (auto* instance : {&moving, &steady}) {
        if (!instance->prepare(rate, seed) || !instance->configure(-18.f, 4.f, 48.f, .35f, .42f)) return false;
    }
    constexpr float key = .12f;
    for (int i = 0; i < static_cast<int>(rate * .025); ++i)
        if (moving.process(key) != steady.process(key)) return false;
    if (moving.configure(-18.f, 4.f, 48.f, .35f, .42f, -1.f) ||
        moving.configure(-18.f, 4.f, 48.f, .35f, .42f, 73.f) ||
        !moving.configure(-18.f, 4.f, 48.f, .35f, .42f, 72.f)) return false;
    if (moving.process(key) != steady.process(key)) return false;
    bool heard = false;
    for (int i = 0; i < static_cast<int>(rate * .12); ++i) {
        const float softened = moving.process(key);
        const float hard = steady.process(key);
        if (!std::isfinite(softened) || softened > hard + 1.e-6f) return false;
        heard = heard || softened < hard - .05f;
    }
    if (!moving.configure(-18.f, 4.f, 48.f, .35f, .42f)) return false;
    moving.reset();
    steady.reset();
    for (int i = 0; i < 113; ++i)
        if (moving.process(key) != steady.process(key)) return false;
    moving.setAutoRelease(true);
    for (int i = 0; i < static_cast<int>(rate * .02); ++i)
        if (moving.process(1.f) != steady.process(1.f)) return false;
    bool recoveredDifferently = false;
    for (int i = 0; i < static_cast<int>(rate * .09); ++i) {
        const float adaptive = moving.process(0.f);
        const float manual = steady.process(0.f);
        if (!std::isfinite(adaptive) || adaptive < 0.f || adaptive > 1.f) return false;
        recoveredDifferently = recoveredDifferently || std::abs(adaptive - manual) > .002f;
    }
    return heard && recoveredDifferently;
}
bool test(double rate) {
    using Style = adic::ModulatedEnvelope;
    const auto primary = Style::makeSeeds(4632,0);
    const auto other = Style::makeSeeds(4632,1);
    if (primary[0].bits == other[0].bits || primary[0].phase == other[0].phase) return false;
    Style left, copy, right;
    auto invalid = primary;
    invalid[0].bits = 0;
    for (int factor : {2, 4, 8, 16, 32}) {
        if (!left.prepare(rate * factor, primary, factor) || !left.configure(-25.f, 4.f, 48.f, .35f, .42f)) return false;
        for (int i = 0; i < 1403; ++i)
            if (!std::isfinite(left.process(i % 17 == 0 ? -.8f : .3f))) return false;
    }
    if (left.prepare(rate,invalid) || !left.prepare(rate,primary) ||
        !copy.prepare(rate,primary) || !right.prepare(rate,other)) return false;
    for (auto *instance : {&left, &copy, &right})
        if (!instance->configure(-25.f,4.f,48.f,.35f,.42f)) return false;
    bool seedHeard = false;
    float strongest = 1.f;
    const int frames = static_cast<int>(rate * .35);
    for (int i = 0; i < frames; ++i) {
        const float original = static_cast<float>(std::sin(i * .007) * .46 + std::cos(i * .032) * .2);
        const float sample = i == 200 ? 0.f : original;
        const float gain = left.process(i == 200 ? std::numeric_limits<float>::quiet_NaN() : sample);
        const float otherGain = right.process(sample);
        if (!std::isfinite(gain) || gain != copy.process(sample)) return false;
        strongest = std::min(strongest, gain);
        seedHeard = seedHeard || gain != otherGain;
    }
    left.reset();
    copy.reset();
    if (left.process(.52f) != copy.process(.52f)) return false;
    return seedHeard && strongest < .85f;
}
}
int main() {
    if (!testIndependentKeyFilters()) { std::cerr << "Independent key filter histories\n"; return 1; }
    if (!testIndependentGainTargets()) { std::cerr << "Independent gain targets\n"; return 1; }
    if (!testStereoAutomation()) { std::cerr << "Independent stereo detector automation\n"; return 1; }
    constexpr std::array rates{44100,48000,88200,96000,176400,192000,352800,384000,705600,768000};
    for (const int rate : rates)
        if (!test(rate) || !testAutomation(rate)) { std::cerr << "Modulated detector at rate " << rate << '\n'; return 1; }
    return 0;
}
