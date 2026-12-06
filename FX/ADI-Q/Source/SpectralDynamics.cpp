#include <functional>
#include "SpectralDynamics.h"
#include "SpectralMagnitude.h"
#include "SpectralRegions.h"
#include "SpectralShelfBank.h"
#include "../ThirdParty/ZLEqualizer/zldsp_fft/src/zldsp_fft_rfft.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <complex>
#include <limits>
#include <numbers>
#include <vector>

namespace
{
static_assert(std::atomic<float>::is_always_lock_free);
using adi_q::spectral_internal::ShelfMagnitude;
using adi_q::spectral_internal::SpectralRegions;

template <typename Value>
using AlignedVector = std::vector<Value, hwy::AlignedAllocator<Value>>;

std::size_t detectorRoute(const SpectralDynamics::Band& band) noexcept
{
    // External key channels drive the detector together. Placement selects the audio to process.
    return band.externalSidechain ? 0 : static_cast<std::size_t>(band.routing);
}

float channelPower(std::complex<float> left, std::complex<float> right, std::size_t route) noexcept
{
    switch (route)
    {
        case 0: return std::max(std::norm(left), std::norm(right));
        case 1: return std::norm(left);
        case 2: return std::norm(right);
        case 3: return std::norm(0.5f * (left + right));
        default: return std::norm(0.5f * (left - right));
    }
}

// Only the ends of a sliding window have a changing denominator. Keep the
// cumulative sums in double through the subtraction and division.
void meanBinPower(const double* prefix, float* output, int count, int radius) noexcept
{
    namespace vector = hwy::HWY_NAMESPACE;
    const vector::CappedTag<double, 2> tag;
    const vector::Rebind<float, decltype(tag)> floatTag;
    const int lanes = static_cast<int>(vector::Lanes(tag));
    const auto divisor = vector::Set(tag, static_cast<double>(2 * radius + 1));
    const auto edgeMean = [&](int bin)
    {
        const int first = std::max(0, bin - radius);
        const int last = std::min(count, bin + radius + 1);
        return static_cast<float>(std::max(0.0, (prefix[last] - prefix[first]) / (last - first)));
    };
    int bin = 0;
    for (; bin < std::min(radius, count); ++bin)
        output[bin] = edgeMean(bin);
    for (; bin + lanes <= count - radius; bin += lanes)
    {
        const auto sum = vector::Sub(vector::LoadU(tag, prefix + bin + radius + 1),
                                     vector::LoadU(tag, prefix + bin - radius));
        const auto mean = vector::Max(vector::Zero(tag), vector::Div(sum, divisor));
        vector::StoreU(vector::DemoteTo(floatTag, mean), floatTag, output + bin);
    }
    for (; bin < count; ++bin)
        output[bin] = edgeMean(bin);
}

void adjacentBinPeaks(const float* levels, float* peaks, int count) noexcept
{
    namespace vector = hwy::HWY_NAMESPACE;
    const vector::CappedTag<float, 4> tag;
    const int lanes = static_cast<int>(vector::Lanes(tag));
    peaks[0] = std::max(levels[0], levels[1]);
    int bin = 1;
    for (; bin + lanes < count; bin += lanes)
    {
        const auto pair = vector::Max(vector::LoadU(tag, levels + bin - 1), vector::LoadU(tag, levels + bin));
        vector::StoreU(vector::Max(pair, vector::LoadU(tag, levels + bin + 1)), tag, peaks + bin);
    }
    for (; bin < count - 1; ++bin)
        peaks[bin] = std::max(std::max(levels[bin - 1], levels[bin]), levels[bin + 1]);
    peaks[count - 1] = std::max(levels[count - 2], levels[count - 1]);
}

double spectralSampleRate(double rate) noexcept
{
    return std::isfinite(rate) ? std::clamp(rate, 8000.0, 768000.0) : 48000.0;
}

float bounded(float value, float low, float high, float fallback) noexcept
{
    return std::isfinite(value) ? std::clamp(value, low, high) : fallback;
}

float gain(float decibelValue) noexcept
{
    return std::exp(std::clamp(decibelValue, -120.0f, 36.0f) * 0.1151292546497023f);
}

SpectralDynamics::Band sanitize(SpectralDynamics::Band band) noexcept
{
    band.frequencyHz = bounded(band.frequencyHz, 10.0f, 160000.0f, 1000.0f);
    band.q = bounded(band.q, 0.025f, 40.0f, 1.0f);
    band.staticGainDb = bounded(band.staticGainDb, -30.0f, 30.0f, 0.0f);
    band.rangeDb = bounded(band.rangeDb, -60.0f, 60.0f, 0.0f);
    band.thresholdDb = bounded(band.thresholdDb, -120.0f, 12.0f, -36.0f);
    band.density = bounded(band.density, 0.0f, 1.0f, 0.5f);
    band.tiltDbPerOctave = bounded(band.tiltDbPerOctave, -12.0f, 12.0f, 3.0f);
    band.attackMs = bounded(band.attackMs, 0.0f, 2000.0f, 10.0f);
    band.releaseMs = bounded(band.releaseMs, 0.0f, 10000.0f, 100.0f);
    band.routing = static_cast<SpectralDynamics::Routing>(std::clamp(static_cast<int>(band.routing), 0, 4));
    band.shape = static_cast<SpectralDynamics::Shape>(std::clamp(static_cast<int>(band.shape), 0, 2));
    band.order = std::clamp(band.order, band.shape == SpectralDynamics::Shape::Bell ? 2 : 1, 16);
    return band;
}

template <class Operation>
void withMagnitude(const SpectralDynamics::Band& band, Operation&& operation)
{
    if (band.order != 2)
        operation(adi_q::spectral_internal::OrderedMagnitude(band));
    else if (band.shape == SpectralDynamics::Shape::Bell)
        operation(adi_q::spectral_internal::BellMagnitude(band));
    else
        operation(ShelfMagnitude(band));
}

double dynamicUpperRatio(const SpectralDynamics::Band& band) noexcept
{
    const auto shelfType = band.shape == SpectralDynamics::Shape::LowShelf ? zldsp::filter::kLowShelf : zldsp::filter::kHighShelf;
    const auto width = band.shape == SpectralDynamics::Shape::Bell
        ? (std::numbers::sqrt2 / band.q) * (0.5 + 1.0 / band.order)
        : (1.0 / band.order) / zldsp::filter::FilterDesign::shelfPrototypeQuality(
            shelfType, 2, band.order == 1 ? 1.0f : band.q);
    return std::hypot(1.0, width) + width;
}

}

