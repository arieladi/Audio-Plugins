#include "CleanStrip.h"
#include "adi/mix/filters/FiniteInput.hpp"
#include <algorithm>
#include <cmath>
#include <limits>

namespace adic {
namespace {
using Pair = std::array<float, 2>;
template<auto evaluate>
Pair legacyPair(void* state, float left, float right) noexcept {
    auto* lanes = static_cast<LegacyEnvelope*>(state);
    return evaluate(lanes[0], lanes[1], left, right);
}
float mixGain(float level, float amount) noexcept {
    if (amount <= std::numeric_limits<float>::epsilon()) return 1.f;
    if (amount == 1.f) return level;
    return std::pow(amount < .999f ? std::max(.001f, level) : level, amount);
}
Pair gains(float level, float balance, float amount, bool dry) noexcept {
    const float first = level - std::max(balance, 0.f) * level;
    const float second = (1.f + std::min(balance, 0.f)) * level;
    if (dry) return {first * amount, second * amount};
    return {mixGain(first, amount), mixGain(second, amount)};
}
Pair midSide(float l, float r, Pair g) noexcept {
    if (std::abs(g[0] - 1.f) <= std::numeric_limits<float>::epsilon() &&
        std::abs(g[1] - 1.f) <= std::numeric_limits<float>::epsilon()) return {l, r};
    if (g[0] == 0.f && g[1] == 0.f) return {0.f, 0.f};
    const float side = (r - l) * .5f;
    const float mid = (l + side) * g[0];
    return {mid - side * g[1], mid + side * g[1]};
}
auto keyedSettings(const CleanStripSettings &s) noexcept {
    auto result = s.dynamics;
    result.keySource = adi::mix::compressor::KeySource::External;
    if (s.style == StripStyle::Upward) {
        const float db = UpwardEnvelope::makeupDb(result.thresholdDb, result.ratio, result.rangeDb, result.attack,
                                                   result.kneeDb, result.reductionMix, s.external, result.autoGain);
        result.detectorMakeup = static_cast<float>(std::exp(static_cast<double>(db) * .1151292546497023));
        using Source = adi::mix::compressor::DetectorMakeupSource;
        result.detectorMakeupSource = s.external ? Source::ExternalKey : Source::Programme;
    }
    if (s.style == StripStyle::Vocal) {
        const float effectiveAhead = std::min({s.lookaheadMs, static_cast<float>(s.maximumLookaheadMs), 1.5f});
        result.holdMs = std::max(result.holdMs, .67f * (1.5f - effectiveAhead));
    }
    return result;
}
}

bool CleanStrip::prepare(double rate, int maximumFrames, const CleanStripSettings &s, int rateMultiplier,
                         adi::mix::compressor::HoldStorage *hold, Lookahead *delay,
                         adi::mix::compressor::HoldStorage *masteringHistory, KeyMonitor *monitor,
                         ThreeBandHistory* sharedThreeBand, adi::mix::compressor::HoldStorage* colourHistory, bool mixBandDryAtHost) {
    if (maximumFrames <= 0 || maximumFrames > 4096) return false;
    ready = processed = false;
    hostBandMix = mixBandDryAtHost;
    if (!threeBand.prepare(rate, rateMultiplier) || !characterRack.prepare(rate, s.modulationSeed, colourHistory)) return false;
    if (!sharedThreeBand) {
        ownedThreeBandHistory = std::make_unique<ThreeBandHistory>();
        if (!ownedThreeBandHistory->prepare(rate)) return false;
    }
    threeBandHistory = sharedThreeBand ? sharedThreeBand : ownedThreeBandHistory.get();
    auto initial = keyedSettings(s);
    initial.holdMs = 0.f;
    if (compressor.prepare({rate, maximumFrames, 2, rateMultiplier}, initial) != adi::mix::compressor::Status::Ok ||
        filters.prepare({rate / rateMultiplier, maximumFrames, 2, adi::mix::key_eq::MovingLane::None, true}, s.keyFilters)
            != adi::mix::key_eq::Status::Ok)
        return false;
    if (rateMultiplier > 1 && colourKeyFilters.prepare(
            {rate, maximumFrames, 2, adi::mix::key_eq::MovingLane::None, true, rateMultiplier}, s.keyFilters)
            != adi::mix::key_eq::Status::Ok) return false;
    masteringWindow = static_cast<std::uint32_t>(std::ceil(rate * .01));
    if (!masteringHistory && !localMasteringHistory.prepare(rate, 10.f)) return false;
    masteringPeaks = masteringHistory ? masteringHistory : &localMasteringHistory;
    if (masteringPeaks->maximumFrames() < masteringWindow) return false;
    preparedSeed = s.modulationSeed;
    if (!smooth.prepare(rate, rateMultiplier)) return false;
    for (std::size_t i = 0; i < legacy.size(); ++i) {
        if (!modulated[i].prepare(rate, ModulatedEnvelope::makeSeeds(preparedSeed, static_cast<unsigned>(i)), rateMultiplier)) return false;
        legacy[i].attachMasteringHistory(*masteringPeaks, i);
        if (!legacy[i].prepare(rate, rateMultiplier)) return false;
        if (!upward[i].prepare(rate, rateMultiplier) || !optical[i].prepare(rate, rateMultiplier)) return false;
    }
    const auto held = compressor.attachVariableHold(hold ? *hold : threeBandHistory->hold.fullBandStorage());
    if (held != adi::mix::compressor::Status::Ok) return false;
    processingRate = rate;
    processingFactor = rateMultiplier;
    keyNormaliser.prepare(rate / rateMultiplier);
    colourKeyNormaliser.prepare(rate);
    ahead = delay ? delay : &localDelay;
    if (!(delay ? ahead->activate(rate, rateMultiplier) : ahead->prepare(rate, rateMultiplier))) return false;
    keyMonitor = monitor ? monitor : &localMonitor;
    if (!(monitor ? monitor->activate(rate / rateMultiplier) : localMonitor.prepare(rate))) return false;
    for (auto &plane : scratch) plane.resize(static_cast<std::size_t>(maximumFrames));
    capacity = maximumFrames;
    return configure(s);
}
void CleanStrip::reset() noexcept {
    characterRack.reset();
    processed = false;
    for (std::size_t lane = 0; lane < dryMixRamp.size(); ++lane)
        dryMixRamp[lane].set(dryGain[lane], 1.f, 1.f, true);
    for (std::size_t lane = 0; lane < inputRamps.size(); ++lane) {
        inputRamps[lane].set(inputGain[lane], 1.f, 1.f, true);
        wetRamps[lane].set(wetGain[lane], 1.f, 1.f, true);
        outputRamps[lane].set(outputGain[lane], 1.f, 1.f, true);
    }
    baseKeyRamp.set(keyGain, 1.f, 1.f, true);
    colourKeyRamp.set(keyGain, 1.f, 1.f, true);
    sourceBlend.set(saved.external ? 1.f : 0.f, 1.f, static_cast<float>(processingRate / processingFactor), true);
    internalSourceBlend.set(saved.external ? 0.f : 1.f, 1.f, static_cast<float>(processingRate / processingFactor), true);
    monitorLink.set(saved.dynamics.stereoLink, 2.f, static_cast<float>(processingRate), true);
    compressor.reset();
    if (saved.style == StripStyle::ThreeBand) threeBand.reset();
    keyNormaliser.reset();
    filters.reset();
    colourKeyNormaliser.reset();
    if (colourKeyFilters.isPrepared()) colourKeyFilters.reset();
    ahead->reset();
    keyMonitor->reset();
    if (masteringPeaks && saved.style == StripStyle::Mastering)
        masteringPeaks->activate(this, ++masteringEpoch, masteringWindow);
    for (auto &lane : legacy) lane.reset();
    smooth.reset();
    for (auto &lane : optical) lane.reset();
    for (auto &lane : modulated) lane.reset();
    for (auto &lane : upward) lane.reset();
}
bool CleanStrip::configure(const CleanStripSettings &s, bool resumeWet) noexcept {
    if (ready && s == saved) return true;
    if (!compressor.isPrepared() || !filters.isPrepared() || !supportsStripStyle(int(s.style))) return false;
    const auto dynamics = keyedSettings(s);
    if (compressor.canRetargetRouting(dynamics) != adi::mix::compressor::Status::Ok ||
        !std::isfinite(s.keyGainDb) || std::abs(s.keyGainDb) > 36.f) return false;
    if (s.colour < ColourMode::Off || s.colour > ColourMode::Bright ||
        !std::isfinite(s.colourDriveDb) || std::abs(s.colourDriveDb) > 24.f) return false;
    if (filters.retargetFixed(s.keyFilters) != adi::mix::key_eq::Status::Ok) return false;
    if (processingFactor > 1 && s.colour != ColourMode::Off && s.colourBefore) {
        if (colourKeyFilters.retargetFixed(s.keyFilters) != adi::mix::key_eq::Status::Ok) return false;
        if (!ready || !saved.colourBefore || saved.colour == ColourMode::Off) colourKeyFilters.reset();
    }
    if (compressor.retargetRouting(dynamics) != adi::mix::compressor::Status::Ok) return false;
    if (ready && s.style != saved.style) {
        (void)compressor.reset(dynamics);
        if (s.style == StripStyle::ThreeBand) threeBand.reset();
        for (auto &lane : legacy) lane.reset();
        smooth.reset();
        for (auto &lane : optical) lane.reset();
        for (auto &lane : modulated) lane.reset();
        for (auto &lane : upward) lane.reset();
    } else if (ready && s.style != StripStyle::Valve && saved.dynamics.stereoLink >= 1.f
               && dynamics.stereoLink < 1.f && !compressor.hasIndependentDetectorHistory()) {
        legacy[1] = legacy[0];
        upward[1] = upward[0];
        legacy[1].attachMasteringHistory(*masteringPeaks, 1);
        if (s.style == StripStyle::Mastering) masteringPeaks->unlink();
    }
    if (preparedSeed != s.modulationSeed) {
        preparedSeed = s.modulationSeed;
        for (std::size_t lane = 0; lane < modulated.size(); ++lane)
            modulated[lane].reseed(preparedSeed, static_cast<unsigned>(lane));
    }
    if (s.style == StripStyle::Mastering && (!ready || saved.style != s.style))
        masteringPeaks->activate(this, ++masteringEpoch, masteringWindow);
    if (!processed || !ready || saved.maximumLookaheadMs != s.maximumLookaheadMs || saved.lookaheadMs != s.lookaheadMs)
        configuredLookahead = s.auditionKey && !s.auditionDelta ? 0.f : s.lookaheadMs;
    if (s.style == StripStyle::ThreeBand) {
        const auto look = std::min(configuredLookahead, static_cast<float>(s.maximumLookaheadMs));
        if (!threeBand.configure(dynamics.thresholdDb, dynamics.ratio, dynamics.rangeDb, dynamics.attack,
                dynamics.release, dynamics.autoGain, dynamics.autoRelease, dynamics.kneeDb, dynamics.reductionMix) ||
            !threeBand.setStereoLink(dynamics.stereoLink, dynamics.linkMode) ||
            !threeBand.setHold(dynamics.holdMs, &threeBandHistory->hold) ||
            !threeBand.setLookahead(look, &threeBandHistory->anticipation)) return false;
        plainThreeBandKey = !s.autoThreshold && !look && s.keyGainDb == 0.f &&
            std::none_of(s.keyFilters.bands.begin(), s.keyFilters.bands.end(), [](const auto& band) { return band.enabled; });
    } else if (s.style == StripStyle::Versatile) {
        for (auto &lane : modulated) {
            lane.setAutoRelease(dynamics.autoRelease);
            if (!lane.configure(dynamics.thresholdDb, dynamics.ratio, dynamics.rangeDb, dynamics.attack,
                                dynamics.release, dynamics.kneeDb)) return false;
            lane.setMix(dynamics.reductionMix);
        }
    } else if (s.style == StripStyle::Smooth) {
        if (!smooth.configure(dynamics.thresholdDb, dynamics.ratio, dynamics.rangeDb, dynamics.attack,
                              dynamics.release, dynamics.kneeDb, dynamics.reductionMix, dynamics.autoRelease)) return false;
    } else if (s.style == StripStyle::Optical) {
        for (auto &lane : optical) {
            if (!lane.configure(dynamics.thresholdDb, dynamics.ratio, dynamics.rangeDb, dynamics.attack,
                                dynamics.release, dynamics.kneeDb)) return false;
            lane.setMix(dynamics.reductionMix);
        }
    } else if (s.style == StripStyle::Upward) {
        for (auto &lane : upward)
            if (!lane.configure(dynamics.thresholdDb, dynamics.ratio, dynamics.rangeDb, dynamics.attack,
                                dynamics.release, dynamics.kneeDb, dynamics.reductionMix, dynamics.autoRelease)) return false;
    } else if (s.style != StripStyle::Clean) {
        const auto style = static_cast<LegacyEnvelope::Style>(s.style);
        // Both channels share the timing controls, even with independent gain reduction.
        const bool timingAtRest = s.style == StripStyle::Vocal &&
            legacy[0].vocalDetectorAtRest() && legacy[1].vocalDetectorAtRest();
        for (auto &lane : legacy) {
            lane.setAdaptiveRelease(dynamics.autoRelease);
            if (!lane.configure(style, dynamics.thresholdDb, dynamics.ratio, dynamics.rangeDb,
                                dynamics.attack, dynamics.release, timingAtRest)) return false;
            lane.setTransfer(dynamics.kneeDb, dynamics.reductionMix, &compressor,
                [](const void *state, double db, float width) noexcept {
                    return static_cast<const adi::mix::compressor::Core *>(state)->kneeExcessDb(db, width);
                });
        }
    }
    if (!ahead->configure(s.maximumLookaheadMs, configuredLookahead, !processed)) return false;
    monitorLink.set(dynamics.stereoLink, 2.f, static_cast<float>(processingRate), !processed);
    const bool snapSource = !processed || s.style != saved.style;
    const bool colourBefore = s.colourBefore && s.colour != ColourMode::Off;
    const float hostRate = static_cast<float>(processingRate / processingFactor);
    const float fadeRate = colourBefore ? static_cast<float>(processingRate) : hostRate;
    sourceBlend.setFixed20ms(s.external ? 1.f : 0.f, fadeRate, snapSource);
    internalSourceBlend.setFixed20ms(s.external ? 0.f : 1.f, fadeRate, snapSource);
    if (!ready || s.autoThreshold != saved.autoThreshold) {
        keyNormaliser.reset();
        colourKeyNormaliser.reset();
    }
    characterRack.configure(s.colour, s.modulationSeed, s.colourDriveDb,
                            !ready || s.colourBefore != saved.colourBefore, !processed);
    saved = s;
    preparedDynamics = dynamics;
    if (s.style == StripStyle::Upward) {
        deltaDynamics = dynamics;
        deltaDynamics.detectorMakeup = 1.f;
        deltaDynamics.detectorMakeupSource = adi::mix::compressor::DetectorMakeupSource::Delta;
    }
    keyGain = std::pow(10.f, s.keyGainDb * .05f);
    constexpr float keyAmplitudeSpan = 31.6227766f - .0316227766f;
    baseKeyRamp.set(keyGain, keyAmplitudeSpan, hostRate, !processed);
    colourKeyRamp.set(keyGain, keyAmplitudeSpan, static_cast<float>(processingRate), !processed);
    const float amount = dynamics.reductionMix;
    inputGain = gains(s.inputLevel, s.inputBalance, amount, false);
    for (std::size_t lane = 0; lane < inputRamps.size(); ++lane)
        inputRamps[lane].set(inputGain[lane], 100000.f, hostRate, !processed);
    wetGain = s.auditionDelta ? Pair{1.f, 1.f} : gains(s.wetLevel, s.wetBalance, amount, false);
    dryGain = gains(s.dryLevel, s.dryBalance, amount, true);
    for (std::size_t lane = 0; lane < dryMixRamp.size(); ++lane)
        dryMixRamp[lane].set(dryGain[lane], 100000.f,
                                s.style == StripStyle::ThreeBand && !hostBandMix ? static_cast<float>(processingRate) : hostRate, !processed);
    outputGain = gains(s.outputLevel, s.outputBalance, amount, false);
    for (std::size_t lane = 0; lane < wetRamps.size(); ++lane) {
        if (resumeWet) {
            const float initial = s.wetLevel == 1.f ? wetGain[lane] : mixGain(s.wetLevel, amount);
            wetRamps[lane].set(initial, 100000.f, static_cast<float>(processingRate), true);
        }
        wetRamps[lane].set(wetGain[lane], 100000.f, static_cast<float>(processingRate), !processed);
        outputRamps[lane].set(outputGain[lane], 100000.f, hostRate, !processed);
    }
    ready = true;
    return true;
}
void CleanStrip::conditionKeyLevel(float *left, float *right, int count, AutoThreshold& normaliser, EnvelopeRamp& level) noexcept {
    if (saved.autoThreshold) {
        if (saved.style == StripStyle::Valve)
            normaliser.normaliseValve(left, right, count);
        else
            for (int i = 0; i < count; ++i) normaliser.normalise(left[i], right[i]);
    }
    const int moving = std::min(count, level.remaining());
    for (int i = 0; i < moving; ++i) {
        const auto value = level.next();
        left[i] *= value;
        right[i] *= value;
    }
    if (keyGain != 1.f)
        for (int i = moving; i < count; ++i) {
            left[i] *= keyGain;
            right[i] *= keyGain;
        }
}
void CleanStrip::blendDetectorSources(const float *mainL, const float *mainR, const float *keyL, const float *keyR,
                                       float *outL, float *outR, int count, bool inputGainApplied, int anchorFrames) noexcept {
    const auto gain = inputGainApplied ? Pair{1.f, 1.f} : inputGain;
    const bool independentGains = saved.style == StripStyle::Valve;
    const int tileMask = anchorFrames - 1;
    for (int i = 0; i < count; ++i) {
        if (independentGains && (i & tileMask) == 0) {
            sourceBlend.anchor();
            internalSourceBlend.anchor();
        }
        const float externalMix = independentGains ? sourceBlend.next() : sourceBlend.EnvelopeRamp::next();
        const float internalMix = independentGains ? internalSourceBlend.next() : 1.f - externalMix;
        const float externalL = keyL ? adi::mix::filters::finiteInput(keyL[i]) : 0.f;
        const float externalR = keyR ? adi::mix::filters::finiteInput(keyR[i]) : externalL;
        outL[i] = (adi::mix::filters::finiteInput(mainL[i]) * gain[0]) * internalMix + externalL * externalMix;
        outR[i] = (adi::mix::filters::finiteInput(mainR[i]) * gain[1]) * internalMix + externalR * externalMix;
    }
}
void CleanStrip::applyHostInput(float* left, float* right, int count) noexcept {
    const int moving = std::min(count, std::max(inputRamps[0].remaining(), inputRamps[1].remaining()));
    for (int i = 0; i < moving; ++i) {
        left[i] = adi::mix::filters::finiteInput(left[i]) * inputRamps[0].next();
        right[i] = adi::mix::filters::finiteInput(right[i]) * inputRamps[1].next();
    }
    if (inputGain[0] != 1.f || inputGain[1] != 1.f)
        for (int i = moving; i < count; ++i) {
            left[i] = adi::mix::filters::finiteInput(left[i]) * inputGain[0];
            right[i] = adi::mix::filters::finiteInput(right[i]) * inputGain[1];
        }
}
bool CleanStrip::renderBaseKey(const float *mainL, const float *mainR, const float *keyL, const float *keyR,
                              float *outL, float *outR, int count, bool inputGainApplied) noexcept {
    if (!ready || count < 0 || count > capacity || !mainL || !mainR || !outL || !outR) return false;
    if (sourceBlend.remaining()) {
        blendDetectorSources(mainL, mainR, keyL, keyR, outL, outR, count, inputGainApplied, 256 / processingFactor);
    } else if (saved.external) {
        for (int i = 0; i < count; ++i) {
            outL[i] = keyL ? adi::mix::filters::finiteInput(keyL[i]) : 0.f;
            outR[i] = keyR ? adi::mix::filters::finiteInput(keyR[i]) : outL[i];
        }
    } else {
        const auto g = inputGainApplied ? Pair{1.f, 1.f} : inputGain;
        for (int i = 0; i < count; ++i) {
            outL[i] = adi::mix::filters::finiteInput(mainL[i]) * g[0];
            outR[i] = adi::mix::filters::finiteInput(mainR[i]) * g[1];
        }
    }
    conditionKeyLevel(outL, outR, count, keyNormaliser, baseKeyRamp);
    return filters.process(outL, outR, count) == adi::mix::key_eq::Status::Ok;
}
bool CleanStrip::processDynamics(float* left, float* right, const float* kl, const float* kr, int count,
                                bool sharedKey, const ThreeBandStyle::StereoTap* beforeMakeup,
                                const ThreeBandStyle::StereoTap* phaseMatchedDry, EnvelopeRamp* outputGainAtStart) noexcept {
    const bool deltaOnly = saved.auditionDelta && !beforeMakeup;
    if (saved.style == StripStyle::ThreeBand) {
        const auto size = static_cast<std::size_t>(count);
        const std::span<float> l(left, size), r(right, size);
        if (sharedKey && plainThreeBandKey && !saved.external)
            return threeBand.processStereo(l, r, deltaOnly, beforeMakeup, phaseMatchedDry, outputGainAtStart);
        using Source = adi::mix::compressor::KeySource;
        return threeBand.processStereo(l, r, {kl, size}, {kr, size},
                                      saved.external ? Source::External : Source::Internal, deltaOnly, beforeMakeup,
                                      phaseMatchedDry, outputGainAtStart);
    }
    float *main[]{left, right};
    const float *key[]{kl, kr};
    const auto block = compressor.beginBlock(count);
    const auto &dynamics = deltaOnly && saved.style == StripStyle::Upward ? deltaDynamics : preparedDynamics;
    using Core = adi::mix::compressor::Core;
    Core::Detector detector{};
    if (saved.style == StripStyle::Versatile) {
        detector.state = modulated.data();
        detector.gain = [](void *state, float signedKey, std::size_t lane) noexcept {
            return static_cast<ModulatedEnvelope *>(state)[lane].rawGain(signedKey);
        };
        detector.reduction = [](void *state, float signedKey, std::size_t lane) noexcept -> double {
            return static_cast<ModulatedEnvelope *>(state)[lane].reductionDb(signedKey);
        };
        detector.linkAfterDetection = true;
        detector.linkDomain = Core::Detector::LinkDomain::RawGain;
        detector.stereoGain = [](void *state, float leftKey, float rightKey) noexcept {
            auto *lanes = static_cast<ModulatedEnvelope *>(state);
            return ModulatedEnvelope::rawStereoGains(lanes[0], lanes[1], leftKey, rightKey);
        };
        if (modulated[0].isMixMoving() || modulated[1].isMixMoving()) {
            detector.nextMix = [](void *state, std::size_t lane) noexcept {
                return static_cast<ModulatedEnvelope *>(state)[lane].nextMix();
            };
        }
    } else if (saved.style == StripStyle::Smooth) {
        detector.linkAfterDetection = true;
        if (auto *independent = smooth.independentLanes()) {
            detector.state = independent;
            detector.stereoGain = [](void *state, float leftKey, float rightKey) noexcept {
                auto *lanes = static_cast<SmoothEnvelope *>(state);
                return SmoothEnvelope::stereoGain(lanes[0], lanes[1], leftKey, rightKey);
            };
            detector.stereoReduction = [](void *state, float leftKey, float rightKey) noexcept {
                auto *lanes = static_cast<SmoothEnvelope *>(state);
                return SmoothEnvelope::stereoReduction(lanes[0], lanes[1], leftKey, rightKey);
            };
            detector.gain = [](void *state, float signedKey, std::size_t lane) noexcept {
                return static_cast<SmoothEnvelope *>(state)[lane].process(signedKey);
            };
            detector.reduction = [](void *state, float signedKey, std::size_t lane) noexcept -> double {
                return static_cast<SmoothEnvelope *>(state)[lane].reductionDb(signedKey);
            };
            detector.nextMix = [](void *state, std::size_t lane) noexcept {
                return static_cast<SmoothEnvelope *>(state)[lane].nextMix();
            };
        } else {
            detector.state = &smooth;
            detector.stereoGain = [](void *state, float leftKey, float rightKey) noexcept {
                return static_cast<SmoothDetectorPair *>(state)->gain(leftKey, rightKey);
            };
            detector.stereoReduction = [](void *state, float leftKey, float rightKey) noexcept {
                return static_cast<SmoothDetectorPair *>(state)->reduction(leftKey, rightKey);
            };
            detector.gain = [](void *state, float signedKey, std::size_t lane) noexcept {
                return static_cast<SmoothDetectorPair *>(state)->independent(lane).process(signedKey);
            };
            detector.reduction = [](void *state, float signedKey, std::size_t lane) noexcept -> double {
                return static_cast<SmoothDetectorPair *>(state)->independent(lane).reductionDb(signedKey);
            };
            detector.nextMix = [](void *state, std::size_t lane) noexcept {
                return static_cast<SmoothDetectorPair *>(state)->nextMix(lane);
            };
        }
    } else if (saved.style == StripStyle::Optical) {
        detector.state = optical.data();
        detector.filterKey = [](void *state, float signedKey, std::size_t lane) noexcept {
            return static_cast<OpticalFeedback *>(state)[lane].filterKey(signedKey);
        };
        detector.gain = [](void *state, float magnitude, std::size_t lane) noexcept {
            return static_cast<OpticalFeedback *>(state)[lane].gainFromLinked(magnitude);
        };
        detector.reduction = [](void *state, float magnitude, std::size_t lane) noexcept -> double {
            return static_cast<OpticalFeedback *>(state)[lane].reductionFromLinked(magnitude);
        };
        detector.nextMix = [](void *state, std::size_t lane) noexcept {
            return static_cast<OpticalFeedback *>(state)[lane].nextMix();
        };
    } else if (saved.style == StripStyle::Upward) {
        detector = {upward.data(), [](void *state, float magnitude, std::size_t lane) noexcept {
            return static_cast<UpwardEnvelope *>(state)[lane].process(magnitude);
        }, [](void *state, float magnitude, std::size_t lane) noexcept -> double {
            return static_cast<UpwardEnvelope *>(state)[lane].reductionDb(magnitude);
        }, [](void *state, std::size_t lane) noexcept {
            return static_cast<UpwardEnvelope *>(state)[lane].nextMix();
        }};
        detector.stereoGain = [](void *state, float left, float right) noexcept {
            auto* lanes = static_cast<UpwardEnvelope*>(state);
            return UpwardEnvelope::stereoGain(lanes[0], lanes[1], left, right);
        };
    } else if (saved.style != StripStyle::Clean) {
        detector = {legacy.data(), [](void *state, float amplitude, std::size_t lane) noexcept {
            return static_cast<LegacyEnvelope *>(state)[lane].process(amplitude);
        }, [](void *state, float amplitude, std::size_t lane) noexcept {
            return static_cast<LegacyEnvelope *>(state)[lane].processReduction(amplitude);
        }};
        detector.linkAfterDetection = saved.style == StripStyle::Valve;
        detector.useSharedMix = !detector.linkAfterDetection;
        if (saved.style == StripStyle::Mastering) {
            detector.stereoGain = [](void *state, float left, float right) noexcept {
                auto* lanes = static_cast<LegacyEnvelope*>(state);
                return LegacyEnvelope::masteringStereoGain(lanes[0], lanes[1], left, right);
            };
        } else if (saved.style == StripStyle::Vocal) {
            for (auto& lane : legacy) lane.beginVocalSpan();
            detector.stereoGain = dynamics.autoRelease ? legacyPair<LegacyEnvelope::vocalStereoGain>
                                                       : legacyPair<LegacyEnvelope::manualVocalStereoGain>;
            detector.stereoReduction = dynamics.autoRelease ? legacyPair<LegacyEnvelope::vocalStereoReduction>
                                                            : legacyPair<LegacyEnvelope::manualVocalStereoReduction>;
        }
        if (saved.style == StripStyle::Valve) detector.linkDomain = Core::Detector::LinkDomain::ReductionDb;
        if (saved.style == StripStyle::Bus && dynamics.autoRelease) {
            for (auto &lane : legacy) lane.beginBusSpan();
        }
        if (detector.linkAfterDetection) {
            for (auto &lane : legacy) lane.beginValveSpan();
            detector.nextMix = [](void *state, std::size_t lane) noexcept {
                return static_cast<LegacyEnvelope *>(state)[lane].nextValveMix();
            };
        }
    }
    if (ahead->shaping()) ahead->beginGainSpan();
    Core::GainShaper shaper{};
    if (ahead->shaping()) {
        shaper.state = ahead;
        shaper.gain = [](void *state, float gain, std::size_t lane) noexcept {
            return static_cast<Lookahead *>(state)->smoothGain(gain, lane);
        };
    }
    if (beforeMakeup)
        return compressor.processWithMakeupTap(block, count, main, key, dynamics, detector, shaper, *beforeMakeup)
               == adi::mix::compressor::Status::Ok;
    const auto status = shaper.gain
        ? compressor.processWithShaper(block, count, main, key, dynamics, detector, shaper)
        : detector.gain ? compressor.processWithDetector(block, count, main, key, dynamics, detector)
                        : compressor.process(block, 0, count, main, key, 2, dynamics);
    return status == adi::mix::compressor::Status::Ok;
}
void CleanStrip::mixOutput(float* left, float* right, const float* dryLeft, const float* dryRight, int count) noexcept {
    const auto sum = [&](int i, Pair dryLevel, Pair level) {
        const auto dry = midSide(adi::mix::filters::finiteInput(dryLeft[i]), adi::mix::filters::finiteInput(dryRight[i]), dryLevel);
        left[i] = (left[i] + dry[0]) * level[0];
        right[i] = (right[i] + dry[1]) * level[1];
    };
    const int outputMoving = std::max(outputRamps[0].remaining(), outputRamps[1].remaining());
    if (dryLeft) {
        const auto moving = std::min(count, std::max({dryMixRamp[0].remaining(), dryMixRamp[1].remaining(), outputMoving}));
        for (int i = 0; i < moving; ++i)
            sum(i, {dryMixRamp[0].next(), dryMixRamp[1].next()}, {outputRamps[0].next(), outputRamps[1].next()});
        for (int i = moving; i < count; ++i) sum(i, dryGain, outputGain);
    } else {
        const int moving = std::min(count, outputMoving);
        for (int i = 0; i < moving; ++i) {
            left[i] = (left[i] + 0.f) * outputRamps[0].next();
            right[i] = (right[i] + 0.f) * outputRamps[1].next();
        }
        for (int i = moving; i < count; ++i) {
            left[i] = (left[i] + 0.f) * outputGain[0];
            right[i] = (right[i] + 0.f) * outputGain[1];
        }
    }
}
bool CleanStrip::process(float *left, float *right, const float *keyLeft, const float *keyRight,
                         int count, float *meterKey, float *meterGain, bool suppliedDetector, bool mixAtHost,
                         bool timedInput, const KeyOutput* keyOutput, const DifferenceOutput* difference,
                         const ThreeBandStyle::StereoTap* crossoverOutput) noexcept {
    if (!ready || count < 0 || count > capacity || !left || !right || left == right) return false;
    if (!count) return true;
    auto *kl = scratch[0].data(), *kr = scratch[1].data();
    auto *dryL = scratch[2].data(), *dryR = scratch[3].data();
    const bool mixDry = !usesBandDry() && !mixAtHost && hasParallelDry();
    const bool needDifference = difference != nullptr || saved.auditionDelta;
    const bool needDry = meterGain || needDifference || (mixDry && !saved.auditionKey);
    const bool useKey = suppliedDetector || saved.external;
    const bool blending = !suppliedDetector && sourceBlend.remaining() > 0;
    const bool colourBefore = saved.colour != ColourMode::Off && saved.colourBefore;
    if (blending && !colourBefore) blendDetectorSources(left, right, keyLeft, keyRight, kl, kr, count, false, 256 / processingFactor);
    for (int i=0; i<count; ++i) {
        const float l = adi::mix::filters::finiteInput(left[i]);
        const float r = adi::mix::filters::finiteInput(right[i]);
        const float externalL = useKey && keyLeft ? adi::mix::filters::finiteInput(keyLeft[i]) : 0.f;
        const float externalR = useKey && keyRight ? adi::mix::filters::finiteInput(keyRight[i]) : externalL;
        left[i] = timedInput ? l : l * inputGain[0];
        right[i] = timedInput ? r : r * inputGain[1];
        if (!blending) {
            kl[i] = useKey ? externalL : left[i];
            kr[i] = useKey ? externalR : right[i];
        }
    }
    if (colourBefore) {
        if (!timedInput && !ahead->latency()) ahead->rememberCleanInput(left, right, count);
        if (needDry || (!timedInput && ahead->latency())) {
            std::copy_n(left, count, dryL);
            std::copy_n(right, count, dryR);
        }
        const bool keyOnly = !needDifference && (keyOutput ? !keyOutput->programme : saved.auditionKey);
        if (keyOnly && saved.external && !blending)
            characterRack.park(count);
        else
            characterRack.process(left, right, count);
        if (blending) blendDetectorSources(left, right, keyLeft, keyRight, kl, kr, count, true, 256);
        else if (!useKey || (suppliedDetector && keyLeft == left && keyRight == right)) {
            std::copy_n(left, count, kl);
            std::copy_n(right, count, kr);
        }
    }
    if (!suppliedDetector) conditionKeyLevel(kl, kr, count, processingFactor > 1 ? colourKeyNormaliser : keyNormaliser,
                                      processingFactor > 1 ? colourKeyRamp : baseKeyRamp);
    if (!timedInput && ahead->latency()) {
        const bool useDry = needDry || colourBefore;
        ahead->delayBlock(left, right, kl, kr, count, useDry ? dryL : nullptr, useDry ? dryR : nullptr, colourBefore);
    } else {
        if (!timedInput) ahead->rememberUndelayed(left, right, kl, kr, count, colourBefore);
        if (needDry && !colourBefore) {
            std::copy_n(left, count, dryL);
            std::copy_n(right, count, dryR);
        }
    }
    if (!suppliedDetector && (processingFactor > 1 ? colourKeyFilters : filters).process(kl, kr, count)
            != adi::mix::key_eq::Status::Ok) return false;
    const bool emitProgramme = difference ? difference->mixedWithProgramme :
        !saved.auditionDelta && (keyOutput ? keyOutput->programme : !saved.auditionKey);
    if (!emitProgramme)
        for (auto& ramp : wetRamps) ramp.elapsed += std::min(count, ramp.remaining());
    if (needDifference && colourBefore) {
        // The meter uses the clean input. Delta compares the signal on either side of the compressor.
        // Store the meter denominator and its channel before reusing the dry planes for that comparison.
        if (meterGain)
            for (int i = 0; i < count; ++i) {
                const float l = std::abs(dryL[i]), r = std::abs(dryR[i]);
                meterGain[i] = r > l ? -r : l;
            }
        std::copy_n(left, count, dryL);
        std::copy_n(right, count, dryR);
    }
    const bool splitMakeup = difference && emitProgramme &&
        (saved.style == StripStyle::Upward || saved.style == StripStyle::ThreeBand);
    const bool colourBeforeMakeup = saved.style == StripStyle::ThreeBand && saved.colour != ColourMode::Off &&
        !colourBefore && !needDifference && !keyOutput && emitProgramme && processingFactor == 1 &&
        plainThreeBandKey && threeBand.hasCommonOutputGain();
    // Each crossover tile consumes its detector input before publishing the raw band sum.
    const ThreeBandStyle::StereoTap beforeMakeup{splitMakeup ? difference->left : kl,
                                                splitMakeup ? difference->right : kr};
    EnvelopeRamp outputGainAtStart;
    if (meterKey)
        for (int i=0; i<count; ++i) meterKey[i] = std::max(std::abs(kl[i]), std::abs(kr[i]));
    const bool mixBandDry = !crossoverOutput && emitProgramme && usesBandDry() && hasParallelDry(true);
    const ThreeBandStyle::StereoTap phaseMatchedDry{scratch[4].data(), scratch[5].data()};
    const bool sharedDetector = !blending && (!suppliedDetector || keyLeft == left);
    int prefix = 0;
    if (saved.style == StripStyle::Vocal && count > 256) {
        // The last 256-frame tile determines whether the next time edit ramps.
        // Process the earlier tiles together; their detector history carries into the last.
        prefix = (count - 1) / 256 * 256;
        if (!processDynamics(left, right, kl, kr, prefix, sharedDetector, nullptr, nullptr)) return false;
    }
    if (!processDynamics(left + prefix, right + prefix, kl + prefix, kr + prefix,
                         count - prefix, sharedDetector, splitMakeup || colourBeforeMakeup ? &beforeMakeup : nullptr,
                         crossoverOutput ? crossoverOutput : mixBandDry ? &phaseMatchedDry : nullptr,
                         colourBeforeMakeup ? &outputGainAtStart : nullptr)) return false;
    const auto& dynamics = preparedDynamics;
    if (meterGain)
        for (int i=0; i<count; ++i) {
            const bool packed = needDifference && colourBefore;
            const bool useRight = packed ? meterGain[i] < 0.f : std::abs(dryR[i]) > std::abs(dryL[i]);
            const float dry = packed ? meterGain[i] : (useRight ? dryR[i] : dryL[i]);
            meterGain[i] = std::abs(dry) > 1e-9f ? std::abs((useRight ? right[i] : left[i]) / dry) : 1.f;
        }
    if (needDifference) {
        float* destinationL = difference ? difference->left : left;
        float* destinationR = difference ? difference->right : right;
        const float* compressedL = splitMakeup ? destinationL : left;
        const float* compressedR = splitMakeup ? destinationR : right;
        for (int i = 0; i < count; ++i) {
            destinationL[i] = dryL[i] - compressedL[i];
            destinationR[i] = dryR[i] - compressedR[i];
        }
        if (!emitProgramme && !keyOutput) {
            processed = true;
            monitorLink.elapsed += std::min(count, monitorLink.remaining());
            return true;
        }
    }
    if (saved.colour != ColourMode::Off && !saved.colourBefore) {
        if (colourBeforeMakeup) {
            characterRack.process(kl, kr, count);
            const int moving = std::min(count, outputGainAtStart.remaining());
            for (int i = 0; i < moving; ++i) {
                const float gain = outputGainAtStart.next();
                left[i] = kl[i] * gain;
                right[i] = kr[i] * gain;
            }
            for (int i = moving; i < count; ++i) {
                left[i] = kl[i] * outputGainAtStart.target;
                right[i] = kr[i] * outputGainAtStart.target;
            }
        } else if (emitProgramme) characterRack.process(left, right, count);
        else characterRack.park(count);
    }
    processed = true;
    if (keyOutput || (saved.auditionKey && !difference)) {
        float* monitorL = keyOutput ? keyOutput->left : left;
        float* monitorR = keyOutput ? keyOutput->right : right;
        const bool sideKey = dynamics.linkMode == adi::mix::compressor::LinkMode::Side ||
                             dynamics.linkMode == adi::mix::compressor::LinkMode::SideToMid;
        const auto weights = [sideKey](float link) -> Pair {
            const float direct = 1.f - .5f * std::min(link, 1.f);
            return {direct, 1.f - direct - (sideKey ? std::max(0.f, link - 1.f) : 0.f)};
        };
        const auto listen = [&](int i, Pair w) {
            monitorL[i] = kl[i] * w[0] + kr[i] * w[1];
            monitorR[i] = kr[i] * w[0] + kl[i] * w[1];
        };
        const int moving = std::min(count, monitorLink.remaining());
        for (int i = 0; i < moving; ++i) listen(i, weights(monitorLink.next()));
        const Pair fixed = weights(monitorLink.target);
        for (int i = moving; i < count; ++i) listen(i, fixed);
        if (!keyOutput && (processingFactor == 1 || keyMonitor == &localMonitor))
            for (int i = 0; i < count; ++i) keyMonitor->apply(monitorL[i], monitorR[i]);
        if (!emitProgramme) return true;
    } else {
        monitorLink.elapsed += std::min(count, monitorLink.remaining());
    }
    const int movingWet = std::min(count, std::max(wetRamps[0].remaining(), wetRamps[1].remaining()));
    for (int i = 0; i < movingWet; ++i) {
        const auto wet = midSide(left[i], right[i], {wetRamps[0].next(), wetRamps[1].next()});
        left[i] = wet[0]; right[i] = wet[1];
    }
    if (wetGain[0] != 1.f || wetGain[1] != 1.f)
        for (int i = movingWet; i < count; ++i) {
            const auto wet = midSide(left[i], right[i], wetGain);
            left[i] = wet[0]; right[i] = wet[1];
        }
    if (mixBandDry) {
        const auto addDry = [&](int i, Pair gain) noexcept {
            const auto dry = midSide(phaseMatchedDry[0][i], phaseMatchedDry[1][i], gain);
            left[i] += dry[0];
            right[i] += dry[1];
        };
        const int moving = std::min(count, std::max(dryMixRamp[0].remaining(), dryMixRamp[1].remaining()));
        for (int i = 0; i < moving; ++i) addDry(i, {dryMixRamp[0].next(), dryMixRamp[1].next()});
        for (int i = moving; i < count; ++i) addDry(i, dryGain);
    }
    if (!mixAtHost) mixOutput(left, right, mixDry ? dryL : nullptr, mixDry ? dryR : nullptr, count);
    return true;
}
}
