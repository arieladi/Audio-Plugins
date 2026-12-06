#include "ResonanceEngine.h"
#include "ContrastKernels.h"
#include "DetectorEnvelope.h"
#include "DetectorKernels.h"
#include "EngineFftPlan.h"
#include "EnvelopeCoefficients.h"
#include "FastMath.h"
#include "FrequencyCoefficients.h"
#include "GainMapping.h"
#include "RealFftPlan.h"
#include "SensitivityCurve.h"
#include "SpectralKernels.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <new>
#include <vector>

namespace still
{
namespace
{
constexpr float pi = 3.14159265358979323846f;

float safeInput(float value) noexcept
{
    return std::isfinite(value) ? std::clamp(value, -1000000.0f, 1000000.0f) : 0.0f;
}
}

namespace
{
template <typename T>
struct CacheAlignedAllocator
{
    using value_type = T;
    CacheAlignedAllocator() = default;
    template <typename U> CacheAlignedAllocator(const CacheAlignedAllocator<U>&) noexcept {}

    T* allocate(std::size_t count)
    {
        if (count > static_cast<std::size_t>(-1) / sizeof(T)) throw std::bad_array_new_length();
        return static_cast<T*>(::operator new(count * sizeof(T), std::align_val_t { 64 }));
    }
    void deallocate(T* address, std::size_t) noexcept
    {
        ::operator delete(address, std::align_val_t { 64 });
    }
    template <typename U> bool operator==(const CacheAlignedAllocator<U>&) const noexcept { return true; }
};

template <typename T>
using AlignedBuffer = std::vector<T, CacheAlignedAllocator<T>>;

// The exponent's frequency coordinate is a dyadic fraction. All instance
// rates and transform sizes can therefore address the same immutable grid.
struct ContrastGrid
{
    static constexpr int intervals = ResonanceEngine::maximumFrameSize * 4;
    std::array<double, intervals + 1> value {};
    ContrastGrid() noexcept
    {
        for (int bin = 0; bin <= intervals; ++bin)
        {
            const auto fraction = static_cast<double>(bin) / intervals;
            value[static_cast<size_t>(bin)] = 0.8 * std::log10(std::pow(10.0, 0.625)
                + fraction * (10.0 - std::pow(10.0, 0.625)));
        }
    }
};

const ContrastGrid& sharedContrastGrid()
{
    static const ContrastGrid grid;
    return grid;
}
}

struct ResonanceEngine::SpectralStorage
{
    static_assert(maximumTransformSize == RealFftPlan::maximumSize);
    EngineFftPlan fft;
    AlignedBuffer<float> fftWorkspace;
    AlignedBuffer<float> fftScratch;
    SensitivityCurve sensitivityCurve;
    AlignedBuffer<float> window;
    std::array<AlignedBuffer<float>, 2> inputRing;
    std::array<AlignedBuffer<float>, 2> detectorRing;
    std::array<AlignedBuffer<float>, 2> outputRing;
    AlignedBuffer<float> normalizationRing;
    std::array<AlignedBuffer<std::complex<float>>, 2> spectra;
    std::array<AlignedBuffer<std::complex<float>>, 2> detectorSpectra;
    AlignedBuffer<std::complex<float>> minimumPhase;
    AlignedBuffer<float> minimumPhaseTime;
    AlignedBuffer<float> minimumPhaseTapers;
    AlignedBuffer<float> attackSteps;
    AlignedBuffer<float> releaseSteps;
    AlignedBuffer<float> magnitudeScratch;
    std::array<AlignedBuffer<float>, 4> targetReduction;
    std::array<AlignedBuffer<float>, 2> contrastStates;
    std::array<AlignedBuffer<float>, 2> detectorMagnitudes;
    std::array<AlignedBuffer<float>, 2> responsePowers;
    std::array<AlignedBuffer<float>, 2> sensitivity;
    std::array<AlignedBuffer<float>, 7> pendingBandResponses;
    AlignedBuffer<float> frequencyFeedback;
    AlignedBuffer<float> baselineFeedback;
    AlignedBuffer<float> frequencyWeights;
    AlignedBuffer<float> contrastExponents;
    const ContrastGrid& contrastGrid = sharedContrastGrid();
    EnvelopeCoefficients::Preparation pendingEnvelope {};
    int envelopeTableSize = 0;
    int nextEnvelopeBin = 0;
    int nextWeightBin = 0;