struct SpectralDynamics::Implementation
{
    struct Plan
    {
        std::unique_ptr<zldsp::fft::RFFT<float>> transform;
        AlignedVector<float> window;
        AlignedVector<float> octave;
        AlignedVector<float> spreadStep;
        std::array<int, displayBinCount> displayIndices {};
        std::array<float, displayBinCount> displayFractions {};
        int size = 0;
        float synthesisScale = 0.0f;
        float powerScale = 0.0f;
        float referenceRelease = 0.0f;
    };

    struct BandState
    {
        AlignedVector<float> weight;
        AlignedVector<float> staticDb;
        AlignedVector<float> rawStaticDb;
        AlignedVector<float> envelope;
        SpectralRegions regions;
        float attackCoefficient = 0.0f;
        float releaseCoefficient = 0.0f;
        int firstBin = 0;
        int lastBin = 0;
        int firstDynamicBin = 0;
        int lastDynamicBin = 0;
        bool curveDirty = true;
        bool staticDirty = true;
        bool usedRegions = false;
    };

    struct Detector
    {
        std::array<AlignedVector<float>, 5> levelDb;
        std::array<AlignedVector<float>, 5> peakDb;
        std::array<AlignedVector<float>, 5> backgroundDb;
        std::array<AlignedVector<float>, 5> spreadBackgroundDb;
        std::array<bool, 5> needed {};
    };

    std::array<Band, bandCount> bands {};
    std::array<BandState, bandCount> states;
    std::array<Plan, 3> plans;
    adi_q::spectral_internal::SpectralShelfBank shelves;
    std::array<AlignedVector<float>, 2> input;
    std::array<AlignedVector<float>, 2> keyInput;
    std::array<AlignedVector<float>, 2> output;
    std::array<AlignedVector<double>, 2> dry;
    std::array<AlignedVector<std::complex<float>>, 2> spectrum;
    std::array<AlignedVector<std::complex<float>>, 2> keySpectrum;
    std::array<AlignedVector<float>, 4> gainsDb;
    AlignedVector<float> singleBandStaticGain;
    int singleBand = -1;
    int cachedSingleBand = -1;
    AlignedVector<float> fftScratch;
    AlignedVector<float> spreadActivity;
    AlignedVector<double> prefix;
    std::array<Detector, 2> detectors;
    std::array<bool, 4> gainNeeded {};
    std::array<std::atomic<float>, displayBinCount> displayedDynamic {};
    std::array<std::atomic<float>, bandCount> displayedPeakChange {};
    std::atomic<bool> displayEnabled { false };
    double sampleRate = 48000.0;
    Resolution resolution = Resolution::Medium;
    int position = 0;
    int hopPosition = 0;
    int size = 0;
    int bins = 0;
    bool enabled = false;
    bool needsKey = false;
    bool anyMask = false;
    bool allStereo = true;
    enum class PendingFrame { none, gainsAndOverlap, overlap };
    PendingFrame pendingFrame = PendingFrame::none;

    Plan& plan() noexcept { return plans[static_cast<std::size_t>(resolution)]; }

    void reset() noexcept
    {
        shelves.reset();
        pendingFrame = PendingFrame::none;
        position = 0;
        hopPosition = 0;
        for (auto* bank : { &input, &keyInput, &output })
            for (auto& values : *bank)
                std::fill(values.begin(), values.end(), 0.0f);
        for (auto& values : dry)
            std::fill(values.begin(), values.end(), 0.0);
        for (auto& state : states)
        {
            std::fill(state.envelope.begin(), state.envelope.end(), 0.0f);
            state.regions.reset();
        }
        for (auto& value : displayedDynamic)
            value.store(0.0f, std::memory_order_relaxed);
        for (auto& value : displayedPeakChange)
            value.store(0.0f, std::memory_order_relaxed);
    }

    void updateTiming(std::size_t bandIndex) noexcept
    {
        if (size == 0)
            return;
        const auto& band = bands[bandIndex];
        auto& state = states[bandIndex];
        const auto frameSeconds = static_cast<double>(size / 4) / sampleRate;
        state.attackCoefficient = band.attackMs > 0.0f
            ? static_cast<float>(std::exp(-frameSeconds / (0.001 * band.attackMs))) : 0.0f;
        state.releaseCoefficient = band.releaseMs > 0.0f
            ? static_cast<float>(std::exp(-frameSeconds / (0.001 * band.releaseMs))) : 0.0f;
    }

    void updateBand(std::size_t bandIndex) noexcept
    {
        if (size == 0)
            return;
        updateTiming(bandIndex);
        if (cachedSingleBand == static_cast<int>(bandIndex))
            cachedSingleBand = -1;
        const auto& band = bands[bandIndex];
        auto& state = states[bandIndex];
        state.firstBin = bins;
        state.lastBin = 0;
        const auto fillResponse = [&](const Band& settings, float* destination)
        {
            withMagnitude(settings, [&](const auto& curve) { curve.writeBins(sampleRate / size, destination, bins); });
        };
        if (state.staticDirty)
        {
            if (band.staticGainDb == 0.0f)
                std::fill_n(state.rawStaticDb.begin(), bins, 0.0f);
            else
                fillResponse(band, state.rawStaticDb.data());
            for (int bin = 0; bin < bins; ++bin)
                state.staticDb[static_cast<std::size_t>(bin)] = std::clamp(state.rawStaticDb[static_cast<std::size_t>(bin)], -36.0f, 36.0f);
        }
        auto targetBand = band;
        targetBand.staticGainDb += band.rangeDb;
        const auto activeRange = std::abs(band.rangeDb) >= 1.0e-6f;
        if (!activeRange || targetBand.staticGainDb == 0.0f)
            std::fill_n(state.weight.begin(), bins, 0.0f);
        else
            fillResponse(targetBand, state.weight.data());
        const bool useRegions = SpectralRegions::active(band);
        if (state.usedRegions != useRegions)
        {
            std::fill(state.envelope.begin(), state.envelope.end(), 0.0f);
            state.regions.reset();
            state.usedRegions = useRegions;
        }
        if (useRegions)
        {
            state.regions.configure(band, sampleRate / size, bins, dynamicUpperRatio(band));
            for (int bin = 0; bin < bins; ++bin)
                state.weight[bin] = std::clamp((state.weight[bin] - state.rawStaticDb[bin]) / band.rangeDb,
                                               band.shape == Shape::Bell ? 0.0f : -1.0f, 1.0f);
        }
        else if (activeRange && band.shape == Shape::Bell)
            adi_q::spectral_internal::reductionWeights<false>(state.weight.data(), state.rawStaticDb.data(), bins, band.rangeDb);
        else if (activeRange)
            adi_q::spectral_internal::reductionWeights<true>(state.weight.data(), state.rawStaticDb.data(), bins, band.rangeDb);
        for (int bin = 0; bin < bins; ++bin)
        {
            const auto index = static_cast<std::size_t>(bin);
            if (std::abs(state.weight[index]) > 0.0001f || std::abs(state.staticDb[index]) > 0.0001f)
            {
                state.firstBin = std::min(state.firstBin, bin);
                state.lastBin = bin + 1;
            }
        }
        const auto oldFirst = state.firstDynamicBin;
        const auto oldEnd = state.lastDynamicBin;
        state.firstDynamicBin = state.firstBin;
        state.lastDynamicBin = state.lastBin;
        if (activeRange && state.firstBin < state.lastBin)
        {
            const auto upperRatio = dynamicUpperRatio(band);
            const auto centreBin = band.frequencyHz * (size / sampleRate);
            const auto boundedBin = [&](double position) {
                return static_cast<int>(std::clamp(std::ceil(position),
                    static_cast<double>(state.firstBin), static_cast<double>(state.lastBin)));
            };
            if (band.shape != Shape::LowShelf)
                state.firstDynamicBin = boundedBin(centreBin / upperRatio);
            if (band.shape != Shape::HighShelf)
                state.lastDynamicBin = boundedBin(centreBin * upperRatio);
        }
        if (oldFirst < oldEnd)
        {
            // A frequency change may later bring an excluded bin back into the band.
            const auto clearTo = std::clamp(state.firstDynamicBin, oldFirst, oldEnd);
            const auto clearFrom = std::clamp(state.lastDynamicBin, clearTo, oldEnd);
            std::fill(state.envelope.begin() + oldFirst, state.envelope.begin() + clearTo, 0.0f);
            std::fill(state.envelope.begin() + clearFrom, state.envelope.begin() + oldEnd, 0.0f);
        }
        state.curveDirty = false;
        state.staticDirty = false;
    }

