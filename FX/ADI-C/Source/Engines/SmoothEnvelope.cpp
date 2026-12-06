// SPDX-License-Identifier: AGPL-3.0-or-later
#include "SmoothEnvelope.h"
#include "AdaptiveFollower.h"
#include "../adi/mix/filters/ProcessingRate.hpp"
#include "DetectorShelf.h"
#include "EnvelopeMath.h"
#include "ModulatedTransfer.h"
#include "../adi/mix/filters/FiniteInput.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <cmath>

namespace adic {
namespace {
template <std::size_t size>
float interpolate(float x, const std::array<float, size> &coordinates, const std::array<float, size> &values) noexcept {
    const auto it = std::lower_bound(coordinates.begin(), coordinates.end(), x);
    if (it == coordinates.begin()) return values.front();
    if (it == coordinates.end()) return values.back();
    const auto index = static_cast<std::size_t>(it - coordinates.begin());
    const float fraction = (x - coordinates[index - 1]) / (coordinates[index] - coordinates[index - 1]);
    return fraction * (values[index] - values[index - 1]) + values[index - 1];
}
float compressionSlope(float ratio) {
    return ratio >= 99.9999008178711f ? 1.f : 1.f - 1.f / ratio;
}
}
bool SmoothEnvelope::prepare(double sampleRate, int rateMultiplier) noexcept {
    if (!adi::mix::filters::validProcessingRate(sampleRate, rateMultiplier)) return false;
    adi::mix::filters::Coefficients filterCoefficients;
    if (!designDetectorShelf(DetectorShelf::gentle, sampleRate, filterCoefficients) ||
        !filter.setCoefficients(filterCoefficients)) return false;
    coefficients = &EnvelopeExponent::prepare();
    rate = static_cast<float>(sampleRate);
    reset();
    return true;
}
void SmoothEnvelope::reset() noexcept {
    filter.reset();
    feedbackFast.level = feedbackSlow.level = mainFast.level = mainSlow.level = 0.;
    started = false;
    kneeDb.set(kneeDb.target, 73.f, rate, true);
    mix.set(mix.target, 2.f, rate, true);
    if (mainRatio.target >= 1.f) {
        for (auto *control : {&threshold, &mainRatio, &feedbackRatio, &thresholdFactor, &range})
            control->set(control->target, 1.f, rate, true);
        for (auto *follower : {&mainFast, &mainSlow, &feedbackFast, &feedbackSlow}) {
            follower->attackRamp.set(follower->attackRamp.target, 1.f, rate, true);
            follower->releaseRamp.set(follower->releaseRamp.target, 1.f, rate, true);
        }
        updateTransfer();
        updateTimes();
    }
    transferFrames = timeFrames = 0;
}
bool SmoothEnvelope::configure(float thresholdDb, float ratio, float requestedRange, float attack, float release, bool adaptiveRelease) noexcept {
    if (!(rate > 0.f && thresholdDb >= -60.f && thresholdDb <= 0.f && ratio >= 1.f && ratio <= 100.f &&
          requestedRange >= 0.f && requestedRange <= 60.f && attack >= 0.f && attack <= 1.f && release >= 0.f && release <= 1.f))
        return false;
    constexpr std::array fbX{0.f, 1.f, 1.2f, 3.f, 4.f}, fbY{0.f, 1.f, 1.1f, 1.4f, 1.6f};
    constexpr std::array mainX{.1f,.16f,.21f,.3f,.41f,.5f,.6f,.8f,.9f,1.f,1.1f,1.2f,2.f,2.5f,3.5f,4.5f,5.f};
    constexpr std::array mainY{.1f,.1048f,.1084f,.1092f,.11065387725830078f,.11248207092285156f,.11339759826660156f,.11431217193603516f,.11476898193359375f,.1154f,.1158f,.1178f,.1187f,.118f,.11476898193359375f,.1138f,.113f};
    const float scaled = static_cast<float>(ratio * .100000001490116);
    const float fbRatio = interpolate(scaled, fbX, fbY) * 10.f;
    threshold.set(thresholdDb, 61.f, rate, !started);
    mainRatio.set(ratio, 100.f, rate, !started);
    feedbackRatio.set(fbRatio, 17.f, rate, !started);
    thresholdFactor.set(interpolate(scaled, mainX, mainY) * 10.f, 1.f, rate, !started);
    range.set(requestedRange, 61.f, rate, !started);
    transferFrames = std::max({threshold.remaining(), mainRatio.remaining(), feedbackRatio.remaining(),
                               thresholdFactor.remaining(), range.remaining()});
    if (transferFrames > 0) ++transferFrames;
    else updateTransfer();
    const float a = (attack * attack) * (attack * .25f);
    const float r = static_cast<float>(std::abs(std::tan(static_cast<double>(release * release) * 1.20000004768372)) * .9641732355355818 + .0199999995529652);
    autoRelease = adaptiveRelease;
    if (autoRelease) {
        constexpr std::array releaseScale{.1f, 1.6f, 1.9f, 2.4f, 3.3f, 3.7f};
        constexpr std::array releaseTimes{.1f, 1.6f, 2.25f, 3.f, 4.5f, 5.1f};
        const float position = static_cast<float>(static_cast<double>(release * release) * 3.60000014305115 + .100000001490116);
        const float time = std::clamp(static_cast<float>(interpolate(position, releaseScale, releaseTimes) * .846822738647461), .1f, 10.f);
        mainFast.adaptiveTime = static_cast<float>(time * .851851463317871);
        mainSlow.adaptiveTime = time;
        feedbackFast.adaptiveTime = static_cast<float>(time * 1.0904595820011311);
        feedbackSlow.adaptiveTime = static_cast<float>(time * 1.23502540588379);
    }
    const float firstRelease = static_cast<float>(r * .434842109680176);
    const float secondRelease = static_cast<float>(r * 2.25011444091797);
    feedbackFast.attackRamp.set(static_cast<float>(a * .999086380004883), 101.f, rate, !started);
    feedbackFast.releaseRamp.set(static_cast<float>(firstRelease * 1.00868797302246), 102.f, rate, !started);
    feedbackFast.releaseShape = .9866940975189209f;
    feedbackSlow.attackRamp.set(static_cast<float>(a * 8.99405670166016), 900.f, rate, !started);
    feedbackSlow.releaseRamp.set(static_cast<float>(secondRelease * 1.00228691101074), 101.f, rate, !started);
    feedbackSlow.releaseCurve = mainSlow.releaseCurve = .00419999985024333f;
    mainFast.attackRamp.set(a, 1.f, rate, !started);
    mainFast.releaseRamp.set(firstRelease, 5.f, rate, !started);
    mainSlow.attackRamp.set(a * 9.f, 4.f, rate, !started);
    mainSlow.releaseRamp.set(secondRelease, 24.f, rate, !started);
    mainSlow.attackShape = .9040000438690186f;
    timeFrames = std::max({mainFast.attackRamp.remaining(), mainFast.releaseRamp.remaining(),
                           mainSlow.attackRamp.remaining(), mainSlow.releaseRamp.remaining(),
                           feedbackFast.attackRamp.remaining(), feedbackFast.releaseRamp.remaining(),
                           feedbackSlow.attackRamp.remaining(), feedbackSlow.releaseRamp.remaining()});
    if (timeFrames > 0) ++timeFrames;
    else updateTimes();
    return true;
}
void SmoothEnvelope::updateTransfer() noexcept {
    const float currentThreshold = threshold.next();
    fbThreshold = currentThreshold + .2149062156677246f;
    mainThreshold = currentThreshold * thresholdFactor.next();
    mainSlope = compressionSlope(mainRatio.next());
    fbSlope = compressionSlope(feedbackRatio.next());
    rangeDb = range.next();
}
void SmoothEnvelope::updateTimes() noexcept {
    for (auto *follower : {&feedbackFast, &feedbackSlow, &mainSlow}) {
        follower->attack = follower->attackRamp.next();
        follower->release = follower->releaseRamp.next();
    }
    const auto a = mainFast.attackRamp.next(), r = mainFast.releaseRamp.next();
    if (mainFast.attack != a || !started) {
        mainFast.attack = a;
        mainFast.rise = envelope_math::plainCoefficient(a, rate);
    }
    if (mainFast.release != r || !started) {
        mainFast.release = r;
        mainFast.fall = envelope_math::plainCoefficient(r, rate);
    }
}
float SmoothEnvelope::Follower::nonlinear(float target, float rate, const EnvelopeExponent &table) noexcept {
    const float error = target - static_cast<float>(level);
    const bool growing = error > 0.f;
    const float seconds = growing ? attack : release;
    const float shape = growing ? attackShape : releaseShape;
    const float delta = std::abs(error);
    const float change = (delta * seconds) * .1f;
    float t = shape * (seconds - change) + change;
    if (!growing && releaseCurve != 0.f) t += table.evaluate(-delta) * releaseCurve;
    const float frames = std::max(t * rate, .026165800169110298f);
    const float coefficient = 1.f - table.evaluate(-2.3025851249694824f / frames);
    level += static_cast<double>(coefficient * error);
    return static_cast<float>(level);
}
float SmoothEnvelope::Follower::adaptive(float target, float sampleRate) noexcept {
    return advanceAdaptiveFollower(level, target, sampleRate, attack, adaptiveTime, attackShape, releaseShape, releaseCurve);
}
float SmoothEnvelope::Follower::linear(float target) noexcept {
    const double difference = static_cast<double>(target) - level;
    level += (difference > 0. ? rise : fall) * difference;
    return static_cast<float>(level);
}
float SmoothEnvelope::fraction(float sample, float trigger, float slope) const noexcept {
    return modulated_transfer::scalar(sample, trigger, kneeWidth, slope, rangeDb);
}
void SmoothEnvelope::advanceControls() noexcept {
    started = true;
    if (transferFrames > 0) { updateTransfer(); --transferFrames; }
    if (timeFrames > 0) { updateTimes(); --timeFrames; }
    kneeWidth = kneeDb.next();
}
float SmoothEnvelope::feedbackLevel(float target, float& fast) noexcept {
    if (autoRelease) {
        fast = feedbackFast.adaptive(target, rate);
        const float slow = feedbackSlow.adaptive(target, rate);
        return std::clamp(std::max(fast * .760859489440918f, slow * .7686328887939453f), 0.f, 1.f);
    }
#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
    // The fast and slow followers receive the same target. Only the slow release
    // adds a curved term. Both accumulators remain double precision.
    const auto old = _mm_setr_pd(feedbackFast.level, feedbackSlow.level);
    const auto error = _mm_sub_ps(_mm_set1_ps(target), _mm_cvtpd_ps(old));
    const auto growing = _mm_cmpgt_ps(error, _mm_setzero_ps());
    const auto choose = [&](float riseFast, float riseSlow, float fallFast, float fallSlow) noexcept {
        return _mm_or_ps(_mm_and_ps(growing, _mm_setr_ps(riseFast, riseSlow, 0.f, 0.f)),
                         _mm_andnot_ps(growing, _mm_setr_ps(fallFast, fallSlow, 0.f, 0.f)));
    };
    const auto seconds = choose(feedbackFast.attack, feedbackSlow.attack, feedbackFast.release, feedbackSlow.release);
    const auto shape = choose(feedbackFast.attackShape, feedbackSlow.attackShape,
                              feedbackFast.releaseShape, feedbackSlow.releaseShape);
    const auto delta = _mm_andnot_ps(_mm_set1_ps(-0.f), error);
    const auto change = _mm_mul_ps(_mm_mul_ps(delta, seconds), _mm_set1_ps(.1f));
    auto t = _mm_add_ps(_mm_mul_ps(shape, _mm_sub_ps(seconds, change)), change);
    if ((_mm_movemask_ps(growing) & 2) == 0 && feedbackSlow.releaseCurve != 0.f) {
        const auto slowDelta = _mm_cvtss_f32(_mm_shuffle_ps(delta, delta, _MM_SHUFFLE(1, 1, 1, 1)));
        t = _mm_add_ps(t, _mm_setr_ps(0.f, coefficients->evaluate(-slowDelta) * feedbackSlow.releaseCurve, 0.f, 0.f));
    }
    const auto frames = _mm_max_ps(_mm_mul_ps(t, _mm_set1_ps(rate)), _mm_set1_ps(.026165800169110298f));
    const auto coefficient = _mm_sub_ps(_mm_set1_ps(1.f), coefficients->evaluatePair(
        _mm_div_ps(_mm_set1_ps(-2.3025851249694824f), frames)));
    const auto next = _mm_add_pd(old, _mm_cvtps_pd(_mm_mul_ps(coefficient, error)));
    _mm_store_sd(&feedbackFast.level, next);
    _mm_storeh_pd(&feedbackSlow.level, next);
    fast = static_cast<float>(feedbackFast.level);
    const float slow = static_cast<float>(feedbackSlow.level);
#else
    fast = feedbackFast.nonlinear(target, rate, *coefficients);
    const float slow = feedbackSlow.nonlinear(target, rate, *coefficients);
#endif
    return std::clamp(std::max(fast * .760859489440918f, slow * .7686328887939453f), 0.f, 1.f);
}
float SmoothEnvelope::outputGain(float target, float feedbackFastLevel) noexcept {
    const float m1 = autoRelease ? mainFast.adaptive(target, rate) : mainFast.linear(target);
    const float m2 = autoRelease ? mainSlow.adaptive(target, rate) : mainSlow.nonlinear(target, rate, *coefficients);
    const float weight = ((m1 * .6104259490966797f) * feedbackFastLevel) * -.012346267700195312f + 1.008093237876892f;
    return 1.f - std::max(m1 * weight, m2);
}
float SmoothEnvelope::reductionDb(float signedKey) noexcept {
    advanceControls();
    const float signal = adi::mix::filters::finiteInput(signedKey);
    float fast;
    const float fb = feedbackLevel(fraction(filter.processFinite(signal), fbThreshold, fbSlope), fast);
    const float gain = outputGain(fraction(signal * (1.f - fb), mainThreshold, mainSlope), fast);
    const float db = std::max(-180.f, envelope_math::logAmplitude(std::max(std::abs(gain), 1.e-10f)) * 8.68588924407959f);
    return -db;
}
float SmoothEnvelope::process(float signedKey) noexcept {
    const auto reduction = reductionDb(signedKey);
    return envelope_math::amplitudeFromLog(-(reduction * nextMix()) * .115129254758358f);
}

std::array<float, 2> SmoothEnvelope::stereoReduction(SmoothEnvelope& l, SmoothEnvelope& r, float left, float right) noexcept {
    l.advanceControls();
    r.advanceControls();
    left = adi::mix::filters::finiteInput(left);
    right = adi::mix::filters::finiteInput(right);
    const bool sharedCurve = l.kneeWidth == r.kneeWidth && l.rangeDb == r.rangeDb;
    const auto targets = [&](float a, float b, float lt, float rt, float ls, float rs) {
        if (sharedCurve && lt == rt && ls == rs)
            return modulated_transfer::targets(a, b, lt, l.kneeWidth, ls, l.rangeDb);
        return std::array{l.fraction(a, lt, ls), r.fraction(b, rt, rs)};
    };
    const auto fb = targets(l.filter.processFinite(left), r.filter.processFinite(right),
                            l.fbThreshold, r.fbThreshold, l.fbSlope, r.fbSlope);
    float fastL, fastR;
    const float feedL = left * (1.f - l.feedbackLevel(fb[0], fastL));
    const float feedR = right * (1.f - r.feedbackLevel(fb[1], fastR));
    const auto out = targets(feedL, feedR, l.mainThreshold, r.mainThreshold, l.mainSlope, r.mainSlope);
    const float gainL = l.outputGain(out[0], fastL), gainR = r.outputGain(out[1], fastR);
#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
    const auto level = _mm_set_ps(1.f, 1.f, std::max(std::abs(gainR), 1.e-10f), std::max(std::abs(gainL), 1.e-10f));
    const auto db = _mm_max_ps(_mm_set1_ps(-180.f), _mm_mul_ps(envelope_math::packedLogAmplitude(level), _mm_set1_ps(8.68588924407959f)));
    std::array<float, 4> result;
    _mm_storeu_ps(result.data(), db);
    return {-result[0], -result[1]};
#else
    const auto reduction = [](float gain) {
        return -std::max(-180.f, envelope_math::logAmplitude(std::max(std::abs(gain), 1.e-10f)) * 8.68588924407959f);
    };
    return {reduction(gainL), reduction(gainR)};
#endif
}
std::array<float, 2> SmoothEnvelope::stereoGain(SmoothEnvelope& l, SmoothEnvelope& r, float left, float right) noexcept {
    const auto db = stereoReduction(l, r, left, right);
    const auto x = -(db[0] * l.nextMix()) * .115129254758358f;
    const auto y = -(db[1] * r.nextMix()) * .115129254758358f;
#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
    std::array<float, 4> result;
    _mm_storeu_ps(result.data(), envelope_math::packedAmplitudeFromLog(_mm_set_ps(0.f, 0.f, y, x)));
    return {result[0], result[1]};
#else
    return {envelope_math::amplitudeFromLog(x), envelope_math::amplitudeFromLog(y)};
#endif
}
bool SmoothDetectorPair::prepare(double rate, int multiplier) noexcept {
    shared = true;
    return lanes[0].prepare(rate, multiplier);
}
bool SmoothDetectorPair::configure(float threshold, float ratio, float range, float attack, float release,
                                   float width, float amount, bool adaptiveRelease) noexcept {
    for (std::size_t i = 0; i < (shared ? 1u : 2u); ++i) {
        if (!lanes[i].configure(threshold, ratio, range, attack, release, adaptiveRelease)) return false;
        lanes[i].setTransfer(width, amount);
    }
    return true;
}
void SmoothDetectorPair::reset() noexcept {
    lanes[0].reset();
    shared = true;
}
SmoothEnvelope& SmoothDetectorPair::independent(std::size_t lane) noexcept {
    if (shared) {
        lanes[1] = lanes[0];
        shared = false;
    }
    return lanes[lane];
}
bool SmoothDetectorPair::commonKey(float left, float right) noexcept {
    if (!shared) return false;
    if (std::bit_cast<std::uint32_t>(left) == std::bit_cast<std::uint32_t>(right)) return true;
    independent(1);
    return false;
}
std::array<float, 2> SmoothDetectorPair::gain(float left, float right) noexcept {
    if (commonKey(left, right)) {
        const float gain = lanes[0].process(left);
        return {gain, gain};
    }
    return SmoothEnvelope::stereoGain(lanes[0], lanes[1], left, right);
}
std::array<float, 2> SmoothDetectorPair::reduction(float left, float right) noexcept {
    if (commonKey(left, right)) {
        const float db = lanes[0].reductionDb(left);
        return {db, db};
    }
    return SmoothEnvelope::stereoReduction(lanes[0], lanes[1], left, right);
}
float SmoothDetectorPair::nextMix(std::size_t lane) noexcept {
    if (!shared) return lanes[lane].nextMix();
    // Linked reduction is read once per channel, in output order.
    if (lane == 0) commonMix = lanes[0].nextMix();
    return commonMix;
}

}