    explicit SpectralStorage(int preparedTransform)
        : fft(false, preparedTransform),
          fftWorkspace(preparedTransform),
          fftScratch(preparedTransform),
          window(preparedTransform / 8),
          normalizationRing(preparedTransform),
          minimumPhase(preparedTransform / 2 + 1),
          minimumPhaseTime(preparedTransform),
          minimumPhaseTapers(preparedTransform - fftSize),
          attackSteps(preparedTransform / 2 + 1),
          releaseSteps(preparedTransform / 2 + 1),
          magnitudeScratch(preparedTransform / 2 + 1),
          frequencyFeedback(preparedTransform / 2 + 1),
          baselineFeedback(preparedTransform / 2 + 1),
          frequencyWeights(preparedTransform / 2 + 1),
          contrastExponents(preparedTransform / 2 + 1)
    {
        for (auto& channel : inputRing) channel.resize(preparedTransform / 8);
        for (auto& channel : detectorRing) channel.resize(preparedTransform / 8);
        for (auto& channel : outputRing) channel.resize(preparedTransform);
        const auto realSpectrumBins = static_cast<size_t>(preparedTransform / 2 + 1);
        for (auto& channel : spectra) channel.resize(realSpectrumBins);
        for (auto& channel : detectorSpectra) channel.resize(realSpectrumBins);
        for (auto& channel : targetReduction) channel.resize(preparedTransform / 2 + 1);
        for (auto& channel : contrastStates) channel.resize(preparedTransform / 2 + 1);
        for (auto& channel : detectorMagnitudes) channel.resize(preparedTransform / 2 + 1);
        for (auto& channel : responsePowers) channel.resize(preparedTransform / 2 + 1);
        for (auto& channel : sensitivity) channel.resize(preparedTransform / 2 + 1);
        for (auto& channel : pendingBandResponses) channel.resize(preparedTransform / 2 + 1);
        for (int size = fftSize * 2; size <= preparedTransform; size *= 2)
            for (int index = 0; index < size / 2; ++index)
                minimumPhaseTapers[static_cast<size_t>(size / 2 - fftSize + index)]
                    = 0.5f + 0.5f * std::cos(2.0f * pi * static_cast<float>(index) / static_cast<float>(size));
    }
};

ResonanceEngine::ResonanceEngine() { prepare(sampleRate); }
ResonanceEngine::~ResonanceEngine() = default;

void ResonanceEngine::prepare(double newSampleRate)
{
    prepare(newSampleRate, Parameters {});
}

void ResonanceEngine::prepare(double newSampleRate, const Parameters& initialSettings)
{
    sampleRate = std::max(44100.0, std::isfinite(newSampleRate) ? newSampleRate : 44100.0);
    frameSize = fftSize;
    while (frameSize < maximumFrameSize && sampleRate >= 44100.0 * (2.0 * frameSize / fftSize))
        frameSize *= 2;
    const int largestTransform = frameSize * 8;
    if (outputRingMask != largestTransform - 1)
    {
        spectral = std::make_unique<SpectralStorage>(largestTransform);
        outputRingMask = largestTransform - 1;
    }
    spectral->nextWeightBin = 0;
    transformSize = frameSize * 2;
    activeBinCount = transformSize / 2 + 1;
    windowSum = 0.0f;
    for (int index = 0; index < frameSize; ++index)
    {
        const auto value = 0.5f - 0.5f * std::cos(2.0f * pi * static_cast<float>(index) / frameSize);
        spectral->window[static_cast<size_t>(index)] = value;
        windowSum += value;
    }
    updateDisplayBins();
    reset();
    setGeometry(initialSettings.oversampling, initialSettings.resolution, false);
    // These tables depend on controls and geometry, not on the first samples.
    // Build the starting pair during activation, before the callback deadline.
    updateEnvelopeCoefficients(initialSettings);
    advanceCoefficientTables(1, 1);
}

void ResonanceEngine::updateDisplayBins() noexcept
{
    for (int index = 0; index < displaySize; ++index)
    {
        const auto lowerFrequency = 20.0 * std::pow(1000.0, (index - 0.5) / (displaySize - 1));
        const auto upperFrequency = 20.0 * std::pow(1000.0, (index + 0.5) / (displaySize - 1));
        auto firstBin = index == 0 ? 0 : static_cast<int>(std::ceil(lowerFrequency * transformSize / sampleRate));
        auto lastBin = index == displaySize - 1 ? static_cast<int>(std::round(20000.0 * transformSize / sampleRate))
                                              : static_cast<int>(std::ceil(upperFrequency * transformSize / sampleRate)) - 1;
        if (firstBin > lastBin)
        {
            const auto centreFrequency = 20.0 * std::pow(1000.0, static_cast<double>(index) / (displaySize - 1));
            firstBin = lastBin = static_cast<int>(std::round(centreFrequency * transformSize / sampleRate));
        }
        displayFirstBin[static_cast<size_t>(index)] = std::clamp(firstBin, 0, activeBinCount - 1);
        displayLastBin[static_cast<size_t>(index)] = std::clamp(lastBin, 0, activeBinCount - 1);
    }
}

void ResonanceEngine::setGeometry(int oversampling, int resolution, bool midSide) noexcept
{
    const auto newSize = (frameSize * 2) << std::clamp(oversampling, 0, 2);
    const auto newResolution = std::clamp(resolution, 0, 3);
    if (newSize == transformSize && newResolution == activeResolution && midSide == previousMidSide) return;
    if (newSize != transformSize) spectral->nextWeightBin = 0;
    const auto remaining = sensitivityBinsRemaining;
    transformSize = newSize;
    activeBinCount = newSize / 2 + 1;
    activeResolution = newResolution;
    reset();
    sensitivityBinsRemaining = std::min(remaining, activeBinCount);
    previousMidSide = midSide;
    updateDisplayBins();
}

void ResonanceEngine::resetAnalysis() noexcept
{
    weightingInitialized = false;
    sensitivityDirty = true;
    previousSharpness = -1.0f;
    exponentInitialized = false;
    controlsInitialized = false;
    controlScheduler.clearPending();
    for (auto& channel : spectral->contrastStates) std::fill_n(channel.begin(), activeBinCount, 0.0f);
    for (auto& channel : spectral->detectorMagnitudes) std::fill_n(channel.begin(), activeBinCount, 0.0f);
    for (auto& channel : spectral->sensitivity) std::fill_n(channel.begin(), activeBinCount, 0.0f);
    for (auto& band : spectral->pendingBandResponses) std::fill_n(band.begin(), activeBinCount, 0.0f);
}

void ResonanceEngine::reset() noexcept
{
    ringPosition = 0;
    outputPosition = 0;
    hopPosition = 0;
    parametersInitialized = false;
    sensitivityBinsRemaining = 0;
    previousMidSide = false;
    resetAnalysis();
    std::fill(spectral->normalizationRing.begin(), spectral->normalizationRing.end(), 0.0f);
    for (auto& channel : spectral->detectorRing) std::fill(channel.begin(), channel.end(), 0.0f);
    for (auto& channel : spectral->inputRing)
        std::fill(channel.begin(), channel.end(), 0.0f);
    for (auto& channel : spectral->outputRing)
        std::fill(channel.begin(), channel.end(), 0.0f);
    for (auto& value : displaySpectrum)
        value.store(-120.0f, std::memory_order_relaxed);
    for (auto& value : displayReduction)
        value.store(0.0f, std::memory_order_relaxed);
    outputPeak.store(0.0f, std::memory_order_relaxed);
    maximumReduction.store(0.0f, std::memory_order_relaxed);
}

float ResonanceEngine::sensitivityAt(float frequency, const Parameters& parameters, int channel, double curveSampleRate) noexcept
{
    const SensitivityCurve curve(parameters, curveSampleRate);
    return std::clamp(20.0f * std::log10(std::max(0.000001f, curve.responseAt(frequency, channel))), -120.0f, 48.0f);
}

void ResonanceEngine::updateEnvelopeCoefficients(const Parameters& parameters) noexcept
{
    const auto next = EnvelopeCoefficients::prepare(parameters.attack, parameters.release, sampleRate,
        frameSize, parameters.resolution, activeBinCount, parameters.hard);
    if (spectral->envelopeTableSize == activeBinCount && spectral->pendingEnvelope.matches(next)) return;
    spectral->envelopeTableSize = activeBinCount;
    spectral->pendingEnvelope = next;
    spectral->nextEnvelopeBin = 0;
}

void ResonanceEngine::advanceCoefficientTables(int frames, int framesUntilHop) noexcept
{
    // Only the next transform reads the poles. Complete a proportional share of
    // the pending table on each callback, with the original coefficients in place
    // on the exact sample of that transform.
    if (frames <= 0 || (spectral->nextWeightBin == activeBinCount && spectral->nextEnvelopeBin == activeBinCount)) return;
    const auto available = std::min(frames, framesUntilHop);
    const auto nextBoundary = [available, framesUntilHop, this](int cursor) noexcept
    {
        const auto remaining = static_cast<std::int64_t>(activeBinCount - cursor);
        return cursor + static_cast<int>((remaining * available + framesUntilHop - 1) / framesUntilHop);
    };
    if (spectral->nextWeightBin < activeBinCount)
    {
        const auto weightEnd = nextBoundary(spectral->nextWeightBin);
        const auto pivot = (2000.0 / (sampleRate * 0.5)) * activeBinCount;
        for (int bin = spectral->nextWeightBin; bin < weightEnd; ++bin)
        {
            const auto ratio = bin / pivot;
            spectral->frequencyWeights[static_cast<size_t>(bin)] =
                static_cast<float>(std::pow(ratio / (1.0 + ratio / std::exp(2.0723267)), 0.87));
        }
        spectral->nextWeightBin = weightEnd;
    }
    const auto end = nextBoundary(spectral->nextEnvelopeBin);
    for (int bin = spectral->nextEnvelopeBin; bin < end; ++bin)
    {
        const auto position = static_cast<size_t>(bin);
        const auto coefficients = EnvelopeCoefficients::atBin(spectral->pendingEnvelope, bin);
        spectral->attackSteps[position] = coefficients.attack.complement;
        spectral->releaseSteps[position] = coefficients.release.complement;
    }
    spectral->nextEnvelopeBin = end;
}

void ResonanceEngine::updateScheduledControls(const Parameters& parameters) noexcept
{
    if (!controlsInitialized)
    {
        scheduledControls = parameters;
        controlsInitialized = true;
        controlScheduler.clearPending();
        updateEnvelopeCoefficients(parameters);
    }
    else
    {
        if (parameters.depth != previousControls.depth) controlScheduler.markDepth();
        if (parameters.sharpness != previousControls.sharpness || parameters.selectivity != previousControls.selectivity)
            controlScheduler.markShape();
        if (parameters.attack != previousControls.attack) controlScheduler.markAttack();
        if (parameters.release != previousControls.release) controlScheduler.markRelease();
    }
    previousControls = parameters;
}

void ResonanceEngine::serviceControlUpdates(const Parameters& parameters) noexcept
{
    const auto update = controlScheduler.advance(parameters.resolution);
    if (update == ControlUpdateScheduler::Update::shape)
    {
        scheduledControls.sharpness = parameters.sharpness;
        scheduledControls.selectivity = parameters.selectivity;
    }
    else if (update == ControlUpdateScheduler::Update::envelope)
    {
        updateEnvelopeCoefficients(parameters);
    }
}

void ResonanceEngine::processFrame(int channelCount, const Parameters& parameters, bool updateDisplay) noexcept
{
    const auto& window = spectral->window;
    const auto& inputRing = spectral->inputRing;
    const auto& detectorRing = spectral->detectorRing;
    auto& spectra = spectral->spectra;
    auto& detectorSpectra = spectral->detectorSpectra;
    auto& magnitudes = spectral->magnitudeScratch;
    auto& targetReduction = spectral->targetReduction;
    auto& contrastStates = spectral->contrastStates;
    auto& sensitivity = spectral->sensitivity;
    const auto makeWindow = [&](float* frame, const float* ring)
    {
        const int first = frameSize - ringPosition;
        for (int i = 0; i < first; ++i)
            frame[i] = ring[ringPosition + i] * window[static_cast<size_t>(i)];
        for (int i = 0; i < ringPosition; ++i)
            frame[first + i] = ring[i] * window[static_cast<size_t>(first + i)];
    };
    std::array<bool, 2> matchingDetectorFrames {};
    for (int channel = 0; channel < channelCount; ++channel)
    {
        auto* inputFrame = spectral->minimumPhaseTime.data();
        const auto* inputSamples = inputRing[static_cast<size_t>(channel)].data();
        const auto* detectorSamples = detectorRing[static_cast<size_t>(channel)].data();
        const auto frameBytes = static_cast<size_t>(frameSize) * sizeof(float);
        makeWindow(inputFrame, inputSamples);
        spectral->fft.forwardPadded(inputFrame, frameSize, spectra[static_cast<size_t>(channel)].data(), transformSize,
            spectral->fftWorkspace.data(), spectral->fftScratch.data());
        bool identicalInput = std::memcmp(inputSamples, detectorSamples, frameBytes) == 0;
        if (!identicalInput)
        {
            auto* detectorFrame = spectral->fftWorkspace.data();
            makeWindow(detectorFrame, detectorSamples);
            identicalInput = std::memcmp(inputFrame, detectorFrame, frameBytes) == 0;
            if (!identicalInput)
                spectral->fft.forwardPadded(detectorFrame, frameSize, detectorSpectra[static_cast<size_t>(channel)].data(),
                    transformSize, detectorFrame, spectral->fftScratch.data());
        }
        matchingDetectorFrames[static_cast<size_t>(channel)] = identicalInput;
    }
    const auto sharedDetectorSpectra = matchingDetectorFrames[0] && (channelCount == 1 || matchingDetectorFrames[1]);
    if (!sharedDetectorSpectra)
        for (int channel = 0; channel < channelCount; ++channel)
            if (matchingDetectorFrames[static_cast<size_t>(channel)])
                std::copy_n(spectra[static_cast<size_t>(channel)].begin(), activeBinCount,
                    detectorSpectra[static_cast<size_t>(channel)].begin());
    auto& activeDetectorSpectra = sharedDetectorSpectra ? spectra : detectorSpectra;
    const auto midSide = parameters.stereoMode == 1 && channelCount == 2;
    if (midSide)
    {
        SpectralKernels::encodeMidSide(spectra[0].data(), spectra[1].data(), activeBinCount);
        if (!sharedDetectorSpectra)
            SpectralKernels::encodeMidSide(detectorSpectra[0].data(), detectorSpectra[1].data(), activeBinCount);
    }
    const auto detectorEnvelope = DetectorEnvelope::prepare(sampleRate, frameSize, parameters.resolution);
    const auto sharpness = std::clamp(scheduledControls.sharpness, 0.0f, 10.0f);
    const auto filterSelectivity = std::clamp(scheduledControls.selectivity, 0.0f, 10.0f) * 0.1f;
    const auto selectivity = std::clamp(parameters.selectivity, 0.0f, 10.0f) * 0.1f;
    const auto minimumMagnitudeRatio = GainMapping::toLinear(30.0f * selectivity - 90.0f);
    std::array<float, displaySize> plottedMagnitudes;
    if (updateDisplay) plottedMagnitudes.fill(0.0f);
    for (int channel = 0; channel < channelCount; ++channel)
    {
        DetectorKernels::magnitudes(activeDetectorSpectra[static_cast<size_t>(channel)].data(), magnitudes.data(), activeBinCount);
        if (updateDisplay)
            for (size_t column = 0; column < plottedMagnitudes.size(); ++column)
            {
                // Keep raw peaks before the detector smooths its shared scratch.
                // The positive window scale is identical for every bin and channel.
                const auto first = magnitudes.begin() + displayFirstBin[column];
                const auto end = magnitudes.begin() + displayLastBin[column] + 1;
                plottedMagnitudes[column] = std::max(plottedMagnitudes[column], *std::max_element(first, end));
            }
        DetectorKernels::averageNeighbors(magnitudes.data(), activeBinCount, transformSize / frameSize);
        const auto magnitudeFloor = *std::max_element(magnitudes.begin(), magnitudes.begin() + activeBinCount) * minimumMagnitudeRatio;
        for (int bin = 0; bin < activeBinCount; ++bin)
        {
            const auto position = static_cast<size_t>(bin);
            const auto magnitude = std::max(magnitudeFloor, magnitudes[position]);
            auto& detector = spectral->detectorMagnitudes[static_cast<size_t>(channel)][position];
            detector = DetectorEnvelope::apply(detector, magnitude, detectorEnvelope);
        }
    }
    if (sharpness != previousSharpness || filterSelectivity != previousSelectivity || parameters.hard != previousHard)
    {
        if (parameters.hard != previousHard)
            for (auto& channel : contrastStates) std::fill(channel.begin(), channel.end(), 0.0f);
        const auto frequencyCoefficients = FrequencyCoefficients::prepare(sharpness, scheduledControls.selectivity,
            sampleRate, frameSize, activeBinCount, parameters.hard);
        for (int bin = 0; bin < activeBinCount; ++bin)
        {
            const auto position = static_cast<size_t>(bin);
            const auto coefficients = FrequencyCoefficients::atBin(frequencyCoefficients, bin);
            spectral->frequencyFeedback[position] = coefficients.sharp;
            spectral->baselineFeedback[position] = coefficients.baseline;
        }
        previousSharpness = sharpness;
        previousSelectivity = filterSelectivity;
        previousHard = parameters.hard;
    }
    if (!exponentInitialized || selectivity != previousExponentSelectivity)
    {
        const auto stride = ContrastGrid::intervals / (activeBinCount - 1);
        for (int bin = 0; bin < activeBinCount; ++bin)
        {
            const auto baseExponent = spectral->contrastGrid.value[static_cast<size_t>(bin * stride)];
            spectral->contrastExponents[static_cast<size_t>(bin)]
                = static_cast<float>((1.0 - selectivity) * baseExponent + 0.8 * selectivity);
        }
        previousExponentSelectivity = selectivity;
        exponentInitialized = true;
    }
    const auto smooth = [&](float* left, float* right, const auto& feedback, int passes)
    {
        ContrastKernels::smoothPair(left, right, feedback.data(), activeBinCount, passes);
    };
    const auto depthScale = (GainMapping::toLinear(4.5f * std::clamp(parameters.depth, -18.0f, 18.0f) + 49.0f) / frameSize)
        * GainMapping::toLinear(std::clamp(parameters.inputTrimDb, -24.0f, 24.0f));
    const auto link = channelCount == 2 ? std::pow(std::clamp(parameters.stereoLink * 0.01f, 0.0f, 1.0f), 2.0f) : 0.0f;
    const auto fullyLinked = channelCount == 2 && link == 1.0f;
    const std::array<float, 2> channelWeights {
        channelCount == 1 ? 1.0f : std::clamp(1.0f - parameters.balance * 0.01f, 0.0f, 1.0f),
        std::clamp(1.0f + parameters.balance * 0.01f, 0.0f, 1.0f)
    };
    const auto shareEnvelope = fullyLinked
        && std::memcmp(contrastStates[0].data(), contrastStates[1].data(), static_cast<size_t>(activeBinCount) * sizeof(float)) == 0;
    const auto shareContrast = shareEnvelope && channelWeights[0] == channelWeights[1]
        && std::memcmp(sensitivity[0].data(), sensitivity[1].data(), static_cast<size_t>(activeBinCount) * sizeof(float)) == 0;
    const auto envelopeChannels = shareEnvelope ? 1 : channelCount;
    for (int channel = 0; channel < envelopeChannels; ++channel)
    {
        const auto channelIndex = static_cast<size_t>(channel);
        const auto otherChannel = static_cast<size_t>(channelCount == 2 ? 1 - channel : channel);
        auto& contrast = targetReduction[channelIndex];
        auto& baseline = targetReduction[channelIndex + 2];
        for (int bin = 0; bin < activeBinCount; ++bin)
        {
            const auto position = static_cast<size_t>(bin);
            const auto magnitude = fullyLinked
                ? spectral->detectorMagnitudes[0][position]
                    + 0.5f * (spectral->detectorMagnitudes[1][position] - spectral->detectorMagnitudes[0][position])
                : spectral->detectorMagnitudes[channelIndex][position]
                    + 0.5f * link * (spectral->detectorMagnitudes[otherChannel][position] - spectral->detectorMagnitudes[channelIndex][position]);
            contrast[position] = magnitude * depthScale;
        }
        if (!parameters.hard) fastMath::log1p(contrast.data(), activeBinCount);
        std::copy_n(contrast.begin(), activeBinCount, baseline.begin());
    }
    smooth(targetReduction[2].data(), envelopeChannels == 2 ? targetReduction[3].data() : nullptr,
        spectral->baselineFeedback, parameters.hard ? 1 : 2);
    for (int channel = 0; channel < envelopeChannels; ++channel)
    {
        auto& contrast = targetReduction[static_cast<size_t>(channel)];
        const auto& baseline = targetReduction[static_cast<size_t>(channel + 2)];
        for (int bin = 0; bin < activeBinCount; ++bin)
            contrast[static_cast<size_t>(bin)] -= baseline[static_cast<size_t>(bin)];
    }
    smooth(targetReduction[0].data(), envelopeChannels == 2 ? targetReduction[1].data() : nullptr,
        spectral->frequencyFeedback, 1);
    for (int channel = 0; channel < envelopeChannels; ++channel)
    {
        const auto channelIndex = static_cast<size_t>(channel);
        auto& contrast = targetReduction[channelIndex];
        for (int bin = 0; bin < activeBinCount; ++bin)
            contrast[static_cast<size_t>(bin)] = std::max(0.0f, contrast[static_cast<size_t>(bin)]);
        if (parameters.hard)
            fastMath::positivePow(contrast.data(), spectral->contrastExponents.data(), activeBinCount);
        for (int bin = 0; bin < activeBinCount; ++bin)
        {
            const auto position = static_cast<size_t>(bin);
            const auto exponent = spectral->contrastExponents[position];
            const auto target = contrast[position];
            auto& state = contrastStates[channelIndex][position];
            state = EnvelopeCoefficients::apply(state, target, spectral->attackSteps[position], spectral->releaseSteps[position]);
            contrast[position] = parameters.hard ? state : exponent * state;
        }
        if (!parameters.hard) fastMath::expm1(contrast.data(), activeBinCount);
    }
    if (shareEnvelope)
    {
        std::copy_n(contrastStates[0].begin(), activeBinCount, contrastStates[1].begin());
        if (!shareContrast) std::copy_n(targetReduction[0].begin(), activeBinCount, targetReduction[1].begin());
    }
    const auto responseChannels = shareContrast ? 1 : channelCount;
    for (int channel = 0; channel < responseChannels; ++channel)
    {
        const auto channelIndex = static_cast<size_t>(channel);
        auto& contrast = targetReduction[channelIndex];
        for (int bin = 0; bin < activeBinCount; ++bin)
        {
            const auto position = static_cast<size_t>(bin);
            const auto response = sensitivity[channelIndex][position] * spectral->frequencyWeights[position];
            contrast[position] *= response;
        }
        if (!parameters.hard) fastMath::log1p(contrast.data(), activeBinCount);
    }
    smooth(targetReduction[0].data(), responseChannels == 2 ? targetReduction[1].data() : nullptr,
        spectral->frequencyFeedback, 2);
    for (int channel = 0; channel < responseChannels; ++channel)
    {
        const auto channelIndex = static_cast<size_t>(channel);
        auto& contrast = targetReduction[channelIndex];
        for (int bin = 0; bin < activeBinCount; ++bin)
            contrast[static_cast<size_t>(bin)] = std::max(0.0f, contrast[static_cast<size_t>(bin)]);
        if (parameters.hard) fastMath::log1p(contrast.data(), activeBinCount);
        const auto channelWeight = channelWeights[channelIndex];
        for (int bin = 0; bin < activeBinCount; ++bin)
        {
            const auto position = static_cast<size_t>(bin);
            contrast[position] = parameters.hard ? -0.5f * channelWeight * contrast[position]
                                                : -0.7f * channelWeight * contrast[position];
        }
    }
    auto minimumPower = 1.0f;
    const auto effectiveMix = std::clamp(parameters.mix * 0.01f, 0.0f, 1.0f) - std::exp(-6.9077554f);
    const auto trim = GainMapping::toLinear(std::clamp(parameters.trimDb, 0.0f, 18.0f));
    const auto responseTrim = parameters.delta ? 1.0f : trim;
    for (int channel = 0; channel < channelCount; ++channel)
    {
        const auto channelIndex = static_cast<size_t>(channel);
        auto& minimumPhase = spectral->minimumPhase;
        auto& minimumPhaseTime = spectral->minimumPhaseTime;
        if (parameters.bypass)
        {
            if (updateDisplay)
                std::fill_n(spectral->responsePowers[channelIndex].begin(), activeBinCount, 1.0f);
            continue;
        }
        const auto reuseMask = channel > 0 && (shareContrast || std::memcmp(targetReduction[0].data(),
            targetReduction[channelIndex].data(), static_cast<size_t>(activeBinCount) * sizeof(float)) == 0);
        if (reuseMask)
        {
            if (updateDisplay)
                std::copy_n(spectral->responsePowers[0].begin(), activeBinCount, spectral->responsePowers[channelIndex].begin());
        }
        else
        {
            fastMath::phaseLogMask(targetReduction[channelIndex].data(), minimumPhase.data(), activeBinCount,
                effectiveMix, responseTrim);
            spectral->fft.inversePrefix(minimumPhase.data(), minimumPhaseTime.data(), transformSize, transformSize / 2 + 1,
                spectral->fftWorkspace.data(), spectral->fftScratch.data());
            for (int index = 1; index < transformSize / 2; ++index)
                minimumPhaseTime[static_cast<size_t>(index)] *= 2.0f;
            std::fill(minimumPhaseTime.begin() + transformSize / 2 + 1, minimumPhaseTime.begin() + transformSize, 0.0f);
            spectral->fft.forwardReal(minimumPhaseTime.data(), minimumPhase.data(), transformSize,
                spectral->fftWorkspace.data(), spectral->fftScratch.data());
            fastMath::complexExp(minimumPhase.data(), activeBinCount);
            spectral->fft.inversePrefix(minimumPhase.data(), minimumPhaseTime.data(), transformSize, transformSize / 2,
                spectral->fftWorkspace.data(), spectral->fftScratch.data());
            for (int index = 0; index < transformSize / 2; ++index)
                minimumPhaseTime[static_cast<size_t>(index)] *= spectral->minimumPhaseTapers[static_cast<size_t>(transformSize / 2 - fftSize + index)];
            spectral->fft.forwardPadded(minimumPhaseTime.data(), transformSize / 2, minimumPhase.data(), transformSize,
                spectral->fftWorkspace.data(), spectral->fftScratch.data());
            minimumPhase[0] = { 1.0f, 0.0f };
            if (updateDisplay)
                minimumPower = std::min(minimumPower, SpectralKernels::powersAndMinimum(minimumPhase.data(),
                    spectral->responsePowers[channelIndex].data(), activeBinCount));
        }
        for (int bin = 0; bin < activeBinCount; ++bin)
        {
            const auto mask = minimumPhase[static_cast<size_t>(bin)];
            spectra[channelIndex][static_cast<size_t>(bin)] *= parameters.delta
                ? (std::complex<float>(1.0f, 0.0f) - mask) * trim : mask;
        }
    }
    if (midSide)
        SpectralKernels::decodeMidSide(spectra[0].data(), spectra[1].data(), activeBinCount);
    for (int channel = 0; channel < channelCount; ++channel)
    {
        auto& spectrum = spectra[static_cast<size_t>(channel)];
        spectral->fft.inverseReal(spectrum.data(), spectral->minimumPhaseTime.data(), transformSize,
            spectral->fftWorkspace.data(), spectral->fftScratch.data());
        SpectralKernels::overlapAdd(spectral->outputRing[static_cast<size_t>(channel)].data(),
            spectral->minimumPhaseTime.data(), outputRingMask + 1, outputPosition, transformSize);
    }
    SpectralKernels::overlapAdd(spectral->normalizationRing.data(), window.data(),
        outputRingMask + 1, outputPosition, frameSize);
    if (!updateDisplay) return;
    for (int index = 0; index < displaySize; ++index)
    {
        const auto peakMagnitude = plottedMagnitudes[static_cast<size_t>(index)] * 2.0f / windowSum;
        auto minimumResponse = 1.0f;
        for (int bin = displayFirstBin[static_cast<size_t>(index)]; bin <= displayLastBin[static_cast<size_t>(index)]; ++bin)
            for (int channel = 0; channel < channelCount; ++channel)
            {
                const auto power = spectral->responsePowers[static_cast<size_t>(channel)][static_cast<size_t>(bin)];
                minimumResponse = std::min(minimumResponse, power);
            }
        const auto peakSpectrum = 20.0f * std::log10(std::max(0.000001f, peakMagnitude));
        const auto peakReduction = std::max(0.0f, -10.0f * std::log10(std::max(1.0e-12f, minimumResponse)));
        displaySpectrum[static_cast<size_t>(index)].store(peakSpectrum, std::memory_order_relaxed);
        displayReduction[static_cast<size_t>(index)].store(peakReduction, std::memory_order_relaxed);
    }
    maximumReduction.store(std::max(0.0f, -10.0f * std::log10(std::max(1.0e-12f, minimumPower))), std::memory_order_relaxed);
}

void ResonanceEngine::process(float* const* channels, int channelCount, int sampleCount, const Parameters& parameters,
                              const float* const* sidechainChannels, int sidechainChannelCount, bool updateDisplay) noexcept
{
    const auto& window = spectral->window;
    auto& inputRing = spectral->inputRing;
    auto& detectorRing = spectral->detectorRing;
    channelCount = std::clamp(channelCount, 0, 2);
    if (channelCount == 0 || sampleCount <= 0) return;
    setGeometry(parameters.oversampling, parameters.resolution, parameters.stereoMode == 1 && channelCount == 2);
    if (weightingInitialized && parameters.hard != previousWeighting.hard)
        resetAnalysis();
    updateScheduledControls(parameters);
    auto weightingChanged = !weightingInitialized || weightingChannels != channelCount || parameters.hard != previousWeighting.hard
        || parameters.lowHz != previousWeighting.lowHz || parameters.highHz != previousWeighting.highHz
        || parameters.lowEnabled != previousWeighting.lowEnabled || parameters.highEnabled != previousWeighting.highEnabled
        || parameters.lowSlope != previousWeighting.lowSlope || parameters.highSlope != previousWeighting.highSlope
        || parameters.lowQ != previousWeighting.lowQ || parameters.highQ != previousWeighting.highQ;
    for (size_t index = 0; index < parameters.bands.size(); ++index)
    {
        const auto& first = parameters.bands[index];
        const auto& second = previousWeighting.bands[index];
        weightingChanged = weightingChanged || first.enabled != second.enabled || first.frequency != second.frequency
            || first.sensitivityDb != second.sensitivityDb || first.quality != second.quality || first.type != second.type || first.balance != second.balance;
    }
    if (weightingChanged)
    {
        spectral->sensitivityCurve.prepare(parameters, sampleRate);
        previousWeighting = parameters;
        weightingChannels = channelCount;
        weightingInitialized = true;
        sensitivityDirty = true;
    }
    if (sensitivityBinsRemaining > 0)
    {
        const auto budget = static_cast<int>(std::min(static_cast<long long>(sensitivityBinsRemaining),
            2LL * (transformSize / frameSize) * sampleCount));
        const auto firstBin = activeBinCount - sensitivityBinsRemaining;
        const auto inverseBinCount = 1.0f / static_cast<float>(activeBinCount);
        const auto halfSampleRate = static_cast<float>(sampleRate * 0.5);
        for (int bin = firstBin; bin < firstBin + budget; ++bin)
        {
            const auto normalizedFrequency = static_cast<float>(bin) * inverseBinCount;
            const auto frequency = normalizedFrequency * halfSampleRate;
            const auto internalResponse = spectral->sensitivityCurve.internalResponseAt(frequency);
            const auto responses = spectral->sensitivityCurve.responsesAt(frequency);
            for (size_t band = 0; band < responses.size(); ++band)
                spectral->pendingBandResponses[band][static_cast<size_t>(bin)] = responses[band];
            spectral->pendingBandResponses[6][static_cast<size_t>(bin)] = internalResponse;
        }
        sensitivityBinsRemaining -= budget;
        if (sensitivityBinsRemaining == 0)
            for (int bin = 0; bin < activeBinCount; ++bin)
            {
                std::array<float, 6> responses;
                for (size_t band = 0; band < responses.size(); ++band)
                    responses[band] = spectral->pendingBandResponses[band][static_cast<size_t>(bin)];
                const auto frequency = static_cast<float>(bin * sampleRate / transformSize);
                const auto exponent = 8.3f - 7.0f / (1.0f + std::exp(-0.01f * (frequency - 120.0f)));
                for (int channel = 0; channel < 2; ++channel)
                {
                    const auto response = spectral->pendingBandResponses[6][static_cast<size_t>(bin)]
                        * spectral->sensitivityCurve.combineResponses(responses, channelCount == 1 ? -1 : channel);
                    const auto softened = response / (1.0f + response / std::exp(2.0723267f));
                    spectral->sensitivity[static_cast<size_t>(channel)][static_cast<size_t>(bin)] = std::pow(softened, exponent);
                }
            }
    }
    else if (sensitivityDirty)
    {
        sensitivityBinsRemaining = activeBinCount;
        sensitivityDirty = false;
    }
    const auto currentHop = (frameSize / 2) >> std::clamp(parameters.resolution, 0, 3);
    if (!parametersInitialized)
    {
        for (int offset = 0; offset < frameSize; offset += currentHop)
            for (int index = 0; index + offset < frameSize; ++index)
                spectral->normalizationRing[static_cast<size_t>(index)] += window[static_cast<size_t>(index + offset)];
        parametersInitialized = true;
    }
    advanceCoefficientTables(sampleCount, currentHop - hopPosition);
    auto peak = 0.0f;
    for (int sample = 0; sample < sampleCount; ++sample)
    {
        const auto position = static_cast<size_t>(ringPosition);
        const auto outputIndex = static_cast<size_t>(outputPosition);
        const auto normalization = spectral->normalizationRing[outputIndex];
        for (int channel = 0; channel < channelCount; ++channel)
        {
            const auto channelIndex = static_cast<size_t>(channel);
            const auto input = safeInput(channels[channel][sample]);
            auto& accumulated = spectral->outputRing[channelIndex][outputIndex];
            const auto wet = normalization > 0.000001f ? accumulated / normalization : 0.0f;
            const auto output = wet;
            inputRing[channelIndex][position] = input;
            auto detector = input;
            if (parameters.sidechain)
            {
                detector = sidechainChannels != nullptr && sidechainChannelCount > 0
                    ? safeInput(sidechainChannels[std::min(channel, sidechainChannelCount - 1)][sample]) : 0.0f;
                if (channelCount == 1 && sidechainChannels != nullptr && sidechainChannelCount == 2)
                    detector = 0.5f * (detector + safeInput(sidechainChannels[1][sample]));
            }
            detectorRing[channelIndex][position] = detector;
            channels[channel][sample] = output;
            peak = std::max(peak, std::abs(output));
            accumulated = 0.0f;
        }
        spectral->normalizationRing[outputIndex] = 0.0f;
        ringPosition = (ringPosition + 1) & (frameSize - 1);
        outputPosition = (outputPosition + 1) & outputRingMask;
        ++hopPosition;
        if (hopPosition == currentHop / 2)
        {
            serviceControlUpdates(parameters);
            advanceCoefficientTables(sampleCount - sample - 1, currentHop - hopPosition);
        }
        if (hopPosition >= currentHop)
        {
            hopPosition = 0;
            processFrame(channelCount, parameters, updateDisplay);
        }
    }
    const auto decay = static_cast<float>(std::exp(-sampleCount / (sampleRate * 0.35)));
    outputPeak.store(std::max(peak, outputPeak.load(std::memory_order_relaxed) * decay), std::memory_order_relaxed);
}

float ResonanceEngine::getSpectrum(int index) const noexcept
{
    return displaySpectrum[static_cast<size_t>(std::clamp(index, 0, displaySize - 1))].load(std::memory_order_relaxed);
}

float ResonanceEngine::getReduction(int index) const noexcept
{
    return displayReduction[static_cast<size_t>(std::clamp(index, 0, displaySize - 1))].load(std::memory_order_relaxed);
}

float ResonanceEngine::getPeak() const noexcept { return outputPeak.load(std::memory_order_relaxed); }
float ResonanceEngine::getMaximumReduction() const noexcept { return maximumReduction.load(std::memory_order_relaxed); }
double ResonanceEngine::getSampleRate() const noexcept { return sampleRate; }
int ResonanceEngine::getLatencySamples() const noexcept { return frameSize; }
int ResonanceEngine::getTailSamples() const noexcept { return frameSize * 9; }
}