    void prepareBandCurves() noexcept
    {
        for (std::size_t index = 0; index < bands.size(); ++index)
        {
            auto& state = states[index];
            // reset() clears every envelope after a clock or resolution change.
            // Its previous bin interval can exceed the new buffer size.
            state.firstDynamicBin = 0;
            state.lastDynamicBin = 0;
            state.curveDirty = true;
            state.staticDirty = true;
            if (bands[index].enabled && !bands[index].bypassed)
                updateBand(index);
        }
    }

    void refreshUsage() noexcept
    {
        enabled = false;
        needsKey = false;
        anyMask = false;
        allStereo = true;
        singleBand = -1;
        int activeCount = 0;
        gainNeeded.fill(false);
        for (auto& detector : detectors)
            detector.needed.fill(false);
        for (std::size_t bandIndex = 0; bandIndex < bands.size(); ++bandIndex)
        {
            const auto& band = bands[bandIndex];
            enabled = enabled || band.enabled;
            if (!band.enabled || band.bypassed || (band.rangeDb == 0.0f && band.staticGainDb == 0.0f))
                continue;
            anyMask = true;
            ++activeCount;
            singleBand = activeCount == 1 && band.routing == Routing::Stereo && band.rangeDb != 0.0f
                ? static_cast<int>(bandIndex) : -1;
            const auto route = static_cast<std::size_t>(band.routing);
            allStereo = allStereo && route == 0;
            if (band.rangeDb != 0.0f)
            {
                if (!SpectralRegions::active(band))
                    detectors[band.externalSidechain ? 1 : 0].needed[detectorRoute(band)] = true;
                needsKey = needsKey || band.externalSidechain;
            }
            if (route == 0)
            {
                gainNeeded[0] = true;
                gainNeeded[1] = true;
            }
            else
                gainNeeded[route - 1] = true;
        }
    }

    void calculateDetector(const std::array<AlignedVector<std::complex<float>>, 2>& source,
                           Detector& detector) noexcept
    {
        const float scale = plan().powerScale;
        const auto radius = std::max(8, size / 128);
        for (std::size_t route = 0; route < detector.needed.size(); ++route)
        {
            if (!detector.needed[route])
                continue;
            auto& levels = detector.levelDb[route];
            auto& peaks = detector.peakDb[route];
            auto& backgrounds = detector.backgroundDb[route];
            auto& spreadBackgrounds = detector.spreadBackgroundDb[route];
            prefix[0] = 0.0;
            for (int bin = 0; bin < bins; ++bin)
            {
                const auto index = static_cast<std::size_t>(bin);
                const auto left = source[0][index];
                const auto right = source[1][index];
                float power = channelPower(left, right, route);
                power *= bin == 0 || bin == bins - 1 ? scale * 0.25f : scale;
                levels[index] = power;
                prefix[index + 1] = prefix[index] + static_cast<double>(power);
            }
            adi_q::spectral_internal::powerToDecibels(levels.data(), bins);
            meanBinPower(prefix.data(), backgrounds.data(), bins, radius);
            if (radius != 16)
                meanBinPower(prefix.data(), spreadBackgrounds.data(), bins, 16);
            adjacentBinPeaks(levels.data(), peaks.data(), bins);
            adi_q::spectral_internal::powerToDecibels(backgrounds.data(), bins);
            if (radius == 16)
                std::copy_n(backgrounds.begin(), bins, spreadBackgrounds.begin());
            else
                adi_q::spectral_internal::powerToDecibels(spreadBackgrounds.data(), bins);
        }
    }

    void applyGains() noexcept
    {
        if (allStereo)
        {
            int first = 0, end = bins;
            if (singleBand >= 0)
            {
                const auto& state = states[static_cast<std::size_t>(singleBand)];
                const auto applyShoulder = [&](int begin, int limit)
                {
                    if (cachedSingleBand != singleBand)
                        for (int bin = begin; bin < limit; ++bin)
                            singleBandStaticGain[bin] = gain(state.staticDb[bin]);
                    for (auto& channel : spectrum)
                        for (int bin = begin; bin < limit; ++bin)
                            channel[bin] *= singleBandStaticGain[bin];
                };
                applyShoulder(state.firstBin, state.firstDynamicBin);
                applyShoulder(state.lastDynamicBin, state.lastBin);
                cachedSingleBand = singleBand;
                first = state.firstDynamicBin;
                end = state.lastDynamicBin;
            }
            for (int bin = first; bin < end; ++bin)
            {
                const auto index = static_cast<std::size_t>(bin);
                const float db = gainsDb[0][index];
                if (db != 0.0f)
                {
                    const float level = gain(db);
                    spectrum[0][index] *= level;
                    spectrum[1][index] *= level;
                }
            }
            return;
        }
        for (int bin = 0; bin < bins; ++bin)
        {
            const auto index = static_cast<std::size_t>(bin);
            auto left = spectrum[0][index];
            auto right = spectrum[1][index];
            if (gainNeeded[0])
                left *= gain(gainsDb[0][index]);
            if (gainNeeded[1])
                right *= gain(gainsDb[1][index]);
            if (gainNeeded[2] || gainNeeded[3])
            {
                auto mid = 0.5f * (left + right);
                auto side = 0.5f * (left - right);
                if (gainNeeded[2])
                    mid *= gain(gainsDb[2][index]);
                if (gainNeeded[3])
                    side *= gain(gainsDb[3][index]);
                left = mid + side;
                right = mid - side;
            }
            spectrum[0][index] = left;
            spectrum[1][index] = right;
        }
    }

