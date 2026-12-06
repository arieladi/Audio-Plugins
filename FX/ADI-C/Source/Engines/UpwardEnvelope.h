// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "AdaptiveFollower.h"
#include "EnvelopeMath.h"
#include "EnvelopeRamp.h"
#include "PackedEnvelopeMath.h"
#include "../adi/mix/filters/ProcessingRate.hpp"
#include "../adi/mix/filters/FiniteInput.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <limits>

namespace adic {

// The detector produces attenuation relative to the boost of the quietest
// signal. Apply that quiet-signal boost after multiplying the programme by
// the detector gain, so it can also be placed after the gain-delay line.
class UpwardEnvelope {
public:
    bool prepare(double newRate, int rateMultiplier = 1) noexcept {
        if (!adi::mix::filters::validProcessingRate(newRate, rateMultiplier)) return false;
        rate = static_cast<float>(newRate);
        keyFall = envelope_math::plainCoefficient(.005000000353902578f, rate);
        reset();
        return true;
    }
    void reset() noexcept {
        detector = reduction = 0.;
        started = false;
        quietRange.set(quietRange.target, 60.f, rate, true);
        amountRamp.set(amountRamp.target, 2.f, rate, true);
    }

    static float quietBoost(float distance, float knee, float slope, float extent) noexcept {
        if (distance <= 0.f) return 0.f;
        float over = distance - .5f * knee;
        if (distance < knee) {
            const float fraction = distance / knee;
            over = (fraction * fraction) * (.5f * knee);
        }
        return std::clamp(over * slope, 0.f, extent);
    }
    static float makeupDb(float threshold, float ratio, float extent, float attack, float knee,
                          float amount, bool external, bool automatic) noexcept {
        const float capped = std::min(36.f, extent);
        const float slope = (2.f - 1.f / ratio) - 1.f;
        const float quiet = quietBoost(threshold + 180.f, knee, slope, capped);
        const float fraction = 1.f - std::min(1.f, -threshold / std::max(capped, .001f));
        const float attackRoot = std::sqrt(attack);
        const float weighted = attackRoot * fraction;
        float db = external ? 0.f : (quiet - (weighted - weighted / ratio) * quiet) * amount;
        if (automatic)
            db += ((quiet * (1.f - attackRoot)) *
                   (fraction * (1.f - 1.f / ratio) * (-.6f + knee / 144.f))) * amount;
        return std::min(60.f, db);
    }
    bool configure(float threshold, float ratio, float extent, float attack, float release, float knee = 0.f,
                   float amount = 1.f, bool adaptiveRelease = false) noexcept {
        if (!(rate > 0.f && threshold >= -60.f && threshold <= 0.f && ratio >= 1.f && ratio <= 100.f &&
              extent >= 0.f && extent <= 60.f && attack >= 0.f && attack <= 1.f && release >= 0.f && release <= 1.f &&
              knee >= 0.f && knee <= 72.f && amount >= 0.f && amount <= 2.f))
            return false;
        const float newRange = std::min(36.f, extent);
        const float newSlope = (2.f - 1.f / ratio) - 1.f;
        if (thresholdDb != threshold || rangeDb != newRange || slope != newSlope || kneeDb != knee) {
            thresholdDb = threshold;
            rangeDb = newRange;
            slope = newSlope;
            kneeDb = knee;
            // This power of two is at least 5.8 dB above any supported threshold.
            // Beyond it the upward transfer always contributes exactly zero boost.
            noBoostAmplitude = slope > 0.f && rangeDb > 0.f
                    ? std::ldexp(1.f, static_cast<int>(threshold / 6.f) + 1) : 0.f;
            fullBoostAmplitude = -1.f;
            if (noBoostAmplitude > 0.f) {
                const float atFullBoost = thresholdDb - std::max(kneeDb, .5f * kneeDb + rangeDb / slope);
                if (atFullBoost >= -180.f)
                    fullBoostAmplitude = std::ldexp(1.f, static_cast<int>(atFullBoost / 6.f) - 2);
            }
            baseline = quietBoost(thresholdDb + 180.f, kneeDb, slope, rangeDb);
        }
        quietRange.set(baseline, 60.f, rate, !started);
        amountRamp.set(amount, 2.f, rate, !started);
        attackSeconds = (attack * attack) * (attack * .25f);
        automatic = adaptiveRelease;
        if (automatic) {
            adaptiveSeconds = (release * release) * 9.f + 1.f;
            const float frames = attackSeconds * rate;
            adaptiveRise = frames > std::numeric_limits<float>::epsilon()
                    ? 1. - static_cast<double>(envelope_math::amplitudeFromLog(-2.3025851249694824f / frames)) : 1.;
            return true;
        }
        const float releasePosition = release <= .8f
                ? (release / .8f) * .5f
                : ((release - .8f) / (1.f - .8f)) * .5f + .5f;
        const float releaseSeconds = static_cast<float>(releasePosition * 2.29999995231628 + .200000002980232);
        rise = envelope_math::plainCoefficient(attackSeconds, rate);
        fall = envelope_math::plainCoefficient(releaseSeconds, rate);
        return true;
    }
    float reductionDb(float keySample) noexcept {
        const float magnitude = followKey(keySample);
        if (magnitude >= noBoostAmplitude) return followBoost(0.f);
        if (magnitude <= fullBoostAmplitude) return followBoost(rangeDb);
        const float level = envelope_math::logAmplitude(std::max(magnitude, 1.e-10f)) * 8.68588924407959f;
        return followLevel(std::max(-180.f, level));
    }
    float nextMix() noexcept { return amountRamp.next(); }
    float process(float selectedKey) noexcept {
        return envelope_math::amplitudeFromLog((-reductionDb(selectedKey) * nextMix()) * .115129254758358f);
    }
    static std::array<float, 2> stereoGain(UpwardEnvelope& left, UpwardEnvelope& right,
                                           float leftKey, float rightKey) noexcept {
#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
        const float leftAmplitude = left.followKey(leftKey);
        const float rightAmplitude = right.followKey(rightKey);
        float leftReduction, rightReduction;
        if (leftAmplitude >= left.noBoostAmplitude && rightAmplitude >= right.noBoostAmplitude) {
            leftReduction = left.followBoost(0.f);
            rightReduction = right.followBoost(0.f);
        } else if (leftAmplitude <= left.fullBoostAmplitude && rightAmplitude <= right.fullBoostAmplitude) {
            leftReduction = left.followBoost(left.rangeDb);
            rightReduction = right.followBoost(right.rangeDb);
        } else {
            const auto magnitude = _mm_setr_ps(leftAmplitude, rightAmplitude, 1.f, 1.f);
            const auto log = envelope_math::packedLogAmplitude(_mm_max_ps(magnitude, _mm_set1_ps(1.e-10f)));
            const auto levels = std::bit_cast<std::array<float, 4>>(
                _mm_max_ps(_mm_set1_ps(-180.f), _mm_mul_ps(log, _mm_set1_ps(8.68588924407959f))));
            leftReduction = left.followLevel(levels[0]);
            rightReduction = right.followLevel(levels[1]);
        }
        const float leftDb = -leftReduction * left.nextMix();
        const float rightDb = -rightReduction * right.nextMix();
        const auto exponents = _mm_mul_ps(_mm_setr_ps(leftDb, rightDb, 0.f, 0.f), _mm_set1_ps(.115129254758358f));
        const auto gains = std::bit_cast<std::array<float, 4>>(envelope_math::packedAmplitudeFromLog(exponents));
        return {gains[0], gains[1]};
#else
        return {left.process(leftKey), right.process(rightKey)};
#endif
    }

private:
    float followKey(float sample) noexcept {
        started = true;
        const float magnitude = std::abs(adi::mix::filters::finiteInput(sample));
        const double difference = magnitude - detector;
        detector += (difference > 0. ? 1. : keyFall) * difference;
        return static_cast<float>(detector);
    }
    float followLevel(float level) noexcept {
        const float boost = quietBoost(thresholdDb - level, kneeDb, slope, rangeDb);
        return followBoost(boost);
    }
    float followBoost(float boost) noexcept {
        const float target = quietRange.next() - boost;
        const double error = static_cast<double>(target) - reduction;
        if (automatic) {
            if (error <= -std::numeric_limits<float>::epsilon())
                return advanceAdaptiveFollower(reduction, target, rate, attackSeconds, adaptiveSeconds, 1.f, 1.f, 0.f);
            reduction += adaptiveRise * error;
        } else {
            reduction += (error > 0. ? rise : fall) * error;
        }
        return static_cast<float>(reduction);
    }
    float rate{}, keyFall{}, rise{}, fall{}, thresholdDb{}, rangeDb{}, slope{}, baseline{}, kneeDb{};
    EnvelopeRamp quietRange, amountRamp;
    float attackSeconds{}, adaptiveSeconds{}, noBoostAmplitude{}, fullBoostAmplitude{-1.f};
    bool started{}, automatic{};
    double detector{}, reduction{}, adaptiveRise{};
};

} // namespace adic
