// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "../adi/mix/filters/MatchedSection.hpp"
#include "EnvelopeRamp.h"
#include <array>

namespace adic {

// Parallel optical detector. The programme remains unfiltered. Two time
// constants track a filtered key, and a slower branch tracks the direct key.
class OpticalFeedback {
public:
    bool prepare(double sampleRate, int rateMultiplier = 1) noexcept;
    bool configure(float thresholdDb, float publicRatio, float rangeDb,
                   float attackNormalized, float releaseNormalized, float kneeDb = 0.f) noexcept;
    void reset() noexcept;
    float process(float signedKey) noexcept;
    float reductionDb(float signedKey) noexcept;
    float filterKey(float signedKey) noexcept;
    float reductionFromLinked(float filteredMagnitude) noexcept;
    float gainFromLinked(float filteredMagnitude) noexcept;
    void setMix(float value) noexcept { mix.set(value, 2.f, rate, !started); }
    float nextMix() noexcept { return mix.next(); }
private:
    adi::mix::filters::DfiSection filter;
    float directSample{};
    std::array<float, 3> rise{}, fall{};
    std::array<EnvelopeRamp, 3> riseTime{}, fallTime{};
    EnvelopeRamp thresholdControl, ratioControl, rangeControl, widthControl;
    int timeFrames{}, transferFrames{};
    void updateTransfer() noexcept;
    void updateTimes() noexcept;
    std::array<double, 3> envelopes{};
    float fraction(float input, float knee, float extent) const noexcept;
    EnvelopeRamp mix{1.f, 1.f};
    bool started{};
    float rate{}, threshold{}, slope{}, range{}, width{};
};
}