    template <typename Operation>
    void forWindowSpans(Operation operation) const noexcept
    {
        operation(0, position, size - position);
        if (position != 0)
            operation(size - position, 0, position);
    }

    void frame(bool finishOnNextBlock) noexcept
    {
        auto& currentPlan = plan();
        const auto publishDisplay = displayEnabled.load(std::memory_order_relaxed);
        if (!anyMask)
        {
            if (publishDisplay)
            {
                for (auto& value : displayedDynamic)
                    value.store(0.0f, std::memory_order_relaxed);
                for (auto& value : displayedPeakChange)
                    value.store(0.0f, std::memory_order_relaxed);
            }
            for (std::size_t channel = 0; channel < 2; ++channel)
                forWindowSpans([&](int offset, int start, int count)
                {
                    for (int i = 0; i < count; ++i)
                    {
                        const float window = currentPlan.window[offset + i];
                        output[channel][start + i] += input[channel][start + i] * window * window * (2.0f / 3.0f);
                    }
                });
            return;
        }
        for (std::size_t bandIndex = 0; bandIndex < bands.size(); ++bandIndex)
            if (bands[bandIndex].enabled && !bands[bandIndex].bypassed && states[bandIndex].curveDirty)
                updateBand(bandIndex);
        for (std::size_t channel = 0; channel < 2; ++channel)
        {
            const auto transformWindow = [&](const auto& samples, auto& transformed)
            {
                forWindowSpans([&](int offset, int start, int count)
                {
                    for (int i = 0; i < count; ++i)
                        fftScratch[offset + i] = samples[start + i] * currentPlan.window[offset + i];
                });
                currentPlan.transform->forward(fftScratch.data(), transformed.data());
            };
            transformWindow(input[channel], spectrum[channel]);
            if (needsKey)
                transformWindow(keyInput[channel], keySpectrum[channel]);
        }
        calculateDetector(spectrum, detectors[0]);
        if (needsKey)
            calculateDetector(keySpectrum, detectors[1]);

        // At this boundary the host already has every sample it requested. The
        // overlap from this frame is first read in the next process call.
        if (finishOnNextBlock)
        {
            // Publish the visual data at the original hop even if the host
            // stops issuing callbacks immediately after this one.
            if (publishDisplay)
                calculateGains(true);
            pendingFrame = publishDisplay ? PendingFrame::overlap : PendingFrame::gainsAndOverlap;
            return;
        }
        calculateGains(publishDisplay);
        overlapFrame();
    }

    void finishPendingFrame() noexcept
    {
        if (pendingFrame == PendingFrame::none)
            return;
        if (pendingFrame == PendingFrame::gainsAndOverlap)
            calculateGains(false);
        overlapFrame();
        pendingFrame = PendingFrame::none;
    }

