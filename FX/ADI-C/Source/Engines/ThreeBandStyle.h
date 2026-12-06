// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "../adi/mix/filters/MatchedSection.hpp"
#include "../adi/mix/compressor/Settings.hpp"
#include "../adi/mix/compressor/HoldStorage.hpp"
#include "LookaheadHistory.h"
#include "EnvelopeRamp.h"
#include <array>
#include <span>

namespace adic {

// Three-band upward/downward compressor with adjustable stereo detection.
// The split, alignment and summing happen on signed programme samples.
class ThreeBandStyle {
public:
    bool prepare(double sampleRate, int rateMultiplier = 1) noexcept;
    void reset() noexcept;
    bool configure(float thresholdDb, float ratio, float rangeDb,
                   float attackNormalized, float releaseNormalized, bool automaticGain = false,
                   bool automaticRelease = false, float kneeDb = 0.f, float mix = 1.f) noexcept;
    bool setStereoLink(float amount, adi::mix::compressor::LinkMode mode) noexcept;
    class HoldWorkspace {
    public:
        bool prepare(double maximumRate, float maximumMs) noexcept;
        // A full-band style and the three-band style never process together.
        adi::mix::compressor::HoldStorage& fullBandStorage() noexcept { return storage.front(); }
    private:
        friend class ThreeBandStyle;
        std::array<adi::mix::compressor::HoldStorage, 3> storage;
    };
    // Prepare two lanes per band off the audio thread. Inactive quality banks
    // can share the workspace with the one bank currently processing. An
    // attached workspace also retains the raw key while the window is closed.
    bool setHold(float milliseconds, HoldWorkspace* workspace) noexcept;
    class AnticipationWorkspace {
    public:
        bool prepare(double maximumRate, float maximumMs) noexcept;
    private:
        friend class ThreeBandStyle;
        std::array<adi::mix::compressor::HoldStorage, 3> peaks;
        std::array<std::array<std::array<LookaheadMean, 2>, 2>, 3> averages;
    };
    // The caller aligns the programme and detector inputs to the reported latency.
    bool setLookahead(float milliseconds, AnticipationWorkspace* workspace) noexcept;
    using StereoTap = std::array<float*, 2>;
    bool hasCommonOutputGain() const noexcept { return link <= 1.f && channelLink.current() <= 1.f; }
    bool processStereo(std::span<float> left, std::span<float> right, bool auditionDelta = false,
                       const StereoTap* beforeMakeup = nullptr, const StereoTap* phaseMatchedDry = nullptr,
                       EnvelopeRamp* outputGainAtStart = nullptr) noexcept;
    bool processStereo(std::span<float> left, std::span<float> right,
                       std::span<const float> keyLeft, std::span<const float> keyRight,
                       adi::mix::compressor::KeySource source = adi::mix::compressor::KeySource::External,
                       bool auditionDelta = false, const StereoTap* beforeMakeup = nullptr,
                       const StereoTap* phaseMatchedDry = nullptr, EnvelopeRamp* outputGainAtStart = nullptr) noexcept;

private:
    enum class StereoPath { linked, independent, midSide, midSideBeforeMakeup, detectorOnly };
    static constexpr std::size_t chunkSize = 256;
    using Samples = std::array<float, chunkSize>;
    using StereoSample = std::array<float, 2>;
    struct StereoSection {
        adi::mix::filters::Coefficients coefficients;
        std::array<double, 2> x1{}, x2{}, y1{}, y2{};
        StereoSample process(StereoSample input) noexcept;
    };
    struct Split {
        std::array<StereoSection, 9> sections;
        bool prepare(double sampleRate) noexcept;
        std::array<StereoSample, 3> sample(float left, float right) noexcept;
        void reset() noexcept;
    };
    struct Band {
        float attack{}, release{}, adaptiveSeconds{}, threshold{}, downwardSlope{};
        EnvelopeRamp thresholdControl, ratioControl, attackControl, releaseControl;
        std::array<double, 2> power{};
        struct HeldKey { double envelope{}; float decayFrames{-1.f}, coefficient{}; };
        std::array<HeldKey, 2> held;
    };
    struct GainFrame {
        float mixLog, output, complement, upwardThreshold, upwardSlope, kneeHalf, inverseWidth, downRange, upRange;
        std::array<float, 3> downwardThreshold, downwardSlope, attack, release;
    };
    enum class GainSource { programme, sidechain, delta };
    Split filters, detectorFilters;
    template<bool external>
    bool process(std::span<float> left, std::span<float> right,
                 std::span<const float> keyLeft, std::span<const float> keyRight,
                 float outputGain, GainSource source, const StereoTap* beforeMakeup,
                 const StereoTap* phaseMatchedDry, EnvelopeRamp* outputGainAtStart) noexcept;
    template<bool external, StereoPath path, bool movingLink = false>
    void render(std::span<float> left, std::span<float> right,
                std::span<const float> keyLeft, std::span<const float> keyRight, float outputGain, const StereoTap* beforeMakeup, const StereoTap* phaseMatchedDry,
                const float* linkValues = nullptr) noexcept;
    template<StereoPath path, bool adaptive, bool soft, bool movingLink>
    void shapeBand(std::size_t index, std::size_t lane, const Samples& key, std::size_t count, bool quiet,
                   float outputGain, float complementGain, const GainFrame* moving, const float* linkValues) noexcept;
    std::array<Band, 3> bands;
    HoldWorkspace* holdStorage{};
    bool keepClosedHistory{};
    std::uint64_t holdGeneration{};
    struct HoldFrame { std::uint32_t window, retained; float secondsPerLevel; };
    HoldFrame holdTarget{};
    AnchoredControlRamp holdControl, holdReleaseControl;
    std::uint32_t retainedWindow{};
    std::uint32_t holdCapacity() const noexcept;
    HoldFrame holdFrame(float milliseconds) const noexcept;
    float holdKey(std::size_t band, std::size_t lane, float power, HoldFrame frame) noexcept;
    AnticipationWorkspace* anticipation{};
    std::uint64_t anticipationGeneration{};
    std::uint32_t anticipationWindow{};
    std::array<std::array<Samples, 3>, 2> samples{};
    std::array<std::array<Samples, 3>, 2> keyPower{};
    double rate{};
    std::size_t crossoverTail{}, remainingCrossoverTail{};
    float kneeHalf{}, inverseKneeWidth{}, reductionToLog{};
    float upwardThreshold{}, upwardSlope{}, upwardRange{}, downwardRange{}, makeup{1};
    float externalRatio{}, externalMakeup{-1.f}, automaticMakeup{1.f};
    EnvelopeRamp mixControl{1.f, 1.f}, gainControl{1.f, 1.f}, upwardThresholdControl, upwardSlopeControl, kneeWidthControl, downRangeControl, upRangeControl;
    GainSource lastSource{GainSource::programme};
    bool processed{}, autoGainEnabled{}, snapGain{};
    float link{1.f};
    EnvelopeRamp channelLink{1.f, 1.f};
    bool detectSide{}, shapeSide{};
    std::size_t differentKeyFrames{};
    bool twoDetectorLanes{};
    bool ready{}, adaptiveRelease{}, separateKey{};
};

} // namespace adic
