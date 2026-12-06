// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "EnvelopeExponent.h"
#include "EnvelopeRamp.h"
#include "../adi/mix/filters/MatchedSection.hpp"
#include <array>

namespace adic {
// Feedback and feed-forward detectors share the programme input. The filtered
// branch controls the level seen by the feed-forward detector.
class SmoothEnvelope {
public:
    bool prepare(double sampleRate, int rateMultiplier = 1) noexcept;
    bool configure(float thresholdDb, float ratio, float rangeDb, float normalizedAttack, float normalizedRelease, bool adaptiveRelease = false) noexcept;
    void reset() noexcept;
    float process(float signedKey) noexcept;
    float reductionDb(float signedKey) noexcept;
    static std::array<float, 2> stereoReduction(SmoothEnvelope&, SmoothEnvelope&, float left, float right) noexcept;
    static std::array<float, 2> stereoGain(SmoothEnvelope&, SmoothEnvelope&, float left, float right) noexcept;
    float nextMix() noexcept { return mix.next(); }
    void setTransfer(float width, float reductionMix) noexcept {
        kneeDb.set(width, 73.f, rate, !started);
        mix.set(reductionMix, 2.f, rate, !started);
    }

private:
    struct Follower {
        double level{};
        float attack{}, release{}, attackShape{1}, releaseShape{1}, releaseCurve{};
        float rise{}, fall{}, adaptiveTime{};
        float adaptive(float target, float rate) noexcept;
        EnvelopeRamp attackRamp, releaseRamp;
        float nonlinear(float target, float rate, const EnvelopeExponent &coefficients) noexcept;
        float linear(float target) noexcept;
    };
    float fraction(float signal, float trigger, float slope) const noexcept;
    void advanceControls() noexcept;
    float feedbackLevel(float target, float& fast) noexcept;
    float outputGain(float target, float feedbackFastLevel) noexcept;
    void updateTransfer() noexcept;
    void updateTimes() noexcept;
    adi::mix::filters::DfiSection filter;
    const EnvelopeExponent *coefficients{};
    Follower feedbackFast, feedbackSlow, mainFast, mainSlow;
    float kneeWidth{};
    EnvelopeRamp kneeDb, mix{1.f, 1.f}, threshold, mainRatio, feedbackRatio, thresholdFactor, range;
    int transferFrames{}, timeFrames{};
    bool started{}, autoRelease{};
    float rate{}, fbSlope{}, mainSlope{}, mainThreshold{}, fbThreshold{}, rangeDb{};
};
// Equal inputs may share a detector only from reset until the first split.
// Both controls are common to the pair. Once split, each history stays live.
class SmoothDetectorPair {
public:
    bool prepare(double rate, int multiplier) noexcept;
    bool configure(float threshold, float ratio, float range, float attack, float release,
                   float width, float amount, bool adaptiveRelease = false) noexcept;
    void reset() noexcept;
    std::array<float, 2> gain(float left, float right) noexcept;
    std::array<float, 2> reduction(float left, float right) noexcept;
    float nextMix(std::size_t lane) noexcept;
    SmoothEnvelope& independent(std::size_t lane) noexcept;
    SmoothEnvelope* independentLanes() noexcept { return shared ? nullptr : lanes.data(); }

private:
    bool commonKey(float left, float right) noexcept;
    std::array<SmoothEnvelope, 2> lanes;
    bool shared{true};
    float commonMix{};
};

}