    template <bool publishPeak>
    int accumulateStereoEnvelope(const Band& band, BandState& state, const Detector& detector,
                                 float densityMargin, float levelThreshold, float& peakChange) noexcept
    {
        namespace simd = hwy::HWY_NAMESPACE;
        const simd::CappedTag<float, 4> tag;
        const int width = static_cast<int>(simd::Lanes(tag));
        const auto zero = simd::Zero(tag);
        const auto floor = simd::Set(tag, 1.0e-12f);
        const auto margin = simd::Set(tag, densityMargin);
        const auto threshold = simd::Set(tag, levelThreshold);
        const auto slope = simd::Set(tag, band.tiltDbPerOctave);
        const auto range = simd::Set(tag, band.rangeDb);
        const auto limit = simd::Abs(range);
        const auto attack = simd::Set(tag, state.attackCoefficient);
        const auto release = simd::Set(tag, state.releaseCoefficient);
        auto peak = zero;
        const auto& octaves = plan().octave;
        int bin = state.firstDynamicBin;
        for (; bin + width <= state.lastDynamicBin; bin += width)
        {
            const auto load = [&](const auto& values) { return simd::LoadU(tag, values.data() + bin); };
            const auto tilt = simd::Mul(slope, load(octaves));
            const auto background = simd::Add(load(detector.backgroundDb[0]), margin);
            const auto contrast = simd::Max(zero, simd::Add(simd::Sub(load(detector.levelDb[0]), background), tilt));
            const auto absolute = simd::Max(zero, simd::Add(simd::Sub(load(detector.peakDb[0]), threshold), tilt));
            const auto activity = simd::Max(simd::Min(contrast, absolute), load(spreadActivity));
            const auto weight = load(state.weight);
            const auto desired = simd::Mul(simd::Min(limit, activity), simd::Abs(weight));
            const auto previous = load(state.envelope);
            const auto coefficient = simd::IfThenElse(simd::Gt(desired, previous), attack, release);
            const auto next = simd::Add(desired, simd::Mul(coefficient, simd::Sub(previous, desired)));
            const auto envelope = simd::IfThenElse(simd::Lt(next, floor), zero, next);
            simd::StoreU(envelope, tag, state.envelope.data() + bin);
            if constexpr (publishPeak)
                peak = simd::Max(peak, envelope);
            const auto signedChange = simd::CopySign(envelope, simd::Mul(range, weight));
            const auto change = simd::Add(load(state.staticDb), signedChange);
            simd::StoreU(simd::Add(load(gainsDb[0]), change), tag, gainsDb[0].data() + bin);
        }
        if constexpr (publishPeak)
            peakChange = simd::ReduceMax(tag, peak);
        return bin;
    }
    void calculateGains(bool publishDisplay) noexcept
    {
        auto& currentPlan = plan();
        if (singleBand >= 0)
        {
            const auto& state = states[static_cast<std::size_t>(singleBand)];
            if (state.firstDynamicBin < state.lastDynamicBin)
                std::fill(gainsDb[0].begin() + state.firstDynamicBin, gainsDb[0].begin() + state.lastDynamicBin, 0.0f);
        }
        else if (allStereo)
            std::fill_n(gainsDb[0].begin(), bins, 0.0f);
        else
            for (std::size_t route = 0; route < gainsDb.size(); ++route)
                if (gainNeeded[route])
                    std::fill_n(gainsDb[route].begin(), bins, 0.0f);
        std::array<float, displayBinCount> displayCurve {};
        const Band* spreadBand = nullptr;
        auto spreadThreshold = 0.0f;
        int powerSource = -1;
        for (std::size_t bandIndex = 0; bandIndex < bands.size(); ++bandIndex)
        {
            const auto& band = bands[bandIndex];
            if (!band.enabled || band.bypassed)
            {
                if (publishDisplay)
                    displayedPeakChange[bandIndex].store(0.0f, std::memory_order_relaxed);
                continue;
            }
            auto& state = states[bandIndex];
            const auto route = static_cast<std::size_t>(band.routing);
            const auto& detector = detectors[band.externalSidechain ? 1 : 0];
            const auto inputRoute = detectorRoute(band);
            const auto maximumChange = std::abs(band.rangeDb);
            const auto sign = band.rangeDb < 0.0f ? -1.0f : 1.0f;
            const auto densityMargin = -12.0f + 11.0f * band.density * band.density * band.density;
            const auto spreadMargin = -12.0f + 11.0f * band.density;
            const auto levelThreshold = band.automaticThreshold ? -72.0f : band.thresholdDb;
            const auto canReuseSpread = spreadBand != nullptr && detectorRoute(*spreadBand) == inputRoute
                && spreadBand->externalSidechain == band.externalSidechain && spreadBand->density == band.density
                && spreadBand->tiltDbPerOctave == band.tiltDbPerOctave && spreadThreshold == levelThreshold;
            const bool regional = SpectralRegions::active(band);
            if (maximumChange > 0.0f && !regional && !canReuseSpread)
            {
                for (int bin = 0; bin < bins; ++bin)
                {
                    const auto index = static_cast<std::size_t>(bin);
                    const auto tilt = band.tiltDbPerOctave * currentPlan.octave[index];
                    const auto contrast = detector.levelDb[inputRoute][index]
                        - detector.spreadBackgroundDb[inputRoute][index] - spreadMargin + tilt;
                    const auto absolute = detector.peakDb[inputRoute][index] - levelThreshold + tilt;
                    const auto activity = std::min(contrast, absolute);
                    spreadActivity[index] = bin == 0 ? activity
                        : std::max(activity, spreadActivity[index - 1] - currentPlan.spreadStep[index]);
                }
                for (int bin = bins - 2; bin >= 0; --bin)
                {
                    const auto index = static_cast<std::size_t>(bin);
                    spreadActivity[index] = std::max(spreadActivity[index],
                        spreadActivity[index + 1] - currentPlan.spreadStep[index + 1]);
                }
                spreadBand = &band;
                spreadThreshold = levelThreshold;
            }
            const auto addStatic = [&](int first, int end, std::size_t lane) {
                auto* destination = gainsDb[lane].data();
                const auto* response = state.staticDb.data();
                for (int bin = first; bin < end; ++bin)
                    destination[bin] += response[bin];
            };
            const auto addShoulders = [&](std::size_t lane) {
                addStatic(state.firstBin, state.firstDynamicBin, lane);
                addStatic(state.lastDynamicBin, state.lastBin, lane);
            };
            if (singleBand < 0)
            {
                addShoulders(route == 0 ? 0 : route - 1);
                if (route == 0 && !allStereo)
                    addShoulders(1);
            }
            auto peakChange = 0.0f;
            int bin = state.firstDynamicBin;
            if (regional)
            {
                const int sourceId = band.externalSidechain ? 5 : static_cast<int>(route);
                if (powerSource != sourceId)
                {
                    const auto& source = band.externalSidechain ? keySpectrum : spectrum;
                    for (int k = 0; k < bins; ++k)
                    {
                        const auto left = source[0][k];
                        const auto right = source[1][k];
                        fftScratch[k] = channelPower(left, right, inputRoute) * currentPlan.powerScale;
                    }
                    fftScratch[0] *= 0.25f;
                    fftScratch[bins - 1] *= 0.25f;
                    powerSource = sourceId;
                }
                const auto applyRegion = [&](int begin, int end, float removal)
                {
                    auto largest = 0.0f;
                    begin = std::max(begin, state.firstDynamicBin);
                    end = std::min(end, state.lastDynamicBin);
                    const auto lane = route == 0 ? 0 : route - 1;
                    if (begin >= end)
                        return 0.0f;
                    if (removal == 0.0f)
                    {
                        if (publishDisplay)
                            std::fill(state.envelope.begin() + begin, state.envelope.begin() + end, 0.0f);
                        if (band.staticGainDb != 0.0f)
                        {
                            addStatic(begin, end, lane);
                            if (route == 0 && !allStereo)
                                addStatic(begin, end, 1);
                        }
                        return 0.0f;
                    }
                    for (int k = begin; k < end; ++k)
                    {
                        const float weight = state.weight[k];
                        const float excursion = -8.685889638f * std::log1p(-std::abs(weight) * removal);
                        const float value = state.staticDb[k] + std::copysign(excursion, sign * weight);
                        gainsDb[lane][k] += value;
                        if (route == 0 && !allStereo)
                            gainsDb[1][k] += value;
                        if (publishDisplay)
                        {
                            state.envelope[k] = excursion;
                            largest = std::max(largest, excursion);
                        }
                    }
                    return largest;
                };
                peakChange = state.regions.update(fftScratch.data(), currentPlan.octave.data(),
                    currentPlan.referenceRelease, state.attackCoefficient, state.releaseCoefficient, applyRegion);
                bin = state.lastDynamicBin;
            }
            else if (allStereo && maximumChange > 0.0f)
                bin = publishDisplay
                    ? accumulateStereoEnvelope<true>(band, state, detector, densityMargin, levelThreshold, peakChange)
                    : accumulateStereoEnvelope<false>(band, state, detector, densityMargin, levelThreshold, peakChange);
            for (; bin < state.lastDynamicBin; ++bin)
            {
                const auto index = static_cast<std::size_t>(bin);
                auto dynamicChange = 0.0f;
                if (maximumChange > 0.0f)
                {
                    const auto contrastThreshold = detector.backgroundDb[inputRoute][index] + densityMargin;
                    const auto tilt = band.tiltDbPerOctave * currentPlan.octave[index];
                    const auto contrastLimit = std::max(0.0f, detector.levelDb[inputRoute][index] - contrastThreshold + tilt);
                    const auto absoluteLimit = std::max(0.0f, detector.peakDb[inputRoute][index] - levelThreshold + tilt);
                    const auto localActivity = std::min(contrastLimit, absoluteLimit);
                    const auto desired = std::min(maximumChange, std::max(localActivity, spreadActivity[index]))
                        * std::abs(state.weight[index]);
                    auto& envelope = state.envelope[index];
                    const auto coefficient = desired > envelope ? state.attackCoefficient : state.releaseCoefficient;
                    envelope = desired + coefficient * (envelope - desired);
                    if (envelope < 1.0e-12f)
                        envelope = 0.0f;
                    if (publishDisplay)
                        peakChange = std::max(peakChange, envelope);
                    dynamicChange = std::copysign(envelope, band.rangeDb * state.weight[index]);
                }
                const auto decibelChange = state.staticDb[index] + dynamicChange;
                if (route == 0)
                {
                    gainsDb[0][index] += decibelChange;
                    if (!allStereo)
                        gainsDb[1][index] += decibelChange;
                }
                else
                    gainsDb[route - 1][index] += decibelChange;
            }
            if (publishDisplay)
                displayedPeakChange[bandIndex].store(sign * peakChange, std::memory_order_relaxed);
            if (publishDisplay && maximumChange > 0.0f)
                for (std::size_t displayIndex = 0; displayIndex < displayBinCount; ++displayIndex)
                {
                    const auto binIndex = static_cast<std::size_t>(currentPlan.displayIndices[displayIndex]);
                    const auto fraction = currentPlan.displayFractions[displayIndex];
                    const auto first = static_cast<std::size_t>(state.firstDynamicBin);
                    const auto last = static_cast<std::size_t>(state.lastDynamicBin);
                    const auto lower = binIndex >= first && binIndex < last
                        ? std::copysign(state.envelope[binIndex], state.weight[binIndex]) : 0.0f;
                    const auto upper = binIndex + 1 >= first && binIndex + 1 < last
                        ? std::copysign(state.envelope[binIndex + 1], state.weight[binIndex + 1]) : 0.0f;
                    const auto envelope = lower * (1.0f - fraction) + upper * fraction;
                    displayCurve[displayIndex] += sign * envelope * (route == 0 ? 1.0f : 0.5f);
                }
        }
        if (publishDisplay)
            for (std::size_t displayIndex = 0; displayIndex < displayBinCount; ++displayIndex)
                displayedDynamic[displayIndex].store(displayCurve[displayIndex], std::memory_order_relaxed);
    }

