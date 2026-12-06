#pragma once

#include "adi/mix/compressor/Core.hpp"
#include "adi/mix/key_eq/Core.hpp"
#include "Engines/LegacyEnvelope.h"
#include "Engines/SmoothEnvelope.h"
#include "Engines/ModulatedEnvelope.h"
#include "Engines/OpticalFeedback.h"
#include "Engines/Lookahead.h"
#include "Engines/KeyMonitor.h"
#include "Engines/AutoThreshold.h"
#include "Engines/UpwardEnvelope.h"
#include "Engines/EnvelopeRamp.h"
#include "Engines/ThreeBandStyle.h"
#include "Engines/CharacterRack.h"
#include <array>
#include <vector>

namespace adic {
enum class StripStyle { Clean = 0, Versatile = 1, Smooth = 2, Punch = 3, Upward = 4, ThreeBand = 5, Optical = 6, Valve = 7, Classic = 8, Opto = 9, Vocal = 10, Mastering = 11, Bus = 12, Pumping = 13 };
constexpr bool supportsStripStyle(int index) noexcept {
    return index >= int(StripStyle::Clean) && index <= int(StripStyle::Pumping);
}
struct CleanStripSettings {
    StripStyle style = StripStyle::Clean;
    std::uint32_t modulationSeed = 1;
    ColourMode colour = ColourMode::Off;
    bool colourBefore = false;
    float colourDriveDb = 0.f;
    adi::mix::compressor::Settings dynamics;
    adi::mix::key_eq::Settings keyFilters;
    float inputLevel = 1.f, inputBalance = 0.f;
    float wetLevel = 1.f, wetBalance = 0.f;
    float dryLevel = 0.f, dryBalance = 0.f;
    float outputLevel = 1.f, outputBalance = 0.f;
    float keyGainDb = 0.f, lookaheadMs = 0.f;
    int maximumLookaheadMs = 0;
    bool external = false, autoThreshold = false, auditionKey = false, auditionDelta = false;
    bool operator==(const CleanStripSettings &) const = default;
};

// Two distinct programme planes, with independently optional mono/stereo key.
// The owner prepares all buffers before rendering and splits larger callbacks.
class CleanStrip {
public:
    struct ThreeBandHistory {
        ThreeBandStyle::HoldWorkspace hold;
        ThreeBandStyle::AnticipationWorkspace anticipation;
        bool prepare(double rate) noexcept { return hold.prepare(rate, 500.f) && anticipation.prepare(rate, 20.f); }
    };
    bool prepare(double rate, int maximumFrames, const CleanStripSettings &, int rateMultiplier = 1,
                 adi::mix::compressor::HoldStorage *hold = nullptr, Lookahead *delay = nullptr,
                 adi::mix::compressor::HoldStorage *masteringHistory = nullptr, KeyMonitor *monitor = nullptr,
                 ThreeBandHistory* sharedThreeBand = nullptr,
                 adi::mix::compressor::HoldStorage* colourHistory = nullptr, bool mixBandDryAtHost = false);
    void activateDelay() noexcept {
        (void)ahead->activate(processingRate, processingFactor);
        (void)keyMonitor->activate(keyMonitor == &localMonitor ? processingRate : processingRate / processingFactor);
        ready = false;
    }
    void reset() noexcept;
    bool configure(const CleanStripSettings &, bool resumeWet = false) noexcept;
    int latency() const noexcept { return ahead->latency(); }
    int detectorLatency() const noexcept { return ahead->detectorDelay(); }
    void clearProgrammeTaps() noexcept { ahead->clearProgrammeTaps(); }
    int sourceTransitionFrames() const noexcept { return sourceBlend.remaining(); }
    struct KeyOutput {
        float *left{}, *right{};
        bool programme{};
    };
    struct DifferenceOutput {
        float *left, *right;
        bool mixedWithProgramme;
    };
    bool process(float *left, float *right, const float *keyLeft, const float *keyRight,
                 int count, float *meterKey = nullptr, float *meterGain = nullptr,
                 bool suppliedDetector = false, bool mixAtHost = false, bool timedInput = false,
                 const KeyOutput* keyOutput = nullptr, const DifferenceOutput* difference = nullptr,
                 const ThreeBandStyle::StereoTap* crossoverOutput = nullptr) noexcept;
    bool usesBandDry() const noexcept { return saved.style == StripStyle::ThreeBand; }
    bool hasParallelDry(bool includeProgramme = false) const noexcept {
        return (includeProgramme || (!saved.auditionKey && !saved.auditionDelta)) &&
            (dryGain[0] != 0.f || dryGain[1] != 0.f || dryMixRamp[0].remaining() || dryMixRamp[1].remaining());
    }
    bool hasHostOutputTrim(bool includeProgramme = false) const noexcept {
        return (includeProgramme || (!saved.auditionKey && !saved.auditionDelta)) &&
            (outputGain[0] != 1.f || outputGain[1] != 1.f || outputRamps[0].remaining() || outputRamps[1].remaining());
    }
    void advanceMonitoredMix(int count) noexcept {
        if (saved.auditionKey || saved.auditionDelta) {
            for (auto& ramp : outputRamps) ramp.elapsed += std::min(count, ramp.remaining());
            const int dryFrames = usesBandDry() && !hostBandMix ? count * processingFactor : count;
            for (auto& ramp : dryMixRamp) ramp.elapsed += std::min(dryFrames, ramp.remaining());
        }
    }
    void mixOutput(float* left, float* right, const float* dryLeft, const float* dryRight, int count) noexcept;
    void applyHostInput(float* left, float* right, int count) noexcept;
    int keyLevelTransitionFrames() const noexcept { return baseKeyRamp.remaining(); }
    // Builds the base-rate detector signal into separate, caller-owned planes.
    bool renderBaseKey(const float *mainL, const float *mainR, const float *keyL, const float *keyR,
                       float *outL, float *outR, int count, bool inputGainApplied = false) noexcept;
    double reduction(float inputDb, const adi::mix::compressor::Settings &controls) const noexcept {
        return compressor.staticReductionDb(inputDb, controls);
    }
private:
    using Pair = std::array<float, 2>;
    bool processDynamics(float* left, float* right, const float* kl, const float* kr, int count, bool sharedKey,
                         const ThreeBandStyle::StereoTap* beforeMakeup,
                         const ThreeBandStyle::StereoTap* phaseMatchedDry, EnvelopeRamp* outputGainAtStart = nullptr) noexcept;
    CharacterRack characterRack;
    ThreeBandStyle threeBand;
    std::unique_ptr<ThreeBandHistory> ownedThreeBandHistory;
    ThreeBandHistory* threeBandHistory{};
    bool plainThreeBandKey{}, hostBandMix{};
    adi::mix::compressor::Core compressor;
    std::array<LegacyEnvelope,2> legacy;
    SmoothDetectorPair smooth;
    std::array<ModulatedEnvelope,2> modulated;
    std::uint32_t preparedSeed = 1;
    std::array<OpticalFeedback,2> optical;
    std::array<UpwardEnvelope,2> upward;
    adi::mix::compressor::HoldStorage localMasteringHistory;
    adi::mix::compressor::HoldStorage *masteringPeaks = nullptr;
    std::uint64_t masteringEpoch = 0;
    std::uint32_t masteringWindow = 0;
    Lookahead localDelay;
    KeyMonitor localMonitor;
    KeyMonitor *keyMonitor = &localMonitor;
    Lookahead *ahead = &localDelay;
    double processingRate = 0.;
    float configuredLookahead = 0.f;
    int processingFactor = 1;
    adi::mix::key_eq::Core filters;
    adi::mix::key_eq::Core colourKeyFilters;
    std::array<std::vector<float>, 6> scratch;
    CleanStripSettings saved{};
    adi::mix::compressor::Settings preparedDynamics{}, deltaDynamics{};
    Pair inputGain{}, wetGain{}, dryGain{}, outputGain{};
    std::array<EnvelopeRamp, 2> dryMixRamp, inputRamps, wetRamps, outputRamps;
    EnvelopeRamp baseKeyRamp, colourKeyRamp;
    void conditionKeyLevel(float *left, float *right, int count, AutoThreshold& normaliser, EnvelopeRamp& level) noexcept;
    void blendDetectorSources(const float *mainL, const float *mainR, const float *keyL, const float *keyR,
                              float *outL, float *outR, int count, bool inputGainApplied, int anchorFrames) noexcept;
    float keyGain = 1.f;
    int capacity = 0;
    EnvelopeRamp monitorLink;
    AnchoredControlRamp sourceBlend, internalSourceBlend;
    AutoThreshold keyNormaliser, colourKeyNormaliser;
    bool ready = false, processed = false;
};
}
