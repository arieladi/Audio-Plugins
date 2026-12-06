// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "EnvelopeRamp.h"
#include <algorithm>
#include <cmath>
#include <limits>

namespace adic {
// Differential saturation detector. Its feedback comes from the preceding
// shaped sample, independently of range limiting on the output gain.
class FeedbackValve {
public:
    void prepare(float newRate) noexcept {
        rate = newRate;
        lastAttack = lastRelease = -1.f;
        reset();
    }
    void reset() noexcept {
        envelope = feedback = 0.;
        hasAudio = false;
        threshold.set(threshold.target, 61.f, rate, true);
        ratio.set(ratio.target, 80.f, rate, true);
        knee.set(knee.target, 72.f, rate, true);
        attack.set(attack.target, 1.f, rate, true);
        release.set(release.target, 3.f, rate, true);
        refreshTransfer();
        refreshTimes();
        remaining = 0;
    }
    void configure(float requestedThreshold, float publicRatio, float rangeDb, float attackControl,
                   float releaseControl, float requestedKnee) noexcept {
        const float squared = attackControl * attackControl;
        const float scaled = (squared * attackControl) * (1.f - attackControl) + squared;
        const auto at = static_cast<float>(scaled * .248999997973442 + .00100000004749745);
        const auto rt = static_cast<float>(std::tan(static_cast<double>(releaseControl * releaseControl) *
                                                    1.20000004768372) * .9700048765399298 + .00499999988824129);
        const auto ratioTarget = mapRatio(publicRatio);
        const auto attackTarget = std::clamp(at, .001f, .25f);
        if (threshold.target != requestedThreshold || ratio.target != ratioTarget || knee.target != requestedKnee ||
            attack.target != attackTarget || release.target != rt) beginSpan();
        threshold.set(requestedThreshold, 61.f, rate, !hasAudio);
        ratio.set(ratioTarget, 80.f, rate, !hasAudio);
        knee.set(requestedKnee, 72.f, rate, !hasAudio);
        attack.set(attackTarget, 1.f, rate, !hasAudio);
        release.set(rt, 3.f, rate, !hasAudio);
        adaptiveTime = static_cast<float>(static_cast<double>(releaseControl * releaseControl) * 3.60000014305115 + .100000001490116);
        range = rangeDb;
        remaining = std::max({threshold.remaining(), ratio.remaining(), knee.remaining(),
                              attack.remaining(), release.remaining()});
        if (remaining) ++remaining;
        else { refreshTransfer(); refreshTimes(); }
    }
    void beginSpan() noexcept { tileFrames = 0; }
    void setAdaptiveRelease(bool enabled) noexcept { adaptiveRelease = enabled; }
    float process(float magnitude) noexcept {
        hasAudio = true;
        if (remaining) {
            if (tileFrames == 0) {
                threshold.anchor(); ratio.anchor(); knee.anchor(); attack.anchor(); release.anchor();
                tileFrames = 256;
            }
            refreshTransfer(); refreshTimes();
            --tileFrames;
            --remaining;
        }
        const double previous = std::abs(feedback);
        float target = 0.f;
        if (kneeDb <= std::numeric_limits<float>::epsilon()) {
            target = static_cast<float>(std::max(0., previous - thresholdGain));
        } else {
            const auto level = static_cast<float>(previous);
            const float db = level > 1e-10f ? std::max(-180.f, 20.f * std::log10(level)) : -180.f;
            float above = db - thresholdDb;
            const float halfKnee = kneeDb * .5f;
            if (std::abs(above) <= halfKnee) {
                const float fraction = (halfKnee + above) / kneeDb;
                above = (fraction * fraction) * halfKnee;
            }
            const float damped = static_cast<float>(std::exp(-static_cast<double>(std::max(0.f, above)) * dbToLog));
            target = static_cast<float>((1.f - damped) * previous);
        }
        const double error = static_cast<double>(target) - envelope;
        float coefficient = error > 0. ? rise : fall;
        if (adaptiveRelease && error < 0.) {
            const auto seconds = static_cast<float>(adaptiveTime / (1. + std::sqrt(feedbackRatio * envelope)));
            coefficient = 1.f - std::exp(-2.3025851249694824f / (rate * seconds));
        }
        envelope += coefficient * error;
        const float bias = static_cast<float>(feedbackRatio * envelope);
        const float drive = std::max(std::abs(magnitude) * preGain, 1e-4f);
        const float differential = saturate(bias + drive) - saturate(bias - drive);
        const double saturated = static_cast<double>(differential) * .5;
        feedback = saturated * inverseGain;
        const float gain = std::abs(static_cast<float>(saturated / drive));
        const float level = gain > 1e-10f ? std::max(-180.f, std::log10(gain) * 20.f) : -180.f;
        return std::min(range, -level);
    }
private:
    static constexpr double dbToLog = .1151292546497023;
    static constexpr float preGain = .5011872336272722f, inverseGain = 1.f / preGain;
    static float saturate(float input) noexcept {
        const float x = std::clamp(input * -.6933333277702332f, -12.5f, 7.902205944061279f);
        const float shifted = x + 25.f;
        const float curve = ((x * 2.844788866696035e-7f) * shifted) * (x * shifted);
        return std::tanh(-((.05769231170415878f - curve) * shifted * x));
    }
    static float mapRatio(float value) noexcept {
        const float x = static_cast<float>(value * .100000001490116);
        if (x <= .1f) return 1.f;
        if (x <= 1.f) return (((x - .1f) / (1.f - .1f)) * (4.f - .1f) + .1f) * 10.f;
        return (std::min(1.f, (x - 1.f) / 9.f) * 4.f + 4.f) * 10.f;
    }
    void refreshTransfer() noexcept {
        const float t = threshold.next();
        if (t != thresholdDb) {
            thresholdDb = t;
            thresholdGain = static_cast<float>(std::exp(static_cast<double>(t) * dbToLog));
        }
        const float k = knee.next();
        const float r = ratio.next();
        if (k != kneeDb || r != lastRatio) {
            kneeDb = k;
            lastRatio = r;
            const float shaped = (1.f - std::sqrt(k * (1.f / 60.f)) * .5f) * r;
            feedbackRatio = shaped - shaped / std::max(shaped, 1.f);
        }
    }
    void refreshTimes() noexcept {
        const auto coefficient = [this](float seconds) {
            return seconds > 0.f ? 1.f - std::exp(-2.3025851249694824f / (rate * seconds)) : 1.f;
        };
        const float at = attack.next(), rt = release.next();
        if (lastAttack != at) { lastAttack = at; rise = coefficient(at); }
        if (lastRelease != rt) { lastRelease = rt; fall = coefficient(rt); }
    }
    AnchoredControlRamp threshold, ratio, knee, attack, release;
    float rate = 48000.f, range = 60.f, rise = 1.f, fall = 1.f;
    float thresholdDb = 0.f, thresholdGain = 1.f, kneeDb = 0.f, feedbackRatio = 0.f;
    float lastAttack = -1.f, lastRelease = -1.f, lastRatio = -1.f;
    double envelope = 0., feedback = 0.;
    int remaining = 0, tileFrames = 0;
    float adaptiveTime = .1f;
    bool hasAudio = false, adaptiveRelease = false;
};
}