    void overlapFrame() noexcept
    {
        auto& currentPlan = plan();
        applyGains();
        for (std::size_t channel = 0; channel < 2; ++channel)
        {
            currentPlan.transform->backward(spectrum[channel].data(), fftScratch.data());
            forWindowSpans([&](int offset, int start, int count)
            {
                for (int i = 0; i < count; ++i)
                    output[channel][start + i] += fftScratch[offset + i] * currentPlan.window[offset + i]
                        * currentPlan.synthesisScale;
            });
        }
    }
};

SpectralDynamics::SpectralDynamics() : implementation(std::make_unique<Implementation>()) {}
SpectralDynamics::~SpectralDynamics() = default;

void SpectralDynamics::prepare(double sampleRate, int maximumBlockSize)
{
    static_cast<void>(maximumBlockSize);
    auto& engine = *implementation;
    const double rateHz = spectralSampleRate(sampleRate);
    if (engine.size > 0 && engine.sampleRate == rateHz)
    {
        // The plans and band curves depend on the clock, independent of the host block size.
        engine.reset();
        return;
    }
    engine.sampleRate = rateHz;
    engine.shelves.prepare(rateHz);
    auto baseOrder = 10;
    for (auto rate = engine.sampleRate; rate > 48000.0; rate *= 0.5)
        ++baseOrder;
    const auto maximumSize = 1 << (baseOrder + 2);
    const auto maximumBins = maximumSize / 2 + 1;
    for (auto* bank : { &engine.input, &engine.keyInput, &engine.output })
        for (auto& values : *bank)
            values.resize(static_cast<std::size_t>(maximumSize));
    for (auto& values : engine.dry)
        values.resize(static_cast<std::size_t>(maximumSize));
    for (auto* bank : { &engine.spectrum, &engine.keySpectrum })
        for (auto& values : *bank)
            values.resize(static_cast<std::size_t>(maximumBins));
    for (auto& values : engine.gainsDb)
        values.resize(static_cast<std::size_t>(maximumBins));
    for (auto& detector : engine.detectors)
        for (auto* bank : { &detector.levelDb, &detector.peakDb, &detector.backgroundDb, &detector.spreadBackgroundDb })
            for (auto& values : *bank)
                values.resize(static_cast<std::size_t>(maximumBins));
    for (auto& state : engine.states)
    {
        state.weight.resize(static_cast<std::size_t>(maximumBins));
        state.staticDb.resize(static_cast<std::size_t>(maximumBins));
        state.rawStaticDb.resize(static_cast<std::size_t>(maximumBins));
        state.envelope.resize(static_cast<std::size_t>(maximumBins));
    }
    engine.singleBandStaticGain.resize(static_cast<std::size_t>(maximumBins));
    engine.fftScratch.resize(static_cast<std::size_t>(maximumSize));
    engine.spreadActivity.resize(static_cast<std::size_t>(maximumBins));
    engine.prefix.resize(static_cast<std::size_t>(maximumBins + 1));
    for (std::size_t resolutionIndex = 0; resolutionIndex < engine.plans.size(); ++resolutionIndex)
    {
        auto& plan = engine.plans[resolutionIndex];
        const auto order = baseOrder + static_cast<int>(resolutionIndex);
        plan.size = 1 << order;
        const float fftSize = static_cast<float>(plan.size);
        plan.powerScale = 16.0f / (fftSize * fftSize);
        plan.referenceRelease = static_cast<float>(std::exp(-std::numbers::ln10 * (plan.size / 4)
                                                            / (engine.sampleRate * 10.0)));
        plan.transform = std::make_unique<zldsp::fft::RFFT<float>>(static_cast<std::size_t>(order));
        plan.window.resize(static_cast<std::size_t>(plan.size));
        const auto binCount = static_cast<std::size_t>(plan.size / 2 + 1);
        plan.octave.resize(binCount);
        plan.spreadStep.resize(binCount);
        for (int sample = 0; sample < plan.size; ++sample)
            plan.window[static_cast<std::size_t>(sample)] = static_cast<float>(0.5 - 0.5
                * std::cos(2.0 * std::numbers::pi * static_cast<double>(sample) / plan.size));
        for (std::size_t bin = 0; bin < binCount; ++bin)
        {
            const auto frequency = std::max(10.0, static_cast<double>(bin) * engine.sampleRate / plan.size);
            plan.octave[bin] = static_cast<float>(std::log2(frequency / 1000.0));
            const auto binFrequency = static_cast<double>(bin) * engine.sampleRate / plan.size;
            const auto previousFrequency = static_cast<double>(bin == 0 ? 0 : bin - 1) * engine.sampleRate / plan.size;
            plan.spreadStep[bin] = static_cast<float>(440.0
                * (std::sqrt(binFrequency / 1000.0) - std::sqrt(previousFrequency / 1000.0)));
        }
        for (std::size_t displayIndex = 0; displayIndex < displayBinCount; ++displayIndex)
        {
            const auto binPosition = static_cast<double>(displayFrequency(displayIndex, engine.sampleRate))
                * plan.size / engine.sampleRate;
            const auto binIndex = std::clamp(static_cast<int>(binPosition), 0, static_cast<int>(binCount) - 2);
            plan.displayIndices[displayIndex] = binIndex;
            plan.displayFractions[displayIndex] = static_cast<float>(std::clamp(binPosition - binIndex, 0.0, 1.0));
        }
        std::fill(engine.fftScratch.begin(), engine.fftScratch.end(), 0.0f);
        engine.fftScratch[0] = 1.0f;
        plan.transform->forward(engine.fftScratch.data(), engine.spectrum[0].data());
        plan.transform->backward(engine.spectrum[0].data(), engine.fftScratch.data());
        plan.synthesisScale = (2.0f / 3.0f) / engine.fftScratch[0];
    }
    engine.size = engine.plan().size;
    engine.bins = engine.size / 2 + 1;
    engine.prepareBandCurves();
    engine.refreshUsage();
    engine.shelves.configure(engine.bands, engine.resolution);
    engine.reset();
}

