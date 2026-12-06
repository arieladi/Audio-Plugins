// SPDX-License-Identifier: AGPL-3.0-or-later
#include "ThreeBandStyle.h"
#include "../adi/mix/filters/ProcessingRate.hpp"
#include "EnvelopeMath.h"
#include "../adi/mix/filters/FiniteInput.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <numbers>
#if defined(_M_X64) || defined(__SSE2__)
#include <emmintrin.h>
#endif

namespace adic {
namespace {
enum class Section { lowPass, highPass, allPass };
constexpr double dbToLogGain = .1151292546497023;
float positiveKnee(float delta, float halfWidth, float inverseWidth) noexcept {
    if (delta <= -halfWidth) return 0.f;
    if (delta >= halfWidth) return delta;
    const float t = (delta + halfWidth) * inverseWidth;
    return (t * t) * halfWidth;
}
float downwardRatioSlope(float ratio) noexcept {
    return ratio == 100.f ? 1.f : 1.f - 1.f / ratio;
}
float boostAtSilence(float ratio, float threshold, float range) noexcept {
    constexpr float floorDb = -180.f;
    const float upwardRatio = 1.f + 3.17f * std::sqrt((ratio - 1.f) * (1.f / 99.f));
    const float slope = static_cast<float>(2.0 - 1.0 / static_cast<double>(upwardRatio)) - 1.f;
    const float lift = std::clamp((threshold - floorDb) * slope, 0.f, (range * 36.f) / 60.f);
    const float levelAtFloor = floorDb + lift;
    return levelAtFloor - floorDb;
}
using adi::mix::filters::Coefficients;
Coefficients crossover(float logFrequency, float sampleRate, Section kind) noexcept {
    const float frequency = static_cast<float>(std::exp(static_cast<double>(logFrequency) * std::numbers::ln2));
    const float angular = std::min(static_cast<float>(2.f * frequency * std::numbers::pi / sampleRate),
                                   static_cast<float>(std::numbers::pi - .01));
    const float tangent = std::tan(.5f * angular);
    const float k = kind == Section::highPass ? tangent : 1.f / tangent;
    const float square = k * k;
    constexpr float butterworthQ = .7071067690849304f;
    const float damping = k / butterworthQ;
    const double norm = 1. / ((static_cast<double>(damping) + 1.) + square);
    const double a2 = ((1. - damping) + square) * norm;
    const double a1 = 2. * (1. - square) * norm;
    if (kind == Section::allPass) return {a2, a1, 1., a1, a2};
    if (kind == Section::lowPass) return {norm, 2. * norm, norm, a1, a2};
    return {norm, -2. * norm, norm, ((square - 1.f) + square - 1.f) * norm, a2};
}
}

ThreeBandStyle::StereoSample ThreeBandStyle::StereoSection::process(StereoSample input) noexcept {
    StereoSample output;
    const auto& c = coefficients;
#if defined(_M_X64) || defined(__SSE2__)
    // Both lanes share coefficients. Each stage still publishes floats and
    // retains its unrounded double output for feedback on the next frame.
    const auto x = _mm_set_pd(input[1], input[0]);
    auto y = _mm_mul_pd(x, _mm_set1_pd(c.b0));
    y = _mm_add_pd(y, _mm_mul_pd(_mm_loadu_pd(x1.data()), _mm_set1_pd(c.b1)));
    y = _mm_add_pd(y, _mm_mul_pd(_mm_loadu_pd(x2.data()), _mm_set1_pd(c.b2)));
    y = _mm_sub_pd(y, _mm_mul_pd(_mm_loadu_pd(y1.data()), _mm_set1_pd(c.a1)));
    y = _mm_sub_pd(y, _mm_mul_pd(_mm_loadu_pd(y2.data()), _mm_set1_pd(c.a2)));
    x2 = x1;
    y2 = y1;
    _mm_storeu_pd(x1.data(), x);
    _mm_storeu_pd(y1.data(), y);
    const auto rounded = _mm_cvtpd_ps(y);
    std::memcpy(output.data(), &rounded, sizeof(output));
#else
    for (std::size_t i = 0; i < 2; ++i) {
        const double x = input[i];
        const double y = (((x * c.b0 + x1[i] * c.b1) + x2[i] * c.b2) - y1[i] * c.a1) - y2[i] * c.a2;
        x2[i] = x1[i]; x1[i] = x;
        y2[i] = y1[i]; y1[i] = y;
        output[i] = static_cast<float>(y);
    }
#endif
    return output;
}
bool ThreeBandStyle::Split::prepare(double sampleRate) noexcept {
    const auto fs = static_cast<float>(sampleRate);
    constexpr float low = 6.462166786193848f, high = 11.287712097167969f;
    const std::array designs{crossover(high, fs, Section::lowPass), crossover(high, fs, Section::highPass),
                             crossover(low, fs, Section::lowPass), crossover(low, fs, Section::highPass),
                             crossover(low, fs, Section::allPass)};
    for (const auto& design : designs)
        if (!adi::mix::filters::validCoefficients(design)) return false;
    for (std::size_t i = 0; i < sections.size(); ++i) sections[i].coefficients = designs[i / 2];
    return true;
}
void ThreeBandStyle::Split::reset() noexcept {
    for (auto &section : sections) section.x1 = section.x2 = section.y1 = section.y2 = {};
}
std::array<ThreeBandStyle::StereoSample, 3> ThreeBandStyle::Split::sample(float left, float right) noexcept {
    const StereoSample value{adi::mix::filters::finiteInput(left), adi::mix::filters::finiteInput(right)};
    const auto filterPair = [&](std::size_t index, StereoSample x) {
        return sections[index + 1].process(sections[index].process(x));
    };
    const auto lower = filterPair(0, value);
    return {filterPair(4, lower), filterPair(6, lower), sections[8].process(filterPair(2, value))};
}
bool ThreeBandStyle::prepare(double sampleRate, int rateMultiplier) noexcept {
    ready = false;
    if (!adi::mix::filters::validProcessingRate(sampleRate, rateMultiplier)) return false;
    if (!filters.prepare(sampleRate)) return false;
    // The 88 Hz, Q = 1/sqrt(2) crossover decays by over 55 time constants
    // in 150 ms. Keep its detector tail through that interval on a key change.
    crossoverTail = static_cast<std::size_t>(std::ceil(.15 * sampleRate));
    detectorFilters = filters;
    rate = sampleRate;
    holdStorage = nullptr;
    keepClosedHistory = false;
    holdTarget = {};
    holdControl = {};
    holdReleaseControl = {};
    anticipation = nullptr;
    link = 1.f;
    detectSide = shapeSide = false;
    reset();
    return configure(-18.f, 4.f, 60.f, .3f, .3f);
}
void ThreeBandStyle::reset() noexcept {
    processed = false;
    twoDetectorLanes = false;
    differentKeyFrames = 0;
    channelLink.set(link, 2.f, static_cast<float>(rate), true);
    holdControl.set(holdControl.target, 501.f, static_cast<float>(rate), true);
    holdReleaseControl.set(holdTarget.secondsPerLevel, 1.f, static_cast<float>(rate), true);
    retainedWindow = holdTarget.window;
    if (!keepClosedHistory && holdTarget.secondsPerLevel == 0.f) holdStorage = nullptr;
    mixControl.set(mixControl.target, 3.f, static_cast<float>(rate), true);
    upwardThresholdControl.set(upwardThreshold + kneeHalf, 97.f, static_cast<float>(rate), true);
    upwardSlopeControl.set(upwardSlope, 2.f, static_cast<float>(rate), true);
    kneeWidthControl.set(kneeHalf * 2.f, 73.f, static_cast<float>(rate), true);
    downRangeControl.set(downwardRange, 61.f, static_cast<float>(rate), true);
    upRangeControl.set(upwardRange, 61.f, static_cast<float>(rate), true);
    separateKey = false;
    remainingCrossoverTail = 0;
    filters.reset();
    detectorFilters.reset();
    ++holdGeneration;
    for (auto &band : bands) {
        band.thresholdControl.set(band.threshold, 61.f, static_cast<float>(rate), true);
        band.ratioControl.set(band.ratioControl.target, 100.f, static_cast<float>(rate), true);
        band.attackControl.set(band.attackControl.target, 26.f, static_cast<float>(rate), true);
        band.releaseControl.set(band.releaseControl.target, 2.f, static_cast<float>(rate), true);
        band.power.fill(0.);
        band.held = {};
    }
    if (holdStorage)
        for (auto& storage : holdStorage->storage) storage.activate(this, holdGeneration, holdCapacity());
    if (anticipation) {
        ++anticipationGeneration;
        for (auto& storage : anticipation->peaks) storage.activate(this, anticipationGeneration);
        for (auto& band : anticipation->averages)
            for (auto& lane : band)
                for (auto& mean : lane) mean.reset();
    }
}
bool ThreeBandStyle::configure(float threshold, float ratio, float range,
                               float attack, float release, bool automaticGain, bool automaticRelease,
                               float kneeDb, float mix) noexcept {
    if (!(rate > 0. && threshold >= -60.f && threshold <= 0.f && ratio >= 1.f && ratio <= 100.f &&
          range >= 0.f && range <= 60.f && attack >= 0.f && attack <= 1.f && release >= 0.f && release <= 1.f &&
          kneeDb >= 0.f && kneeDb <= 72.f && mix >= 0.f && mix <= 2.f))
        return false;
    kneeHalf = kneeDb * .5f;
    kneeWidthControl.set(kneeDb, 73.f, static_cast<float>(rate), !processed);
    mixControl.set(mix, 3.f, static_cast<float>(rate), !processed);
    snapGain |= automaticGain != autoGainEnabled;
    autoGainEnabled = automaticGain;
    reductionToLog = mix * .115129254758358f;
    inverseKneeWidth = kneeDb >= std::numeric_limits<float>::min() ? 1.f / kneeDb : 0.f;
    adaptiveRelease = automaticRelease;
    const float baseAttack = ((attack * attack) * attack) * .25f;
    const double rt = std::abs(std::tan(static_cast<double>(release * release) * 1.20000004768372));
    const float lowRelease = static_cast<float>(rt * .9680610271025669 + .00999999977648258);
    const float highRelease = static_cast<float>(rt * .4356274506559683 + .004499999780207873);
    const float lowRatio = std::clamp(ratio * .666700005531311f, 1.f, 100.f);
    const float upwardRatio = static_cast<float>(std::sqrt((ratio - 1.f) * .010101010091602802f) *
                                                 3.17000007629395 + 1.);
    upwardSlope = (2.f - 1.f / upwardRatio) - 1.f;
    const float upwardStart = std::max(-60.f, threshold - 7.f);
    if (externalRatio != ratio || upwardThreshold != upwardStart || downwardRange != range)
        externalMakeup = -1.f;
    externalRatio = ratio;
    downwardRange = range;
    upwardRange = range * .6f;
    downRangeControl.set(downwardRange, 61.f, static_cast<float>(rate), !processed);
    upRangeControl.set(upwardRange, 61.f, static_cast<float>(rate), !processed);
    upwardThreshold = upwardStart;
    // Smooth the upper edge of the lift zone independently of its width.
    upwardThresholdControl.set(upwardThreshold + kneeHalf, 97.f, static_cast<float>(rate), !processed);
    upwardSlopeControl.set(upwardSlope, 2.f, static_cast<float>(rate), !processed);
    const std::array attackFactors{2.f, 1.f, .5f};
    const std::array offsets{0.f, 3.f, -2.f};
    for (std::size_t i = 0; i < bands.size(); ++i) {
        auto &band = bands[i];
        const float attackSeconds = baseAttack * attackFactors[i] * .25f;
        band.attackControl.set(attackSeconds, 26.f, static_cast<float>(rate), !processed);
        band.attack = envelope_math::plainCoefficient(attackSeconds, static_cast<float>(rate));
        const float seconds = i < 2 ? lowRelease : highRelease;
        band.releaseControl.set(seconds * .25f, 2.f, static_cast<float>(rate), !processed);
        band.release = envelope_math::plainCoefficient(seconds * .25f, static_cast<float>(rate));
        const float bounded = std::min(seconds, 2.5f);
        band.adaptiveSeconds = static_cast<float>((bounded * bounded * .160000011324883f) *
                                                  3.60000014305115 + .100000001490116);
        band.threshold = std::clamp(threshold + offsets[i], -60.f, 0.f);
        band.thresholdControl.set(band.threshold, 61.f, static_cast<float>(rate), !processed);
        const float bandRatio = i < 2 ? lowRatio : ratio;
        band.ratioControl.set(bandRatio, 100.f, static_cast<float>(rate), !processed);
        band.downwardSlope = downwardRatioSlope(bandRatio);
    }
    const float scaledRange = range * 36.f / 60.f;
    const float headroom = 1.f - std::min(1.f, -threshold / std::max(scaledRange, .001f));
    const float correction = std::sqrt(attack) * (headroom - headroom / ratio);
    makeup = static_cast<float>(std::exp(static_cast<double>(correction * (-.6f * scaledRange) * mix) * dbToLogGain));
    const float previousAutomaticMakeup = automaticMakeup;
    automaticMakeup = 1.f;
    if (automaticGain) {
        const float above = kneeHalf > 0.f ? positiveKnee(-threshold, kneeHalf, inverseKneeWidth) : -threshold;
        const float below = kneeHalf > 0.f ? positiveKnee(upwardThreshold, kneeHalf, inverseKneeWidth) : 0.f;
        const float fullScale = std::min(upwardRange, below * upwardSlope)
                              - std::min(range, static_cast<float>(above * (1.0 - 1.0 / ratio)));
        const float exponent = -1.f - .3125f * (attack * attack);
        const float weighted = static_cast<float>(fullScale * std::exp(static_cast<double>(exponent)) * 1.4f);
        const float available = 1.f - std::min(1.f, -threshold / std::max(range, .001f));
        const float weight = (1.f - std::sqrt(attack)) * (available * (1.f - 1.f / ratio));
        const float lift = boostAtSilence(ratio, upwardThreshold, range) * .4f;
        automaticMakeup = static_cast<float>(std::exp(static_cast<double>(-(weighted + weight * lift) * mix) * dbToLogGain));
    }
    makeup *= automaticMakeup;
    if (previousAutomaticMakeup != automaticMakeup) externalMakeup = -1.f;
    ready = true;
    return true;
}
bool ThreeBandStyle::setStereoLink(float amount, adi::mix::compressor::LinkMode mode) noexcept {
    using Mode = adi::mix::compressor::LinkMode;
    if (!(amount >= 0.f && amount <= 2.f && mode >= Mode::Mid && mode <= Mode::SideToMid)) return false;
    // Across two independent detector lanes the link depth travels in physical
    // units. An edit made before the first sample establishes the initial value.
    if ((amount < 1.f) != (link < 1.f)) snapGain = true;
    channelLink.set(amount, 2.f, static_cast<float>(rate), !processed);
    link = amount;
    detectSide = mode == Mode::Side || mode == Mode::SideToMid;
    shapeSide = mode == Mode::Side || mode == Mode::MidToSide;
    return true;
}
bool ThreeBandStyle::HoldWorkspace::prepare(double maximumRate, float maximumMs) noexcept {
    std::array<adi::mix::compressor::HoldStorage, 3> prepared;
    for (auto& band : prepared)
        if (!band.prepare(maximumRate, maximumMs)) return false;
    storage = std::move(prepared);
    return true;
}
std::uint32_t ThreeBandStyle::holdCapacity() const noexcept {
    return static_cast<std::uint32_t>(std::ceil(rate * .5));
}
ThreeBandStyle::HoldFrame ThreeBandStyle::holdFrame(float milliseconds) const noexcept {
    const float frames = static_cast<float>(rate) * milliseconds;
    const auto window = static_cast<std::uint32_t>(static_cast<double>(frames) * .001);
    return {window, window, milliseconds * .0001f};
}
bool ThreeBandStyle::setHold(float milliseconds, HoldWorkspace* workspace) noexcept {
    if (!ready || !(milliseconds >= 0.f && milliseconds <= 500.f)) return false;
    const auto frame = holdFrame(milliseconds);
    if (milliseconds > 0.f && (!workspace || std::any_of(workspace->storage.begin(), workspace->storage.end(),
        [frame](const auto& storage) { return !storage.maximumFrames() || storage.maximumFrames() < frame.window; }))) return false;
    const bool resume = processed && workspace && workspace == holdStorage && milliseconds > 0.f &&
                        holdTarget.secondsPerLevel == 0.f && !holdControl.remaining() && !holdReleaseControl.remaining();
    if (resume)
        for (std::size_t b = 0; b < bands.size(); ++b)
            for (std::size_t lane = 0; lane < bands[b].held.size(); ++lane)
                bands[b].held[lane].envelope = std::sqrt(workspace->storage[b].delayed(lane, 0));
    holdTarget = frame;
    // Window duration and amplitude-dependent decay have separate control scales.
    holdControl.set(milliseconds, 501.f, static_cast<float>(rate), !processed);
    holdReleaseControl.set(frame.secondsPerLevel, 1.f, static_cast<float>(rate), !processed);
    if (!processed) retainedWindow = frame.window;
    keepClosedHistory = workspace && workspace->storage.front().maximumFrames() != 0;
    if (!keepClosedHistory) {
        if (!holdControl.remaining() && !holdReleaseControl.remaining()) holdStorage = nullptr;
        return true;
    }
    if (workspace != holdStorage) {
        ++holdGeneration;
        for (auto& band : bands) band.held = {};
    }
    for (auto& storage : workspace->storage) storage.activate(this, holdGeneration, holdCapacity());
    holdStorage = workspace;
    return true;
}
float ThreeBandStyle::holdKey(std::size_t b, std::size_t lane, float power, HoldFrame frame) noexcept {
    auto& held = bands[b].held[lane];
    const float peak = std::sqrt(holdStorage->storage[b].pushReduction(lane, power, frame.retained, frame.window));
    if (peak >= held.envelope) held.envelope = peak;
    else {
        const float frames = (peak * frame.secondsPerLevel) * static_cast<float>(rate);
        if (held.decayFrames != frames) {
            held.coefficient = frames > 0.f ? 1.f - envelope_math::amplitudeFromLog(-2.3025851249694824f / frames) : 1.f;
            held.decayFrames = frames;
        }
        held.envelope += (static_cast<double>(peak) - held.envelope) * held.coefficient;
    }
    const float level = static_cast<float>(held.envelope);
    return level * level;
}
bool ThreeBandStyle::AnticipationWorkspace::prepare(double maximumRate, float maximumMs) noexcept {
    if (!(maximumMs > 0.f && maximumMs <= 20.f)) return false;
    AnticipationWorkspace prepared;
    for (auto& storage : prepared.peaks)
        if (!storage.prepare(maximumRate, maximumMs)) return false;
    const auto capacity = static_cast<std::size_t>(std::ceil(maximumRate * maximumMs * .0005)) + 2u;
    try {
        for (auto& band : prepared.averages)
            for (auto& lane : band)
                for (auto& mean : lane) {
                    mean.history.prepare(capacity, 0.f);
                    mean.reset();
                }
    } catch (...) { return false; }
    *this = std::move(prepared);
    return true;
}
bool ThreeBandStyle::setLookahead(float milliseconds, AnticipationWorkspace* workspace) noexcept {
    if (!ready || !(milliseconds >= 0.f && milliseconds <= 20.f)) return false;
    if (milliseconds == 0.f) {
        anticipation = nullptr;
        anticipationWindow = 0;
        return true;
    }
    const auto hold = static_cast<std::uint32_t>(static_cast<double>(static_cast<float>(rate) * milliseconds) * .001);
    const float widthMs = std::max(0.f, .5f * milliseconds - .125f);
    const auto width = static_cast<std::size_t>(static_cast<float>(rate * .001) * widthMs) + 1u;
    if (!workspace || workspace->peaks[0].maximumFrames() < hold ||
        workspace->averages[0][0][0].history.capacity <= width) return false;
    const bool newHistory = anticipation != workspace;
    if (newHistory) ++anticipationGeneration;
    anticipation = workspace;
    anticipationWindow = hold;
    for (auto& peaks : workspace->peaks) peaks.activate(this, anticipationGeneration);
    for (auto& band : workspace->averages)
        for (auto& lane : band)
            for (auto& mean : lane) {
                if (newHistory) mean.reset();
                mean.configure(width);
            }
    return true;
}
bool ThreeBandStyle::processStereo(std::span<float> left, std::span<float> right, bool auditionDelta,
                                   const StereoTap* beforeMakeup, const StereoTap* phaseMatchedDry,
                                   EnvelopeRamp* outputGainAtStart) noexcept {
    const auto source = auditionDelta ? GainSource::delta : GainSource::programme;
    const float outputGain = auditionDelta ? 1.f : makeup;
    // Each filter retains its double feedback state. Even after the audible
    // tail ends, independent rounding can prevent exact state equality.
    if (separateKey) {
        const bool ok = process<true>(left, right, left, right, outputGain, source, beforeMakeup, phaseMatchedDry, outputGainAtStart);
        if (ok) {
            remainingCrossoverTail -= std::min(left.size(), remainingCrossoverTail);
            separateKey = remainingCrossoverTail != 0;
        }
        return ok;
    }
    return process<false>(left, right, {}, {}, outputGain, source, beforeMakeup, phaseMatchedDry, outputGainAtStart);
}

bool ThreeBandStyle::processStereo(std::span<float> left, std::span<float> right,
                                   std::span<const float> keyLeft, std::span<const float> keyRight,
                                   adi::mix::compressor::KeySource source, bool auditionDelta, const StereoTap* beforeMakeup,
                                   const StereoTap* phaseMatchedDry, EnvelopeRamp* outputGainAtStart) noexcept {
    using Source = adi::mix::compressor::KeySource;
    if (!ready || keyLeft.size() != left.size() || keyRight.size() != left.size() ||
        (source != Source::Internal && source != Source::External)) return false;
    remainingCrossoverTail = crossoverTail;
    if (auditionDelta) return process<true>(left, right, keyLeft, keyRight, 1.f, GainSource::delta, beforeMakeup, phaseMatchedDry, outputGainAtStart);
    if (source == Source::External && externalMakeup < 0.f) {
        const float lift = boostAtSilence(externalRatio, upwardThreshold, downwardRange);
        externalMakeup = static_cast<float>(std::exp(static_cast<double>(-lift) * dbToLogGain)) * automaticMakeup;
    }
    return process<true>(left, right, keyLeft, keyRight, source == Source::External ? externalMakeup : makeup,
                         source == Source::External ? GainSource::sidechain : GainSource::programme,
                         beforeMakeup, phaseMatchedDry, outputGainAtStart);
}

template<ThreeBandStyle::StereoPath path, bool adaptive, bool soft, bool movingLink>
void ThreeBandStyle::shapeBand(std::size_t b, std::size_t lane, const Samples& key, std::size_t count, bool quiet,
                               float outputGain, float complementGain, const GainFrame* moving, const float* linkValues) noexcept {
    auto& band = bands[b];
    auto& history = band.power[lane];
    for (std::size_t i = 0; i < count; ++i) {
        float power = key[i];
        if (!quiet) {
            const double delta = static_cast<double>(power) - history;
            double coefficient = delta > 0. ? (moving ? moving[i].attack[b] : band.attack)
                                            : (moving ? moving[i].release[b] : band.release);
            if constexpr (adaptive) {
                if (delta < 0.) {
                    const float seconds = static_cast<float>(band.adaptiveSeconds /
                                                             (1. + std::sqrt(history)));
                    const float frames = seconds * static_cast<float>(rate);
                    coefficient = 1. - static_cast<double>(std::exp(-2.3025851249694824f / frames));
                }
            }
            history += delta * coefficient;
            power = static_cast<float>(history);
        }
        if constexpr (path == StereoPath::detectorOnly)
            if (!anticipation) continue;
        const float detector = std::sqrt(power);
        const float db = std::max(-180.f, envelope_math::logAmplitude(std::max(detector, 1.e-10f)) * 8.68588924407959f);
        float above = db - (moving ? moving[i].downwardThreshold[b] : band.threshold);
        float below = (moving ? moving[i].upwardThreshold : upwardThreshold) - db;
        if constexpr (soft) {
            const float half = moving ? moving[i].kneeHalf : kneeHalf;
            const float inverse = moving ? moving[i].inverseWidth : inverseKneeWidth;
            above = positiveKnee(above, half, inverse);
            below = positiveKnee(below, half, inverse);
        }
        const float down = std::clamp(above * (moving ? moving[i].downwardSlope[b] : band.downwardSlope), 0.f, moving ? moving[i].downRange : downwardRange);
        const float up = std::clamp(below * (moving ? moving[i].upwardSlope : upwardSlope), 0.f, moving ? moving[i].upRange : upwardRange);
        float gainDb = up - down;
        if (anticipation) {
            auto& averages = anticipation->averages[b][lane];
            const auto firstWrite = averages[0].history.write;
            const auto secondWrite = averages[1].history.write;
            const auto intermediate = averages[0].step(gainDb);
            if (!twoDetectorLanes) {
                // Both gains share this history until the first independent sample.
                // Mirror the two writes to avoid copying a delay line on that callback.
                auto& shared = anticipation->averages[b][1];
                shared[0].history.samples[firstWrite] = gainDb;
                shared[1].history.samples[secondWrite] = intermediate;
            }
            gainDb = averages[1].step(intermediate);
        }
        if constexpr (path == StereoPath::detectorOnly) continue;
        const float gain = envelope_math::amplitudeFromLog(gainDb * (moving ? moving[i].mixLog : reductionToLog));
        if constexpr (path == StereoPath::independent) {
            samples[lane][b][i] *= gain;
        } else if constexpr (path == StereoPath::midSide || path == StereoPath::midSideBeforeMakeup) {
            const float l = samples[0][b][i], r = samples[1][b][i];
            float selected = gain;
            const float amount = movingLink ? linkValues[i] : link;
            float other = gain + (1.f - gain) * (amount - 1.f);
            if constexpr (path == StereoPath::midSide) {
                selected *= moving ? moving[i].output : outputGain;
                other *= moving ? moving[i].complement : complementGain;
            }
            const float mid = ((l + r) * .5f) * (shapeSide ? other : selected);
            const float side = ((l - r) * .5f) * (shapeSide ? selected : other);
            samples[0][b][i] = mid + side;
            samples[1][b][i] = mid - side;
        } else {
            samples[0][b][i] *= gain;
            samples[1][b][i] *= gain;
        }
    }
}

template<bool external>
bool ThreeBandStyle::process(std::span<float> left, std::span<float> right,
                             std::span<const float> keyLeft, std::span<const float> keyRight,
                             float outputGain, GainSource source, const StereoTap* beforeMakeup,
                             const StereoTap* phaseMatchedDry, EnvelopeRamp* outputGainAtStart) noexcept {
    if (!ready || left.size() != right.size() || (!left.empty() && left.data() == right.data())) return false;
    if (left.empty()) return true;
    gainControl.set(outputGain, 1000.f, static_cast<float>(rate), !processed || snapGain || source != lastSource);
    if (outputGainAtStart) *outputGainAtStart = gainControl;
    lastSource = source;
    processed = true;
    snapGain = false;
    if constexpr (external)
        if (!separateKey) detectorFilters = filters;
    separateKey = external;
    // A depth sweep can pass through independently detected, fully linked,
    // and M/S samples within the same host callback.
    std::size_t offset = 0;
    while (offset < left.size() && channelLink.remaining()) {
        std::array<float, chunkSize> values;
        const auto region = [this](float amount) {
            if (amount > 1.f || (amount == 1.f && link > 1.f)) return 2;
            return amount >= .998f ? 1 : 0;
        };
        const int firstRegion = region(channelLink.current());
        const auto limit = std::min(chunkSize, left.size() - offset);
        std::size_t count = 0;
        do {
            values[count++] = channelLink.next();
        } while (count < limit && channelLink.remaining() && region(channelLink.current()) == firstRegion);
        StereoTap tap{}, dry{};
        const auto slice = [offset](const StereoTap* original, StereoTap& result) -> const StereoTap* {
            if (!original) return nullptr;
            result = {(*original)[0] + offset, (*original)[1] + offset};
            return &result;
        };
        const auto moving = [&]<StereoPath routing>() {
            render<external, routing, true>(left.subspan(offset, count), right.subspan(offset, count),
                external ? keyLeft.subspan(offset, count) : keyLeft, external ? keyRight.subspan(offset, count) : keyRight,
                outputGain, slice(beforeMakeup, tap), slice(phaseMatchedDry, dry), values.data());
        };
        if (firstRegion == 2) moving.template operator()<StereoPath::midSide>();
        else moving.template operator()<StereoPath::independent>();
        offset += count;
    }
    if (offset == left.size()) return true;
    StereoTap tap{}, dry{};
    if (offset != 0) {
        left = left.subspan(offset);
        right = right.subspan(offset);
        if constexpr (external) { keyLeft = keyLeft.subspan(offset); keyRight = keyRight.subspan(offset); }
        if (beforeMakeup) {
            tap = {(*beforeMakeup)[0] + offset, (*beforeMakeup)[1] + offset};
            beforeMakeup = &tap;
        }
        if (phaseMatchedDry) {
            dry = {(*phaseMatchedDry)[0] + offset, (*phaseMatchedDry)[1] + offset};
            phaseMatchedDry = &dry;
        }
    }
    if (link == 1.f) render<external, StereoPath::linked>(left, right, keyLeft, keyRight, outputGain, beforeMakeup, phaseMatchedDry);
    else if (link < 1.f) render<external, StereoPath::independent>(left, right, keyLeft, keyRight, outputGain, beforeMakeup, phaseMatchedDry);
    else render<external, StereoPath::midSide>(left, right, keyLeft, keyRight, outputGain, beforeMakeup, phaseMatchedDry);
    return true;
}

template<bool external, ThreeBandStyle::StereoPath path, bool movingLink>
void ThreeBandStyle::render(std::span<float> left, std::span<float> right,
                            std::span<const float> keyLeft, std::span<const float> keyRight, float outputGain, const StereoTap* beforeMakeup, const StereoTap* phaseMatchedDry, const float* linkValues) noexcept {
    // Start the independent right detector at the state of the shared detector
    // on the sample at which the routes actually diverge.
    if constexpr (path == StereoPath::independent) {
        if (!twoDetectorLanes) {
            for (auto& band : bands) {
                band.power[1] = band.power[0];
                band.held[1] = band.held[0];
            }
            if (holdStorage)
                for (auto& storage : holdStorage->storage) storage.unlink();
            if (anticipation) {
                for (auto& storage : anticipation->peaks) storage.unlink();
                for (auto& averages : anticipation->averages) {
                    for (std::size_t j = 0; j < averages[0].size(); ++j) {
                        const auto& primary = averages[0][j];
                        auto& secondary = averages[1][j];
                        secondary.history.write = primary.history.write;
                        secondary.history.valid = primary.history.valid;
                        secondary.sum = primary.sum;
                        secondary.width = primary.width;
                    }
                }
            }
            twoDetectorLanes = true;
        }
    }
    const bool followSharedKey = path != StereoPath::independent && twoDetectorLanes;
    constexpr float quietPower = 1.e-9f;
    // The unselected axis fades its automatic gain and detector normalization separately.
    const float width = std::min(1.f, 2.f - link);
    const bool axisMakeup = path == StereoPath::midSide || (movingLink && link > 1.f);
    const float complementGain = axisMakeup
        ? (1.f + (automaticMakeup - 1.f) * width) / (1.f + (automaticMakeup / outputGain - 1.f) * width)
        : 1.f;
    const std::size_t lanes = twoDetectorLanes ? 2 : 1;
    for (std::size_t offset = 0; offset < left.size(); offset += chunkSize) {
        const auto count = std::min(chunkSize, left.size() - offset);
        const float blockLink = movingLink ? linkValues[offset] : link;
        std::array<HoldFrame, chunkSize> holdFrames;
        const bool movingHold = holdStorage && (holdControl.remaining() || holdReleaseControl.remaining() ||
                                                retainedWindow < holdTarget.window);
        const bool activeHold = holdStorage && (movingHold || holdTarget.secondsPerLevel > 0.f);
        if (movingHold) {
            holdControl.anchor();
            holdReleaseControl.anchor();
            const float framesPerMs = static_cast<float>(rate * .001);
            for (std::size_t i = 0; i < count; ++i) {
                const auto window = holdControl.remaining()
                    ? static_cast<std::uint32_t>(framesPerMs * holdControl.next()) : holdTarget.window;
                retainedWindow = std::min(window, retainedWindow + 1);
                holdFrames[i] = {window, retainedWindow, holdReleaseControl.next()};
            }
        }
        std::array<GainFrame, chunkSize> transitions;
        const GainFrame* moving = nullptr;
        const bool movingKnee = kneeWidthControl.remaining() > 0;
        if (movingKnee || downRangeControl.remaining() || upRangeControl.remaining() || mixControl.remaining() || gainControl.remaining() || upwardThresholdControl.remaining() ||
            upwardSlopeControl.remaining() || std::any_of(bands.begin(), bands.end(), [](const Band& b) {
                return b.thresholdControl.remaining() || b.ratioControl.remaining() ||
                       b.attackControl.remaining() || b.releaseControl.remaining();
            })) {
            for (std::size_t i = 0; i < count; ++i) {
                const float v = gainControl.next();
                const float other = axisMakeup
                    ? (1.f + (automaticMakeup - 1.f) * width) / (1.f + (automaticMakeup / v - 1.f) * width) : 1.f;
                auto& frame = transitions[i];
                frame.mixLog = mixControl.next() * .115129254758358f;
                frame.output = v;
                frame.downRange = downRangeControl.next();
                frame.upRange = upRangeControl.next();
                frame.complement = other;
                const float knee = kneeWidthControl.next();
                frame.kneeHalf = knee * .5f;
                frame.inverseWidth = movingKnee && knee > 0.f ? 1.f / knee : inverseKneeWidth;
                frame.upwardThreshold = upwardThresholdControl.next() - frame.kneeHalf;
                frame.upwardSlope = upwardSlopeControl.next();
                for (std::size_t b = 0; b < bands.size(); ++b) {
                    auto& band = bands[b];
                    frame.downwardThreshold[b] = band.thresholdControl.next();
                    frame.downwardSlope[b] = band.ratioControl.remaining()
                        ? downwardRatioSlope(band.ratioControl.next()) : band.downwardSlope;
                    frame.attack[b] = band.attackControl.remaining()
                        ? envelope_math::plainCoefficient(band.attackControl.next(), static_cast<float>(rate)) : band.attack;
                    frame.release[b] = band.releaseControl.remaining()
                        ? envelope_math::plainCoefficient(band.releaseControl.next(), static_cast<float>(rate)) : band.release;
                }
            }
            moving = transitions.data();
        }
        std::array<std::array<float, 3>, 2> peakPower{};
        for (std::size_t i = 0; i < count; ++i) {
            const auto programme = filters.sample(left[offset + i], right[offset + i]);
            auto detector = programme;
            if constexpr (external) {
                detector = detectorFilters.sample(keyLeft[offset + i], keyRight[offset + i]);
            }
            for (std::size_t b = 0; b < bands.size(); ++b) {
                samples[0][b][i] = programme[b][0];
                samples[1][b][i] = programme[b][1];
                const float al = std::abs(detector[b][0]), ar = std::abs(detector[b][1]);
                const float peak = std::max(al, ar);
                const auto storeKey = [&](std::size_t lane, float key) {
                    const float square = key * key;
                    keyPower[lane][b][i] = square >= std::numeric_limits<float>::min() ? square : 0.f;
                    peakPower[lane][b] = std::max(peakPower[lane][b], keyPower[lane][b][i]);
                };
                if constexpr (path == StereoPath::independent) {
                    const float amount = movingLink ? linkValues[i] : link;
                    storeKey(0, al + (peak - al) * amount);
                    storeKey(1, ar + (peak - ar) * amount);
                } else if constexpr (path == StereoPath::midSide) {
                    const float axis = .5f * (detectSide ? std::abs(al - ar) : al + ar);
                    const float amount = movingLink ? linkValues[i] : link;
                    storeKey(0, peak + (axis - peak) * (amount - 1.f));
                } else storeKey(0, peak);
            }
        }
        if (phaseMatchedDry) {
            for (std::size_t lane = 0; lane < 2; ++lane)
                for (std::size_t i = 0; i < count; ++i)
                    (*phaseMatchedDry)[lane][offset + i] = (samples[lane][0][i] + samples[lane][1][i]) + samples[lane][2][i];
        }
        for (std::size_t b = 0; b < bands.size(); ++b) {
            auto &band = bands[b];
            const bool useHistories = activeHold || anticipation;
            if (holdStorage && !activeHold) {
                for (std::size_t lane = 0; lane < lanes; ++lane) {
                    const auto source = followSharedKey ? 0 : lane;
                    holdStorage->storage[b].remember(lane, std::span(keyPower[source][b]).first(count));
                }
            }
            if (useHistories) {
                if (followSharedKey) {
                    std::copy_n(keyPower[0][b].begin(), count, keyPower[1][b].begin());
                    peakPower[1][b] = peakPower[0][b];
                }
                for (std::size_t lane = 0; lane < lanes; ++lane) {
                    for (std::size_t i = 0; i < count; ++i) {
                        float power = keyPower[lane][b][i];
                        if (activeHold) power = holdKey(b, lane, power, movingHold ? holdFrames[i] : holdTarget);
                        if (anticipation) power = anticipation->peaks[b].push(lane, power, anticipationWindow);
                        keyPower[lane][b][i] = power;
                        peakPower[lane][b] = std::max(peakPower[lane][b], power);
                    }
                }
            }
            const auto shape = [&]<StereoPath routing>(std::size_t lane) {
                const auto keyLane = followSharedKey && !useHistories ? 0 : lane;
                const auto& key = keyPower[keyLane][b];
                const bool quiet = static_cast<float>(band.power[lane]) <= quietPower && peakPower[keyLane][b] <= quietPower;
                if (kneeHalf > 0.f || movingKnee) {
                    if (adaptiveRelease) shapeBand<routing, true, true, movingLink>(b, lane, key, count, quiet, outputGain, complementGain, moving, linkValues);
                    else shapeBand<routing, false, true, movingLink>(b, lane, key, count, quiet, outputGain, complementGain, moving, linkValues);
                } else {
                    if (adaptiveRelease) shapeBand<routing, true, false, movingLink>(b, lane, key, count, quiet, outputGain, complementGain, moving, linkValues);
                    else shapeBand<routing, false, false, movingLink>(b, lane, key, count, quiet, outputGain, complementGain, moving, linkValues);
                }
            };
            // Output may be shared while the right detector is still releasing
            // energy accumulated before linking. Continue its clock until it converges.
            if (followSharedKey)
                shape.template operator()<StereoPath::detectorOnly>(1);
            if constexpr (path == StereoPath::independent) {
                if (blockLink >= .998f) {
                    shape.template operator()<StereoPath::linked>(0);
                    shape.template operator()<StereoPath::detectorOnly>(1);
                } else {
                    shape.template operator()<path>(0);
                    shape.template operator()<path>(1);
                }
            } else if constexpr (path == StereoPath::midSide) {
                if (beforeMakeup) shape.template operator()<StereoPath::midSideBeforeMakeup>(0);
                else shape.template operator()<path>(0);
            } else shape.template operator()<path>(0);
        }
        if (movingHold && !keepClosedHistory && !holdControl.remaining() && !holdReleaseControl.remaining() &&
            holdTarget.secondsPerLevel == 0.f) holdStorage = nullptr;
        if (beforeMakeup || (movingLink && path == StereoPath::independent && axisMakeup)) {
            for (std::size_t i = 0; i < count; ++i) {
                const float l = (samples[0][0][i] + samples[0][1][i]) + samples[0][2][i];
                const float r = (samples[1][0][i] + samples[1][1][i]) + samples[1][2][i];
                if (beforeMakeup) {
                    (*beforeMakeup)[0][offset + i] = l;
                    (*beforeMakeup)[1][offset + i] = r;
                }
                const float selected = moving ? moving[i].output : outputGain;
                if (axisMakeup) {
                    const float other = moving ? moving[i].complement : complementGain;
                    const float mid = ((l + r) * .5f) * (shapeSide ? other : selected);
                    const float side = ((l - r) * .5f) * (shapeSide ? selected : other);
                    left[offset + i] = mid + side;
                    right[offset + i] = mid - side;
                } else {
                    left[offset + i] = l * selected;
                    right[offset + i] = r * selected;
                }
            }
            continue;
        }
        for (std::size_t i = 0; i < count; ++i) {
            const float finalGain = path == StereoPath::midSide ? 1.f : moving ? moving[i].output : outputGain;
            left[offset + i] = ((samples[0][0][i] + samples[0][1][i]) + samples[0][2][i]) * finalGain;
            right[offset + i] = ((samples[1][0][i] + samples[1][1][i]) + samples[1][2][i]) * finalGain;
        }
    }
    if constexpr (path == StereoPath::independent) {
        if (holdStorage) differentKeyFrames = holdCapacity() + 1u;
    } else if (twoDetectorLanes) {
        differentKeyFrames -= std::min(differentKeyFrames, left.size());
        const bool sharedHold = !holdStorage || (differentKeyFrames == 0 && holdTarget.secondsPerLevel == 0.f
                                && !holdControl.remaining() && !holdReleaseControl.remaining());
        if (sharedHold && !anticipation &&
            std::all_of(bands.begin(), bands.end(), [](const Band& band) { return band.power[0] == band.power[1]; }))
            twoDetectorLanes = false;
    }
}
} // namespace adic
