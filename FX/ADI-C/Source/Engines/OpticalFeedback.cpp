// SPDX-License-Identifier: AGPL-3.0-or-later
#include "OpticalFeedback.h"
#include "../adi/mix/filters/ProcessingRate.hpp"
#include "EnvelopeMath.h"
#include "DetectorShelf.h"
#include "../adi/mix/filters/FiniteInput.hpp"
#include <algorithm>
#include <cmath>
#include <numbers>

namespace adic {
bool OpticalFeedback::prepare(double sampleRate, int rateMultiplier) noexcept {
    if (!adi::mix::filters::validProcessingRate(sampleRate, rateMultiplier)) return false;
    adi::mix::filters::Coefficients coefficients;
    if (!designDetectorShelf(DetectorShelf::dark, sampleRate, coefficients) || !filter.setCoefficients(coefficients)) return false;
    rate = static_cast<float>(sampleRate);
    reset();
    return true;
}
void OpticalFeedback::reset() noexcept {
    filter.reset();
    directSample = 0.f;
    envelopes.fill(0.);
    started = false;
    mix.set(mix.target, 2.f, rate, true);
    if (ratioControl.target >= 1.f) {
        for (auto *control : {&thresholdControl, &ratioControl, &rangeControl, &widthControl})
            control->set(control->target, 1.f, rate, true);
        for (std::size_t lane = 0; lane < riseTime.size(); ++lane) {
            riseTime[lane].set(riseTime[lane].target, 1.f, rate, true);
            fallTime[lane].set(fallTime[lane].target, 1.f, rate, true);
        }
        updateTransfer();
        updateTimes();
    }
    timeFrames = transferFrames = 0;
}
bool OpticalFeedback::configure(float thresholdDb, float publicRatio, float rangeDb,
                                float attackNormalized, float releaseNormalized, float kneeDb) noexcept {
    if (!(rate > 0.f && thresholdDb >= -60.f && thresholdDb <= 0.f && publicRatio >= 1.f && publicRatio <= 100.f &&
          rangeDb >= 0.f && rangeDb <= 60.f && attackNormalized >= 0.f && attackNormalized <= 1.f &&
          releaseNormalized >= 0.f && releaseNormalized <= 1.f && kneeDb >= 0.f && kneeDb <= 72.f))
        return false;
    const float attack = (attackNormalized * attackNormalized) * (attackNormalized * .25f);
    const float release = static_cast<float>(std::abs(std::tan(static_cast<double>(releaseNormalized * releaseNormalized) * 1.20000004768372)) * .9719488186695558);
    constexpr std::array riseFactor{.9980000257492065f, 9.991999626159668f, 149.94000244140625f};
    constexpr std::array riseBase{.0005000000237487257f, .0020000000949949026f, .014999999664723873f};
    constexpr std::array fallFactor{.5960000157356262f, 1.7879999876022339f, 4.76800012588501f};
    constexpr std::array fallBase{.009999999776482582f, .029999999329447746f, .07999999821186066f};
    constexpr std::array riseSpan{1.f, 3.f, 38.f};
    constexpr std::array fallSpan{2.f, 5.f, 13.f};
    timeFrames = 0;
    for (std::size_t i = 0; i < envelopes.size(); ++i) {
        riseTime[i].set(attack * riseFactor[i] + riseBase[i], riseSpan[i], rate, !started);
        fallTime[i].set(release * fallFactor[i] + fallBase[i], fallSpan[i], rate, !started);
        timeFrames = std::max({timeFrames, riseTime[i].remaining(), fallTime[i].remaining()});
    }
    thresholdControl.set(thresholdDb, 61.f, rate, !started);
    ratioControl.set(publicRatio, 100.f, rate, !started);
    rangeControl.set(rangeDb, 61.f, rate, !started);
    widthControl.set(kneeDb, 73.f, rate, !started);
    transferFrames = std::max({thresholdControl.remaining(), ratioControl.remaining(), rangeControl.remaining(),
                               widthControl.remaining()});
    if (transferFrames > 0) ++transferFrames;
    else updateTransfer();
    if (timeFrames > 0) ++timeFrames;
    else updateTimes();
    return true;
}
void OpticalFeedback::updateTimes() noexcept {
    for (std::size_t i = 0; i < envelopes.size(); ++i) {
        rise[i] = envelope_math::plainCoefficient(riseTime[i].next(), rate);
        fall[i] = envelope_math::plainCoefficient(fallTime[i].next(), rate);
    }
}
void OpticalFeedback::updateTransfer() noexcept {
    threshold = thresholdControl.next();
    const float ratio = ratioControl.next();
    slope = ratio >= 99.9999008178711f ? 1.f : 1.f - 1.f / ratio;
    range = rangeControl.next();
    width = widthControl.next();
}
float OpticalFeedback::fraction(float input, float knee, float extent) const noexcept {
    const float db = std::max(-180.f, envelope_math::logAmplitude(std::max(std::abs(input), 1.e-10f)) * 8.68588924407959f);
    float excess = db - threshold;
    const float half = knee * .5f;
    if (knee > 0.f && std::abs(excess) <= half) {
        const float z = (excess + half) / knee;
        excess = (z * z) * half;
    }
    const float reduction = std::clamp(excess * slope, 0.f, extent);
    return 1.f - envelope_math::amplitudeFromLog(-reduction * .115129254758358f);
}
float OpticalFeedback::filterKey(float signedKey) noexcept {
    directSample = adi::mix::filters::finiteInput(signedKey);
    return filter.processFinite(directSample);
}
float OpticalFeedback::reductionFromLinked(float filteredMagnitude) noexcept {
    started = true;
    if (timeFrames > 0) { updateTimes(); --timeFrames; }
    if (transferFrames > 0) { updateTransfer(); --transferFrames; }
    const float primary = fraction(filteredMagnitude, width, range);
    const float direct = fraction(directSample, 30.f, 60.f);
    std::array<float, 3> levels{};
    for (std::size_t i = 0; i < envelopes.size(); ++i) {
        const float target = i < 2 ? primary * primary : direct * direct;
        const double delta = static_cast<double>(target) - envelopes[i];
        envelopes[i] += delta * (delta > 0. ? rise[i] : fall[i]);
        levels[i] = static_cast<float>(envelopes[i]);
    }
    const float sum = (levels[0] * .8f + levels[1] * .15f) + levels[2] * .05f;
    const float gain = 1.f - std::sqrt(sum);
    const float db = std::max(-180.f, envelope_math::logAmplitude(std::max(std::abs(gain), 1.e-10f)) * 8.68588924407959f);
    return -db;
}
float OpticalFeedback::gainFromLinked(float filteredMagnitude) noexcept {
    const float reduction = reductionFromLinked(filteredMagnitude);
    return envelope_math::amplitudeFromLog(-(reduction * nextMix()) * .115129254758358f);
}
float OpticalFeedback::reductionDb(float signedKey) noexcept {
    return reductionFromLinked(filterKey(signedKey));
}
float OpticalFeedback::process(float signedKey) noexcept {
    return gainFromLinked(filterKey(signedKey));
}
}