void SpectralDynamics::reset() noexcept { implementation->reset(); }

void SpectralDynamics::setBands(const std::array<Band, bandCount>& bands) noexcept
{
    auto& engine = *implementation;
    const auto wasEnabled = engine.enabled;
    for (std::size_t bandIndex = 0; bandIndex < bandCount; ++bandIndex)
    {
        const auto next = sanitize(bands[bandIndex]);
        if (next == engine.bands[bandIndex])
            continue;
        engine.finishPendingFrame();
        const auto& previous = engine.bands[bandIndex];
        const auto clearEnvelope = previous.enabled != next.enabled || previous.bypassed != next.bypassed
            || previous.routing != next.routing || previous.externalSidechain != next.externalSidechain;
        const auto updateStatic = previous.frequencyHz != next.frequencyHz || previous.q != next.q
            || previous.shape != next.shape || previous.order != next.order || previous.staticGainDb != next.staticGainDb
            || (!previous.enabled && next.enabled);
        const bool regionChange = SpectralRegions::active(previous) != SpectralRegions::active(next)
            || (SpectralRegions::active(next) && (previous.density != next.density
                                                  || previous.tiltDbPerOctave != next.tiltDbPerOctave));
        const auto updateShape = updateStatic || previous.rangeDb != next.rangeDb || regionChange;
        const auto updateTiming = previous.attackMs != next.attackMs || previous.releaseMs != next.releaseMs;
        if (previous.thresholdDb != next.thresholdDb && !next.automaticThreshold && SpectralRegions::active(next))
            engine.states[bandIndex].regions.setThreshold(next.thresholdDb);
        engine.bands[bandIndex] = next;
        if (clearEnvelope)
        {
            std::fill(engine.states[bandIndex].envelope.begin(), engine.states[bandIndex].envelope.end(), 0.0f);
            engine.states[bandIndex].regions.reset();
        }
        if (updateShape)
        {
            engine.states[bandIndex].curveDirty = true;
            engine.states[bandIndex].staticDirty = engine.states[bandIndex].staticDirty || updateStatic;
        }
        else if (updateTiming)
            engine.updateTiming(bandIndex);
    }
    engine.refreshUsage();
    const bool changedProcessor = engine.shelves.configure(engine.bands, engine.resolution);
    if (wasEnabled != engine.enabled || changedProcessor)
        engine.reset();
}

void SpectralDynamics::setResolution(Resolution resolution) noexcept
{
    auto& engine = *implementation;
    resolution = static_cast<Resolution>(std::clamp(static_cast<int>(resolution), 0, 2));
    if (resolution == engine.resolution)
        return;
    engine.resolution = resolution;
    engine.size = engine.plan().size;
    engine.bins = engine.size / 2 + 1;
    engine.prepareBandCurves();
    engine.shelves.configure(engine.bands, engine.resolution);
    engine.reset();
}

void SpectralDynamics::process(double* const main[2], const double* const sidechain[2],
                               int channels, int samples, bool bypass) noexcept
{
    processWithKey(main, sidechain, channels, samples, bypass);
}

void SpectralDynamics::processWithFloatKey(double* const main[2], const float* const sidechain[2],
                                          int channels, int samples, bool bypass) noexcept
{
    processWithKey(main, sidechain, channels, samples, bypass);
}

template <typename KeySample>
void SpectralDynamics::processWithKey(double* const main[2], const KeySample* const sidechain[2],
                                      int channels, int samples, bool bypass) noexcept
{
    auto& engine = *implementation;
    if (!engine.enabled || engine.size == 0 || samples <= 0 || channels < 1 || main == nullptr || main[0] == nullptr)
        return;
    engine.finishPendingFrame();
    channels = std::clamp(channels, 1, 2);
    if (channels == 2 && main[1] == nullptr)
        channels = 1;
    if (engine.shelves.delay() > 0)
    {
        engine.shelves.process(main, sidechain, channels, samples, bypass);
        if (engine.displayEnabled.load(std::memory_order_relaxed))
        {
            std::array<float, displayBinCount> curve;
            std::array<float, bandCount> peaks;
            if (engine.shelves.readDisplay(curve, peaks))
            {
                for (std::size_t i = 0; i < curve.size(); ++i) engine.displayedDynamic[i].store(curve[i], std::memory_order_relaxed);
                for (std::size_t i = 0; i < peaks.size(); ++i) engine.displayedPeakChange[i].store(peaks[i], std::memory_order_relaxed);
            }
        }
        return;
    }
    const auto mask = engine.size - 1;
    // When the host period is very short, both parts would individually
    // exceed its deadline. Keep that hop in one callback.
    const bool splitAtBlockEnd = engine.allStereo && !engine.needsKey
        && engine.size >= 16384 && samples >= engine.size / 64;
    // Process contiguous stereo spans between analysis frames when the detector uses the
    // main signal. Overlapping output planes retain the sample order of the loop below.
    const auto endsBeforeOrAt = std::less_equal<const double*>{};
    if (channels == 2 && !engine.needsKey
        && (endsBeforeOrAt(main[0] + samples, main[1]) || endsBeforeOrAt(main[1] + samples, main[0])))
    {
        const int hop = engine.size / 4;
        const bool readDry = bypass || !engine.anyMask;
        for (int offset = 0; offset < samples;)
        {
            const int count = std::min({samples - offset, hop - engine.hopPosition, engine.size - engine.position});
            for (int channel = 0; channel < 2; ++channel)
            {
                auto* audio = main[channel] + offset;
                auto* input = engine.input[channel].data() + engine.position;
                auto* output = engine.output[channel].data() + engine.position;
                auto* dry = engine.dry[channel].data() + engine.position;
                for (int i = 0; i < count; ++i)
                {
                    const auto cleaned = std::isfinite(audio[i]) ? std::clamp(audio[i], -1.e10, 1.e10) : 0.;
                    audio[i] = readDry ? dry[i] : static_cast<double>(output[i]);
                    input[i] = static_cast<float>(cleaned);
                    dry[i] = cleaned;
                }
                std::fill_n(output, count, 0.f);
            }
            engine.position = (engine.position + count) & mask;
            offset += count;
            engine.hopPosition += count;
            if (engine.hopPosition == hop)
            {
                engine.hopPosition = 0;
                engine.frame(splitAtBlockEnd && offset == samples);
            }
        }
        return;
    }
    for (int sample = 0; sample < samples; ++sample)
    {
        const auto position = static_cast<std::size_t>(engine.position);
        const std::array<double, 2> inputValues { main[0][sample], main[channels == 2 ? 1 : 0][sample] };
        for (int channel = 0; channel < 2; ++channel)
        {
            const auto channelIndex = static_cast<std::size_t>(channel);
            const auto inputValue = inputValues[channelIndex];
            const auto safeInput = std::isfinite(inputValue) ? std::clamp(inputValue, -1.0e10, 1.0e10) : 0.0;
            const auto delayed = engine.dry[channelIndex][position];
            engine.dry[channelIndex][position] = safeInput;
            engine.input[channelIndex][position] = static_cast<float>(safeInput);
            if (engine.needsKey)
            {
                auto keyValue = 0.0;
                if (sidechain != nullptr && sidechain[channel < channels ? channel : 0] != nullptr)
                    keyValue = sidechain[channel < channels ? channel : 0][sample];
                engine.keyInput[channelIndex][position] = static_cast<float>(std::isfinite(keyValue)
                    ? std::clamp(keyValue, -1.0e10, 1.0e10) : 0.0);
            }
            if (channel < channels)
                main[channel][sample] = bypass || !engine.anyMask ? delayed
                    : static_cast<double>(engine.output[channelIndex][position]);
            engine.output[channelIndex][position] = 0.0f;
        }
        engine.position = (engine.position + 1) & mask;
        if (++engine.hopPosition == engine.size / 4)
        {
            engine.hopPosition = 0;
            engine.frame(splitAtBlockEnd && sample + 1 == samples);
        }
    }
}

int SpectralDynamics::latencySamples() const noexcept
{
    if (const auto delay = implementation->shelves.delay(); delay > 0) return delay;
    return implementation->enabled ? implementation->size : 0;
}

int SpectralDynamics::fftSize() const noexcept { return implementation->size; }
int SpectralDynamics::maximumFftSize() const noexcept { return implementation->plans.back().size; }
int SpectralDynamics::maximumLatency() const noexcept { return std::max(maximumFftSize(), implementation->shelves.maximumDelay()); }
bool SpectralDynamics::isEnabled() const noexcept { return implementation->enabled; }
bool SpectralDynamics::needsExternalKey() const noexcept { return implementation->needsKey; }

void SpectralDynamics::setDisplayEnabled(bool enabled) noexcept
{
    implementation->displayEnabled.store(enabled, std::memory_order_relaxed);
}

void SpectralDynamics::copyDisplay(std::array<float, displayBinCount>& dynamicDb,
                                   std::array<float, bandCount>& bandPeakChangeDb) const noexcept
{
    for (std::size_t index = 0; index < displayBinCount; ++index)
        dynamicDb[index] = implementation->displayedDynamic[index].load(std::memory_order_relaxed);
    for (std::size_t index = 0; index < bandCount; ++index)
        bandPeakChangeDb[index] = implementation->displayedPeakChange[index].load(std::memory_order_relaxed);
}

float SpectralDynamics::displayFrequency(std::size_t index, double sampleRate) noexcept
{
    const auto rate = spectralSampleRate(sampleRate);
    const auto upper = std::min(30000.0, rate * 0.5);
    const auto position = static_cast<double>(std::min(index, displayBinCount - 1))
        / static_cast<double>(displayBinCount - 1);
    return static_cast<float>(10.0 * std::pow(upper / 10.0, position));
}

void SpectralDynamics::calculateStaticResponse(const Band& band, double sampleRate,
                                               const float* frequencies, float* decibelValues, int count) noexcept
{
    if (frequencies == nullptr || decibelValues == nullptr || count <= 0)
        return;
    const auto cleanBand = sanitize(band);
    const auto rate = spectralSampleRate(sampleRate);
    const auto fill = [&](const auto& curve)
    {
        for (int index = 0; index < count; ++index)
        {
            const auto frequency = bounded(frequencies[index], 0.0f, static_cast<float>(rate * 0.5), 0.0f);
            decibelValues[index] = std::clamp(curve.at(frequency), -36.0f, 36.0f);
        }
    };
    withMagnitude(cleanBand, fill);
}

void SpectralDynamics::calculateDesignCurves(const Band& band, const float* frequencies,
                                            float* staticDb, float* drivenDb, int count) noexcept
{
    if (count <= 0 || frequencies == nullptr || staticDb == nullptr || drivenDb == nullptr)
        return;
    const auto clean = sanitize(band);
    auto target = clean;
    target.staticGainDb += clean.rangeDb;
    const auto evaluate = [&](const auto& settings, float* values)
    {
        withMagnitude(settings, [&](const auto& shape)
        {
            for (int i = 0; i < count; ++i)
                values[i] = shape.at(std::max(0.0f, frequencies[i]));
        });
    };
    evaluate(clean, staticDb);
    if (std::abs(clean.rangeDb) < 1.0e-6f)
        std::fill_n(drivenDb, count, 0.0f);
    else
    {
        evaluate(target, drivenDb);
        if (clean.shape == Shape::Bell)
            adi_q::spectral_internal::reductionWeights<false>(drivenDb, staticDb, count, clean.rangeDb);
        else
            adi_q::spectral_internal::reductionWeights<true>(drivenDb, staticDb, count, clean.rangeDb);
    }
    const auto upperRatio = dynamicUpperRatio(clean);
    const auto lower = clean.shape == Shape::LowShelf ? 0.0 : clean.frequencyHz / upperRatio;
    const auto upper = clean.shape == Shape::HighShelf ? std::numeric_limits<double>::infinity() : clean.frequencyHz * upperRatio;
    for (int i = 0; i < count; ++i)
    {
        staticDb[i] = std::clamp(staticDb[i], -36.0f, 36.0f);
        const auto weight = frequencies[i] >= lower && frequencies[i] < upper ? drivenDb[i] : 0.0f;
        drivenDb[i] = staticDb[i] + weight * clean.rangeDb;
    }
}
