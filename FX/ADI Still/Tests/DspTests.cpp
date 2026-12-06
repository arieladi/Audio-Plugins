#include "PluginProcessor.h"
#include "SensitivityCurve.h"
#include "FftPlan.h"
#include "RealFftPlan.h"
#include "DetectorKernelChecks.h"
#include "FastMathChecks.h"
#include "ContrastKernelChecks.h"
#include "PositivePowChecks.h"
#include "DirectRealFftChecks.h"
#include "BulkMagnitudeChecks.h"
#include "SpectralKernelChecks.h"
#include "ControlSchedulerChecks.h"
#include "EngineFftChecks.h"
#include "EnvelopeCoefficientChecks.h"
#include "ParameterMappingChecks.h"
#include "GainMappingChecks.h"
#include "SensitivityMathChecks.h"
#include "DetectorEnvelopeChecks.h"
#include "FrequencyCoefficientChecks.h"
#include <juce_dsp/juce_dsp.h>

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstring>
#include <future>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <vector>

void runStillEditorTests();
void runStillPresetStoreTests();

namespace
{
constexpr double testSampleRate = 48000.0;
constexpr int latency = still::ResonanceEngine::fftSize;

void require(bool condition, const char* message)
{
    if (!condition)
        throw std::runtime_error(message);
}

std::vector<float> tone(int size, float frequency = 937.5f)
{
    std::vector<float> signal(static_cast<size_t>(size));
    for (int index = 0; index < size; ++index)
        signal[static_cast<size_t>(index)] = 0.25f * static_cast<float>(std::sin(2.0 * juce::MathConstants<double>::pi * frequency * index / testSampleRate));
    return signal;
}

void render(still::ResonanceEngine& engine, std::vector<float>& left, std::vector<float>* right,
            const still::Parameters& parameters, int blockSize = 127, int commonPrefixSamples = 0)
{
    for (int offset = 0; offset < static_cast<int>(left.size());)
    {
        const auto nextBlock = offset < commonPrefixSamples ? std::min(256, commonPrefixSamples - offset) : blockSize;
        const auto count = std::min(nextBlock, static_cast<int>(left.size()) - offset);
        float* channels[] { left.data() + offset, right == nullptr ? nullptr : right->data() + offset };
        engine.process(channels, right == nullptr ? 1 : 2, count, parameters);
        offset += count;
    }
}

float rms(const std::vector<float>& signal, int start)
{
    double total = 0.0;
    for (size_t index = static_cast<size_t>(start); index < signal.size(); ++index)
        total += static_cast<double>(signal[index]) * signal[index];
    return static_cast<float>(std::sqrt(total / static_cast<double>(signal.size() - static_cast<size_t>(start))));
}

void testIdentityAndLatency()
{
    still::Parameters parameters;
    parameters.sidechain = true;
    still::ResonanceEngine engine;
    engine.prepare(testSampleRate);
    std::vector<float> signal(12000, 0.0f);
    for (const auto position : { 0, 17, 511, 2047, 3800 })
        signal[static_cast<size_t>(position)] = 0.75f;
    const auto original = signal;
    render(engine, signal, nullptr, parameters, 31);
    float error = 0.0f;
    for (size_t index = 0; index < signal.size(); ++index)
        error = std::max(error, std::abs(signal[index] - (index < latency ? 0.0f : original[index - latency])));
    require(error < 0.00001f, "Unity STFT did not reconstruct impulses at the reported 2048-sample latency.");
    std::cout << "PASS unity reconstruction / exact latency, maximum error " << error << '\n';
}

void testInitialDryAndBypass()
{
    for (const auto bypass : { false, true })
    {
        still::ResonanceEngine engine;
        engine.prepare(testSampleRate);
        still::Parameters parameters;
        parameters.mix = bypass ? 100.0f : 0.0f;
        parameters.bypass = bypass;
        parameters.sidechain = !bypass;
        parameters.depth = 18.0f;
        parameters.trimDb = bypass ? 12.0f : 0.0f;
        auto signal = tone(16000);
        const auto original = signal;
        render(engine, signal, nullptr, parameters);
        float error = 0.0f;
        for (size_t index = 0; index < signal.size(); ++index)
            error = std::max(error, std::abs(signal[index] - (index < latency ? 0.0f : original[index - latency])));
        require(error < 0.000001f, "Initial dry/bypass state was not honoured at playback start.");
    }
    std::cout << "PASS initial neutral-detector zero mix and active bypass retain aligned dry samples\n";
}

void testStartupNormalization()
{
    for (int resolution = 0; resolution < 4; ++resolution)
        for (const auto depth : { 3.0f, 18.0f })
        {
            still::ResonanceEngine engine;
            engine.prepare(testSampleRate);
            still::Parameters parameters;
            parameters.resolution = resolution;
            parameters.depth = depth;
            auto signal = tone(12000, 1000.0f);
            render(engine, signal, nullptr, parameters);
            auto peak = 0.0f;
            for (const auto sample : signal) peak = std::max(peak, std::abs(sample));
            require(peak < 0.3f, "Incomplete startup windows caused a spectral output gain spike.");
        }
    std::cout << "PASS bounded spectral startup at all time resolutions\n";
}

void testSuppressionAndStereoLink()
{
    still::ResonanceEngine engine;
    engine.prepare(testSampleRate);
    still::Parameters parameters;
    parameters.depth = 18.0f;
    parameters.sharpness = 10.0f;
    parameters.selectivity = 3.0f;
    parameters.attack = 1.0f;
    auto left = tone(96000);
    const auto original = left;
    auto right = left;
    for (auto& sample : right)
        sample *= 0.25f;
    render(engine, left, &right, parameters);
    const auto ratio = rms(left, 48000) / rms(original, 48000);
    require(ratio < 0.5f, "A steady isolated resonance was not attenuated by at least 6 dB.");
    for (size_t index = 0; index < left.size(); ++index)
        require(std::abs(right[index] - left[index] * 0.25f) < 0.00001f, "Stereo linked channels changed their amplitude relationship.");
    std::cout << "PASS resonance attenuation " << 20.0f * std::log10(ratio) << " dB and stereo link\n";
}

void testFocusAndDelta()
{
    still::ResonanceEngine engine;
    engine.prepare(testSampleRate);
    still::Parameters parameters;
    parameters.lowHz = 3000.0f;
    parameters.lowSlope = 3;
    parameters.highHz = 10000.0f;
    parameters.depth = 18.0f;
    auto signal = tone(48000);
    const auto original = signal;
    render(engine, signal, nullptr, parameters);
    const auto ratio = rms(signal, 24000) / rms(original, 24000);
    require(ratio > 0.95f && ratio < 1.05f, "A tone outside the focus region was materially altered.");
    engine.reset();
    parameters.sidechain = true;
    parameters.delta = true;
    signal = tone(24000);
    render(engine, signal, nullptr, parameters);
    for (const auto sample : signal)
        require(std::abs(sample) < 0.00001f, "Delta should null with a silent external detector.");
    std::cout << "PASS frequency focus and silent-detector delta null\n";
}

void testHighFrequencyTelemetry()
{
    still::ResonanceEngine engine;
    engine.prepare(testSampleRate);
    still::Parameters parameters;
    parameters.depth = 18.0f;
    parameters.sharpness = 10.0f;
    parameters.selectivity = 3.0f;
    parameters.attack = 1.0f;
    auto signal = tone(48000, 12000.0f);
    render(engine, signal, nullptr, parameters);
    auto peakSpectrum = -120.0f;
    auto peakReduction = 0.0f;
    for (int index = 0; index < still::ResonanceEngine::displaySize; ++index)
    {
        peakSpectrum = std::max(peakSpectrum, engine.getSpectrum(index));
        peakReduction = std::max(peakReduction, engine.getReduction(index));
    }
    require(peakSpectrum > -12.1f && peakSpectrum < -12.0f,
            "Log-band display lost the windowed 12 kHz input peak between display centres.");
    require(peakReduction > 8.0f && engine.getMaximumReduction() >= peakReduction,
            "Log-band display or full-bin maximum lost the 12 kHz attenuation peak.");
    std::cout << "PASS 12 kHz telemetry: spectrum=" << peakSpectrum << " dB, reduction=" << peakReduction << " dB\n";

    engine.reset();
    require(engine.getMaximumReduction() == 0.0f, "Reset must clear the maximum-reduction meter.");
    parameters.highHz = 20000.0f;
    parameters.highEnabled = false;
    signal = tone(48000, 22007.8125f);
    render(engine, signal, nullptr, parameters);
    peakReduction = 0.0f;
    for (int index = 0; index < still::ResonanceEngine::displaySize; ++index)
        peakReduction = std::max(peakReduction, engine.getReduction(index));
    require(engine.getMaximumReduction() > 8.0f && engine.getMaximumReduction() > peakReduction + 4.0f,
            "Maximum reduction must include processed bins beyond the displayed 20 kHz range.");
    std::cout << "PASS full-bin maximum outside plot: maximum=" << engine.getMaximumReduction()
              << " dB, plotted=" << peakReduction << " dB\n";
}

void testDisplaySubscription()
{
    for (const int rate : {44100, 48000, 88200, 96000, 176400, 192000, 352800, 384000, 705600, 768000})
    {
        still::ResonanceEngine watched, toggled;
        watched.prepare(rate);
        toggled.prepare(rate);
        const auto frame = watched.getLatencySamples();
        still::Parameters controls;
        controls.depth = 12.0f;
        std::array<float, 257> refL, refR, outL, outR, key;
        float* reference[] { refL.data(), refR.data() };
        float* output[] { outL.data(), outR.data() };
        const float* detector[] { key.data() };
        for (int start = 0; start < 5 * frame; start += static_cast<int>(key.size()))
        {
            const int count = std::min(static_cast<int>(key.size()), 5 * frame - start);
            for (int i = 0; i < count; ++i)
            {
                const double phase = 2.0 * juce::MathConstants<double>::pi * (start + i) / rate;
                refL[i] = outL[i] = static_cast<float>(0.31 * std::sin(1000.0 * phase));
                refR[i] = outR[i] = static_cast<float>(0.22 * std::cos(1700.0 * phase));
                key[i] = static_cast<float>(0.41 * std::sin(750.0 * phase));
            }
            const bool visible = start >= 2 * frame;
            controls.sidechain = start >= frame && start < 3 * frame;
            watched.process(reference, 2, count, controls, detector, 1, true);
            toggled.process(output, 2, count, controls, detector, 1, visible);
            require(std::memcmp(refL.data(), outL.data(), count * sizeof(float)) == 0 &&
                    std::memcmp(refR.data(), outR.data(), count * sizeof(float)) == 0,
                    "Display subscription or key switch changed the output.");
            if (!visible)
                require(toggled.getMaximumReduction() == 0.0f, "Hidden spectrum published a reduction.");
        }
        for (int i = 0; i < still::ResonanceEngine::displaySize; ++i)
            require(toggled.getSpectrum(i) == watched.getSpectrum(i) && toggled.getReduction(i) == watched.getReduction(i),
                    "Resubscribed spectrum does not describe the current audio.");
        require(toggled.getMaximumReduction() == watched.getMaximumReduction(), "Resubscribed full-range meter differs.");
    }
}

void testEnvelopeUpdatesAcrossBlockBoundaries()
{
    for (const int quality : {0, 1, 2})
    {
        still::ResonanceEngine whole, subdivided;
        whole.prepare(48000.0);
        subdivided.prepare(48000.0);
        auto program = tone(49152, 2750.0f);
        auto split = program;
        still::Parameters settings;
        settings.oversampling = quality;
        settings.depth = 16.0f;
        const int warmup = 16384;
        for (int offset = 0; offset < warmup; offset += 256)
        {
            float* startA[] { program.data() + offset };
            float* startB[] { split.data() + offset };
            whole.process(startA, 1, 256, settings);
            subdivided.process(startB, 1, 256, settings);
        }
        // Both paths receive the same automation boundaries. Only the host
        // callback sizes differ across the intervening envelope/FFT deadlines.
        for (int offset = warmup; offset < static_cast<int>(program.size()); )
        {
            const auto segment = std::min(2053, static_cast<int>(program.size()) - offset);
            settings.attack = 0.5f + static_cast<float>(offset % 9);
            settings.release = 9.5f - settings.attack;
            float* full[] { program.data() + offset };
            whole.process(full, 1, segment, settings);
            for (int advanced = 0; advanced < segment; )
            {
                const int count = std::min(37, segment - advanced);
                float* chunk[] { split.data() + offset + advanced };
                subdivided.process(chunk, 1, count, settings);
                advanced += count;
            }
            offset += segment;
        }
        require(std::memcmp(program.data(), split.data(), program.size() * sizeof(float)) == 0,
                "An FFT hop used an incomplete envelope table on small host blocks.");
    }
}

void testControlsChangedAfterActivation()
{
    still::Parameters active;
    active.depth = 13.0f;
    active.attack = 2.5f;
    active.release = 4.0f;
    active.oversampling = 2;
    auto earlier = active;
    earlier.attack = 6.0f;
    earlier.release = 8.0f;
    earlier.oversampling = 0;
    earlier.hard = true;
    still::ResonanceEngine recalled, changed;
    recalled.prepare(48000.0, active);
    changed.prepare(48000.0, earlier);
    auto a = tone(49152, 2750.0f);
    auto b = a;
    const int frames = static_cast<int>(a.size());
    for (int offset = 0; offset < frames; offset += 127)
    {
        const int count = std::min(127, frames - offset);
        if (offset == 127 * 135) active.release = 1.0f;
        float* first[] { a.data() + offset };
        float* second[] { b.data() + offset };
        recalled.process(first, 1, count, active);
        changed.process(second, 1, count, active);
    }
    require(std::memcmp(a.data(), b.data(), a.size() * sizeof(float)) == 0,
            "Stale activation controls affected the rendered samples.");
    for (int column = 0; column < still::ResonanceEngine::displaySize; ++column)
        require(recalled.getSpectrum(column) == changed.getSpectrum(column),
                "Stale activation controls affected the display spectrum.");
}

void testStereoDisplayPeaks()
{
    const still::Parameters controls;
    still::ResonanceEngine stereo, leftOnly, rightOnly;
    for (auto* engine : { &stereo, &leftOnly, &rightOnly })
        engine->prepare(testSampleRate);

    auto left = tone(48000, 937.5f);
    auto right = tone(48000, 12000.0f);
    auto monoLeft = left;
    auto monoRight = right;
    render(stereo, left, &right, controls);
    render(leftOnly, monoLeft, nullptr, controls);
    render(rightOnly, monoRight, nullptr, controls);
    for (int column = 0; column < still::ResonanceEngine::displaySize; ++column)
        require(stereo.getSpectrum(column) == std::max(leftOnly.getSpectrum(column), rightOnly.getSpectrum(column)),
                "Stereo spectrum must preserve the louder detector bin from either channel in every column.");
}

void testBlockPartitionAndFiniteValues()
{
    still::Parameters parameters;
    auto first = tone(22000);
    auto second = first;
    still::ResonanceEngine firstEngine;
    still::ResonanceEngine secondEngine;
    firstEngine.prepare(testSampleRate);
    secondEngine.prepare(testSampleRate);
    render(firstEngine, first, nullptr, parameters, 17, latency);
    render(secondEngine, second, nullptr, parameters, 1024, latency);
    require(first == second, "Warmed stable-control DSP output depends on host block partitioning.");
    firstEngine.reset();
    std::vector<float> silence(20000, 0.0f);
    render(firstEngine, silence, nullptr, parameters);
    for (const auto sample : silence)
        require(sample == 0.0f, "Silence must remain silent.");
    silence[1] = std::numeric_limits<float>::quiet_NaN();
    silence[10] = std::numeric_limits<float>::infinity();
    silence[100] = 1.0e30f;
    render(firstEngine, silence, nullptr, parameters);
    for (const auto sample : silence)
        require(std::isfinite(sample), "Invalid/extreme input generated non-finite output.");
    std::cout << "PASS arbitrary block partition, silence and finite-value recovery\n";
}


void testStereoSidechainAndQuality()
{
    still::Parameters parameters;
    parameters.lowEnabled = parameters.highEnabled = false;
    for (auto& band : parameters.bands) band.sensitivityDb = 0.0f;
    parameters.sidechain = true;
    for (int resolution = 0; resolution < 4; ++resolution)
    {
        still::ResonanceEngine engine;
        engine.prepare(testSampleRate);
        parameters.resolution = resolution;
        parameters.stereoMode = 1;
        auto left = tone(16000);
        auto right = tone(16000, 3046.875f);
        const auto originalLeft = left;
        const auto originalRight = right;
        render(engine, left, &right, parameters, 73);
        for (size_t index = latency; index < left.size(); ++index)
            require(std::abs(left[index] - originalLeft[index - latency]) < 0.000002f
                    && std::abs(right[index] - originalRight[index - latency]) < 0.000002f,
                    "M/S or quality mode changed unity reconstruction with a silent detector.");
    }
    still::ResonanceEngine engine;
    engine.prepare(testSampleRate);
    parameters.stereoMode = 0;
    parameters.resolution = 1;
    auto signal = tone(48000);
    const auto original = signal;
    const auto key = tone(48000);
    for (int offset = 0; offset < 48000; offset += 128)
    {
        float* main[] { signal.data() + offset };
        const float* detector[] { key.data() + offset };
        engine.process(main, 1, std::min(128, 48000 - offset), parameters, detector, 1);
    }
    require(rms(signal, 24000) < rms(original, 24000) * 0.9f, "External sidechain did not drive resonance reduction.");
    engine.reset();
    signal = original;
    const std::vector<float> silentKey(original.size(), 0.0f);
    for (int offset = 0; offset < 48000; offset += 128)
    {
        float* main[] { signal.data() + offset };
        const float* stereoKey[] { silentKey.data() + offset, key.data() + offset };
        engine.process(main, 1, std::min(128, 48000 - offset), parameters, stereoKey, 2);
    }
    require(rms(signal, 24000) < rms(original, 24000) * 0.95f, "Mono processing ignored the right channel of a stereo external key.");
    engine.reset();
    parameters.sidechain = false;
    parameters.stereoLink = 0.0f;
    parameters.balance = 100.0f;
    auto left = tone(48000);
    auto right = left;
    render(engine, left, &right, parameters);
    require(rms(right, 24000) < rms(left, 24000) * 0.9f, "Balance failed to limit processing to the selected channel.");
    for (size_t index = latency; index < left.size(); ++index)
        require(std::abs(left[index] - original[index - latency]) < 0.000002f, "Stereo balance changed the unprocessed channel.");
    std::cout << "PASS M/S reconstruction, all time resolutions, sidechain and channel balance\n";
}

void testMixTrimAndDepth()
{
    still::Parameters parameters;
    parameters.lowEnabled = parameters.highEnabled = false;
    for (auto& band : parameters.bands) band.sensitivityDb = 0.0f;
    still::ResonanceEngine engine;
    engine.prepare(testSampleRate);
    auto dry = tone(32000);
    const auto original = dry;
    parameters.mix = 0.0f;
    parameters.trimDb = 18.0f;
    parameters.sidechain = true;
    render(engine, dry, nullptr, parameters);
    const auto trimGain = std::pow(10.0f, parameters.trimDb * 0.05f);
    const auto neutralGain = 1.0f + std::exp(-6.9077554f) * (1.0f - trimGain);
    for (size_t index = 16000; index < dry.size(); ++index)
        require(std::abs(dry[index] - neutralGain * original[index - latency]) < 0.000002f,
                "Zero-mix neutral-detector trim does not follow the pre-mask gain law.");
    parameters.mix = 100.0f;
    parameters.trimDb = 0.0f;
    parameters.sidechain = false;
    parameters.depth = 0.0f;
    engine.reset();
    auto depthZero = original;
    render(engine, depthZero, nullptr, parameters);
    require(rms(depthZero, 16000) < rms(original, 16000) * 0.98f, "Depth zero must retain processing rather than bypass.");
    engine.reset();
    parameters.depth = 3.0f;
    auto wet = original;
    render(engine, wet, nullptr, parameters);
    require(rms(wet, 16000) < rms(depthZero, 16000), "Increasing depth did not increase reduction.");
    engine.reset();
    parameters.delta = true;
    auto delta = original;
    render(engine, delta, nullptr, parameters);
    for (size_t index = latency; index < wet.size(); ++index)
        require(std::abs(wet[index] + delta[index] - original[index - latency]) < 0.000002f, "Wet plus delta must reconstruct delayed dry.");
    engine.reset();
    parameters.delta = false;
    parameters.hard = true;
    auto hard = original;
    render(engine, hard, nullptr, parameters);
    require(rms(hard, 16000) < rms(wet, 16000), "Surgical mode did not produce stronger suppression.");
    std::cout << "PASS pre-mask trim, nonzero depth-zero processing, depth response, wet/delta identity and modes\n";
}

void testSensitivityBands()
{
    still::Parameters parameters;
    parameters.lowEnabled = parameters.highEnabled = false;
    for (auto& band : parameters.bands) band.sensitivityDb = 0.0f;
    parameters.bands[0].sensitivityDb = 6.0f;
    require(std::abs(still::ResonanceEngine::sensitivityAt(1000.0f, parameters) - 6.0f) < 0.001f, "Bell sensitivity peak is incorrect.");
    parameters.bands[0].balance = 100.0f;
    require(still::ResonanceEngine::sensitivityAt(1000.0f, parameters, 0) == 0.0f
            && std::abs(still::ResonanceEngine::sensitivityAt(1000.0f, parameters, -1) - 6.0f) < 0.001f,
            "Band balance must select stereo channels but not change mono sensitivity.");
    parameters.bands[0].balance = 0.0f;
    require(still::ResonanceEngine::sensitivityAt(10000.0f, parameters) < 0.2f, "Bell sensitivity did not fall away outside its band.");
    parameters.bands[0].enabled = false;
    require(still::ResonanceEngine::sensitivityAt(1000.0f, parameters) == 0.0f, "Disabled band still changes detector emphasis.");
    parameters.lowEnabled = true;
    parameters.lowHz = 1000.0f;
    parameters.lowSlope = 3;
    require(still::ResonanceEngine::sensitivityAt(100.0f, parameters) < -100.0f, "Low cut slope did not affect sensitivity.");
    std::cout << "PASS band weighting, bypass and cut slope\n";
}

void testAnalyticalSensitivityFilters()
{
    still::Parameters parameters;
    parameters.lowEnabled = parameters.highEnabled = false;
    for (auto& band : parameters.bands) band.enabled = false;
    auto& band = parameters.bands[0];
    band.enabled = true;
    band.frequency = 1000.0f;
    band.sensitivityDb = 6.0f;
    const auto centerGain = std::pow(10.0f, band.sensitivityDb / 20.0f);
    still::SensitivityCurve curve(parameters, testSampleRate);
    require(std::abs(curve.responseAt(1000.0) - centerGain) < 0.0001f,
            "Analytical Bell response differs from its quantized-coefficient center gain.");
    const auto actualCenterGain = curve.responseAt(1000.0);
    band.balance = 50.0f;
    curve.prepare(parameters, testSampleRate);
    require(std::abs(curve.responseAt(1000.0, 0) - (1.0f + actualCenterGain) * 0.5f) < 0.000002f
            && std::abs(curve.responseAt(1000.0, 1) - actualCenterGain) < 0.000002f
            && std::abs(curve.responseAt(1000.0, -1) - actualCenterGain) < 0.000002f,
            "Per-band balance must interpolate linear magnitudes rather than decibels.");
    const auto previousRaw = curve.responsesAt(1000.0);
    band.enabled = false;
    band.balance = 75.0f;
    curve.prepare(parameters, testSampleRate);
    require(curve.responseAt(1000.0) == 1.0f
            && std::abs(curve.combineResponses(previousRaw, 0) - (1.0f + 0.25f * (actualCenterGain - 1.0f))) < 0.000002f,
            "Pending old raw responses must retain current balance without being skipped by current enable state.");
    band.enabled = true;
    band.balance = 0.0f;
    const auto analyticalBell = [](double rate, double frequency, double quality, double gainDb, double probe)
    {
        const auto designRate = std::max(44100.0, rate) * 4.0;
        const auto omega = 2.0 * std::acos(-1.0) * frequency / designRate;
        const auto amplitude = std::pow(10.0, gainDb / 40.0);
        const auto alpha = std::sin(omega) / (2.0 * quality);
        const auto delay = std::polar(1.0, -2.0 * std::acos(-1.0) * probe / designRate);
        const auto numerator = 1.0 + alpha * amplitude - 2.0 * std::cos(omega) * delay
            + (1.0 - alpha * amplitude) * delay * delay;
        const auto denominator = 1.0 + alpha / amplitude - 2.0 * std::cos(omega) * delay
            + (1.0 - alpha / amplitude) * delay * delay;
        return std::abs(numerator / denominator);
    };
    for (const auto rate : { 44100.0, 48000.0, 96000.0 })
        for (const auto frequency : { 500.0f, 1000.0f, 4000.0f, 12000.0f })
            for (const auto quality : { 0.5f, 1.0f, 4.0f })
                for (const auto gain : { -12.0f, 0.0f, 12.0f })
                {
                    band.frequency = frequency;
                    band.quality = quality;
                    band.sensitivityDb = gain;
                    curve.prepare(parameters, rate);
                    for (const auto position : { 0.5, 1.0, 2.0 })
                    {
                        const auto expected = analyticalBell(rate, frequency, quality, gain, frequency * position);
                        const auto actual = curve.responseAt(frequency * position);
                        require(std::abs(20.0 * std::log10(actual / expected)) < 0.05,
                                "Bell response differs from independent double-precision biquad equations.");
                    }
                }
    band.enabled = false;
    for (const auto rate : { 48000.0, 96000.0 })
        for (const auto highPass : { false, true })
            for (int slope = 1; slope < 4; ++slope)
                for (const auto quality : { 0.707f, 10.0f })
                {
                    parameters.lowEnabled = highPass;
                    parameters.highEnabled = !highPass;
                    parameters.lowHz = parameters.highHz = 8000.0f;
                    parameters.lowSlope = parameters.highSlope = slope;
                    parameters.lowQ = parameters.highQ = quality;
                    curve.prepare(parameters, rate);
                    // At cutoff each biquad contributes exactly its pole Q.
                    constexpr std::array<double, 3> cutoffGains {
                        0.707, 0.54 * 1.31, 0.51 * 0.60 * 0.90 * 2.56
                    };
                    const auto expected = (1.0 + 0.5 * (quality - 0.707f))
                                        * cutoffGains[static_cast<size_t>(slope - 1)];
                    require(std::abs(curve.responseAt(8000.0) / expected - 1.0) < 0.00008,
                            "Sensitivity cutoff must retain the section damping at every slope.");
                }
    for (const auto rate : { 48000.0, 96000.0, 192000.0, 384000.0 })
        for (const auto highPass : { false, true })
            for (int slope = 0; slope < 4; ++slope)
            {
                parameters.lowEnabled = highPass;
                parameters.highEnabled = !highPass;
                parameters.lowHz = parameters.highHz = 20.0f;
                parameters.lowSlope = parameters.highSlope = slope;
                parameters.lowQ = parameters.highQ = 0.707f;
                curve.prepare(parameters, rate);
                for (const auto frequency : { 0.0, 0.001, 1.0, 20.0, 125.0, 20000.0 })
                    require(std::isfinite(curve.responseAt(frequency)) && curve.responseAt(frequency) >= 0.0f,
                            "Quantized low-cutoff sections must remain finite at DC and high sample rates.");
            }
    parameters.lowEnabled = parameters.highEnabled = false;
    band.enabled = true;
    for (const auto rate : { 48000.0, 96000.0, 384000.0 })
        for (int type = 0; type < 6; ++type)
            for (const auto quality : { 0.1f, 10.0f })
                for (const auto frequency : { 20.0f, 20000.0f })
                    for (const auto sensitivity : { -12.0f, 12.0f })
                    {
                        band.type = type;
                        band.quality = quality;
                        band.frequency = frequency;
                        band.sensitivityDb = sensitivity;
                        curve.prepare(parameters, rate);
                        for (const auto probe : { 0.0, 1.0, 20.0, 125.0, 1000.0, 4000.0, 12000.0, 20000.0, rate * 0.5 })
                        {
                            const auto response = curve.responseAt(probe);
                            require(std::isfinite(response) && response >= 0.0f,
                                    "A analytical sensitivity shape produced an invalid magnitude at its parameter bounds.");
                        }
                    }
    std::cout << "PASS analytical cached filter shapes, linear balance, raw-bank commit semantics and cut-Q cascades\n";
}

void testContinuousSensitivityAutomation()
{
    still::ResonanceEngine movingEngine;
    still::ResonanceEngine baselineEngine;
    movingEngine.prepare(testSampleRate);
    baselineEngine.prepare(testSampleRate);
    still::Parameters parameters;
    parameters.lowEnabled = parameters.highEnabled = false;
    for (auto& band : parameters.bands) band.sensitivityDb = 0.0f;
    auto moving = tone(48000, 1000.0f);
    auto baseline = moving;
    auto movingParameters = parameters;
    for (int offset = 0; offset < static_cast<int>(moving.size()); offset += 128)
    {
        if (offset >= 12288)
            movingParameters.bands[0].sensitivityDb = 11.0f + 0.15f * static_cast<float>((offset / 128) % 7);
        const auto count = std::min(128, static_cast<int>(moving.size()) - offset);
        float* movingChannels[] { moving.data() + offset };
        float* baselineChannels[] { baseline.data() + offset };
        movingEngine.process(movingChannels, 1, count, movingParameters);
        baselineEngine.process(baselineChannels, 1, count, parameters);
    }
    require(rms(moving, 36000) < 0.9f * rms(baseline, 36000),
            "Sensitivity changes every callback starved pending-bank publication.");
    for (const auto sample : moving)
        require(std::isfinite(sample) && std::abs(sample) < 1.0f,
                "Continuous sensitivity automation produced unsafe audio.");
    std::cout << "PASS continuously changing sensitivity completes raw-bank publication\n";
}


void testCutQParameterMapping()
{
    StillAudioProcessor processor;
    const std::array<float, 3> normalized { 0.0f, 0.25f, 1.0f };
    std::array<float, 3> expected {};
    for (size_t index = 0; index < expected.size(); ++index)
        expected[index] = 0.707f * std::pow(10.0f / 0.707f, normalized[index]);
    for (const auto* identifier : { "lowQ", "highQ" })
    {
        auto* parameter = processor.parameters.getParameter(identifier);
        require(parameter != nullptr, "Cut-Q mapping parameter is missing.");
        require(std::abs(parameter->convertFrom0to1(parameter->getDefaultValue()) - expected[0]) < 0.000001f,
                "Cut-Q default does not match the 0.707 minimum.");
        for (size_t index = 0; index < normalized.size(); ++index)
        {
            parameter->setValueNotifyingHost(normalized[index]);
            const auto actual = processor.parameters.getRawParameterValue(identifier)->load();
            require(std::abs(actual - expected[index]) < 0.000002f,
                    "Cut-Q normalized mapping differs from the logarithmic range.");
            require(std::abs(parameter->convertTo0to1(expected[index]) - normalized[index]) < 0.000001f,
                    "Cut-Q inverse normalized mapping differs from the logarithmic range.");
        }
    }

    auto legacyState = processor.parameters.copyState();
    auto changed = 0;
    for (auto child : legacyState)
        if (child.getProperty("id").toString() == "lowQ" || child.getProperty("id").toString() == "highQ")
        {
            child.setProperty("value", 0.7f, nullptr);
            ++changed;
        }
    require(changed == 2, "Legacy cut-Q fixture did not replace both stored values.");
    const auto legacyXml = legacyState.createXml();
    require(legacyXml != nullptr, "Legacy cut-Q state could not be serialized.");
    juce::MemoryBlock saved;
    juce::AudioProcessor::copyXmlToBinary(*legacyXml, saved);
    processor.setStateInformation(saved.getData(), static_cast<int>(saved.getSize()));
    const auto restored = processor.readParameters();
    require(std::abs(restored.lowQ - expected[0]) < 0.000001f
            && std::abs(restored.highQ - expected[0]) < 0.000001f,
            "Legacy 0.7 cut-Q state did not safely clamp to the corrected minimum.");
    auto oldParameters = restored;
    oldParameters.lowQ = oldParameters.highQ = 0.7f;
    const still::SensitivityCurve oldCurve(oldParameters, testSampleRate);
    const still::SensitivityCurve correctedCurve(restored, testSampleRate);
    for (const auto frequency : { 20.0, 125.0, 450.0, 1000.0, 12000.0, 16000.0, 20000.0 })
        require(std::isfinite(oldCurve.responseAt(frequency))
                && oldCurve.responseAt(frequency) == correctedCurve.responseAt(frequency),
                "Legacy direct-engine cut-Q values bypass the corrected lower bound.");
    std::cout << "PASS cut-Q normalized endpoints/interior and legacy 0.7 state compatibility\n";
}

void testState()
{
    StillAudioProcessor original;
    require(original.getParameters().size() == 49, "The oversampling parameter was not appended to the existing parameter layout.");
    const auto* lastParameter = dynamic_cast<juce::RangedAudioParameter*>(original.getParameters().getLast());
    require(lastParameter != nullptr && lastParameter->paramID == "oversampling",
            "Spectral oversampling changed existing host parameter indices.");
    require(original.readParameters().oversampling == 0, "Spectral oversampling must default to 1x.");
    auto* depth = original.parameters.getParameter("depth");
    depth->setValueNotifyingHost(depth->convertTo0to1(17.3f));
    original.parameters.getParameter("delta")->setValueNotifyingHost(1.0f);
    auto* low = original.parameters.getParameter("low");
    low->setValueNotifyingHost(low->convertTo0to1(450.0f));
    juce::MemoryBlock saved;
    original.getStateInformation(saved);
    StillAudioProcessor restored;
    restored.setStateInformation(saved.getData(), static_cast<int>(saved.getSize()));
    const auto values = restored.readParameters();
    require(std::abs(values.depth - 17.3f) < 0.01f && values.delta && std::abs(values.lowHz - 450.0f) < 0.1f,
            "APVTS state did not round-trip parameter values.");
    require(restored.getLatencySamples() == latency, "Processor latency differs from the tested engine delay.");
    for (int index = 0; index < original.getParameters().size(); ++index)
    {
        const auto position = static_cast<float>((index * 17 + 23) % 101) / 100.0f;
        auto* parameter = dynamic_cast<juce::RangedAudioParameter*>(original.getParameters()[index]);
        const auto normalized = parameter->convertTo0to1(parameter->convertFrom0to1(position));
        original.getParameters()[index]->setValueNotifyingHost(normalized);
    }
    original.getStateInformation(saved);
    restored.setStateInformation(saved.getData(), static_cast<int>(saved.getSize()));
    for (int index = 0; index < original.getParameters().size(); ++index)
    {
        const auto expected = original.getParameters()[index]->getValue();
        const auto actual = restored.getParameters()[index]->getValue();
        if (std::abs(expected - actual) >= 0.0001f)
            throw std::runtime_error("State restoration mismatch for " + original.getParameters()[index]->getName(128).toStdString()
                                     + ": " + std::to_string(expected) + " -> " + std::to_string(actual));
    }
    std::cout << "PASS APVTS state round-trip and processor latency\n";

    auto legacyState = original.parameters.copyState();
    legacyState.setProperty("schemaVersion", 2, nullptr);
    auto removedOversampling = false;
    for (int index = legacyState.getNumChildren(); --index >= 0;)
        if (legacyState.getChild(index).getProperty("id").toString() == "oversampling")
        {
            legacyState.removeChild(index, nullptr);
            removedOversampling = true;
        }
    require(removedOversampling, "Legacy-state fixture could not remove the oversampling parameter.");
    const auto legacyXml = legacyState.createXml();
    require(legacyXml != nullptr, "Legacy-state fixture could not be serialized.");
    juce::AudioProcessor::copyXmlToBinary(*legacyXml, saved);
    restored.parameters.getParameter("oversampling")->setValueNotifyingHost(1.0f);
    require(restored.readParameters().oversampling == 2, "Legacy-state test did not start from 4x oversampling.");
    restored.setStateInformation(saved.getData(), static_cast<int>(saved.getSize()));
    require(restored.readParameters().oversampling == 0
            && static_cast<int>(restored.parameters.state.getProperty("schemaVersion")) == 3,
            "Schema-2 state did not restore 1x oversampling and upgrade to schema 3.");
    for (int index = 0; index < 48; ++index)
        require(std::abs(original.getParameters()[index]->getValue() - restored.getParameters()[index]->getValue()) < 0.0001f,
                "Adding missing oversampling to legacy state changed an existing parameter.");
    std::cout << "PASS schema-2 state compatibility and 1x default after restoring over 4x\n";
}

void testBurstTail()
{
    constexpr auto maximumTailSamples = latency * 9;
    for (int oversampling = 0; oversampling < 3; ++oversampling)
    {
        still::ResonanceEngine engine;
        engine.prepare(testSampleRate);
        require(engine.getTailSamples() == maximumTailSamples, "Prepared 48 kHz engine reported an incorrect spectral tail.");
        still::Parameters parameters;
        parameters.oversampling = oversampling;
        parameters.depth = 18.0f;
        parameters.attack = 0.5f;
        parameters.release = 10.0f;
        auto signal = tone(maximumTailSamples + 8192);
        std::fill(signal.begin() + 1024, signal.end(), 0.0f);
        render(engine, signal, nullptr, parameters);
        for (size_t index = 1024 + maximumTailSamples; index < signal.size(); ++index)
            require(std::abs(signal[index]) < 0.0000001f, "Resonant burst exceeds the conservative reported spectral tail.");
    }
    StillAudioProcessor processor;
    processor.setRateAndBufferSizeDetails(testSampleRate, 512);
    processor.prepareToPlay(testSampleRate, 512);
    const auto reportedTail = processor.getTailLengthSeconds();
    const auto expectedTail = maximumTailSamples / testSampleRate;
    std::cout << "Tail report: actual=" << reportedTail << " expected=" << expectedTail
              << " sampleRate=" << processor.getSampleRate() << '\n';
    require(std::abs(reportedTail - expectedTail) < 0.000001,
            "Processor must report enough tail for the analysis frame and full maximum transform.");
    require(maximumTailSamples == 18432, "Conservative tail must cover the full 4x transform including its DC correction.");
    std::cout << "PASS 1x/2x/4x resonant bursts flush within the reported " << maximumTailSamples << "-sample tail\n";
}

void testResolutionAutomationAndSampleRates()
{
    for (const auto sampleRate : { 44100.0, 48000.0, 96000.0 })
    {
        still::ResonanceEngine engine;
        still::ResonanceEngine resetReference;
        engine.prepare(sampleRate);
        resetReference.prepare(sampleRate);
        const auto preparedLatency = static_cast<size_t>(engine.getLatencySamples());
        still::Parameters parameters;
        parameters.sidechain = true;
        auto signal = tone(static_cast<int>(preparedLatency) * 9);
        auto expected = signal;
        auto previousSegment = -1;
        for (int offset = 0; offset < static_cast<int>(signal.size()); offset += 79)
        {
            const auto segment = offset / (2 * static_cast<int>(preparedLatency));
            if (segment != previousSegment)
            {
                resetReference.prepare(sampleRate);
                previousSegment = segment;
            }
            parameters.resolution = segment % 4;
            const auto count = std::min(79, static_cast<int>(signal.size()) - offset);
            float* channels[] { signal.data() + offset };
            float* referenceChannels[] { expected.data() + offset };
            engine.process(channels, 1, count, parameters);
            resetReference.process(referenceChannels, 1, count, parameters);
            require(engine.getLatencySamples() == static_cast<int>(preparedLatency),
                    "Time-resolution automation changed prepared host latency.");
        }
        for (size_t index = 0; index < signal.size(); ++index)
            require(std::isfinite(signal[index]) && std::abs(signal[index] - expected[index]) < 0.000002f,
                    "Time-resolution automation did not match a fresh-engine reset at the same callback boundary.");
    }
    std::cout << "PASS resolution full-reset equivalence and 44.1/48/96 kHz prepared latency\n";
}

void testStereoModeAutomation()
{
    still::ResonanceEngine engine;
    engine.prepare(testSampleRate);
    still::Parameters parameters;
    parameters.depth = 18.0f;
    parameters.release = 10.0f;
    parameters.stereoLink = 0.0f;
    parameters.balance = 100.0f;
    auto left = tone(48000);
    auto right = left;
    const auto original = left;
    for (int offset = 0; offset < 48000; offset += 128)
    {
        parameters.stereoMode = offset >= 24000 ? 1 : 0;
        parameters.balance = offset >= 24000 ? 100.0f : -100.0f;
        float* channels[] { left.data() + offset, right.data() + offset };
        engine.process(channels, 2, std::min(128, 48000 - offset), parameters);
    }
    for (size_t index = 30000; index < left.size(); ++index)
        require(std::isfinite(left[index]) && std::isfinite(right[index])
                && std::abs(left[index] - original[index - latency]) < 0.000002f
                && std::abs(right[index] - original[index - latency]) < 0.000002f,
                "L/R-to-M/S switching leaked a previous attenuation state into the new basis.");
    std::cout << "PASS active-attenuation stereo-basis automation\n";
}

void testStereoBasisResetEquivalence()
{
    constexpr int switchOffset = 12288;
    for (const auto initialMode : { 0, 1 })
    {
        still::ResonanceEngine engine;
        still::ResonanceEngine resetReference;
        engine.prepare(testSampleRate);
        resetReference.prepare(testSampleRate);
        still::Parameters parameters;
        parameters.depth = 12.0f;
        parameters.attack = 0.0f;
        parameters.release = 10.0f;
        parameters.stereoLink = 0.0f;
        auto left = tone(32768, 1000.0f);
        auto right = tone(32768, 3300.0f);
        auto expectedLeft = left;
        auto expectedRight = right;
        auto maximumError = 0.0f;
        for (int offset = 0; offset < static_cast<int>(left.size()); offset += 128)
        {
            parameters.stereoMode = offset < switchOffset ? initialMode : 1 - initialMode;
            const auto count = std::min(128, static_cast<int>(left.size()) - offset);
            float* channels[] { left.data() + offset, right.data() + offset };
            engine.process(channels, 2, count, parameters);
            if (offset < switchOffset) continue;
            float* referenceChannels[] { expectedLeft.data() + offset, expectedRight.data() + offset };
            resetReference.process(referenceChannels, 2, count, parameters);
            for (int sample = offset; sample < offset + count; ++sample)
            {
                const auto index = static_cast<size_t>(sample);
                require(std::isfinite(left[index]) && std::isfinite(right[index]),
                        "Stereo basis reset generated non-finite audio.");
                maximumError = std::max({ maximumError, std::abs(left[index] - expectedLeft[index]),
                                         std::abs(right[index] - expectedRight[index]) });
            }
        }
        require(maximumError < 0.00002f,
                "Settled L/R-M/S switching did not reset detector, sensitivity, input and synthesis history.");
    }
    std::cout << "PASS settled stereo-basis switches match fresh-engine reset in both directions\n";
}

void testEnvelopeTiming()
{
    still::ResonanceEngine engine;
    engine.prepare(testSampleRate);
    still::Parameters parameters;
    parameters.lowEnabled = parameters.highEnabled = false;
    for (auto& band : parameters.bands) band.sensitivityDb = 0.0f;
    parameters.attack = 0.0f;
    const auto original = tone(12000);
    auto fast = original;
    render(engine, fast, nullptr, parameters);
    engine.reset();
    parameters.attack = 10.0f;
    auto slow = original;
    render(engine, slow, nullptr, parameters);
    require(rms(fast, 8000) < rms(original, 8000) * 0.8f && rms(slow, 8000) > rms(original, 8000) * 0.98f,
            "Slow attack must take seconds, rather than hundreds of milliseconds.");
    parameters.attack = 0.0f;
    parameters.depth = 6.0f;
    parameters.sidechain = true;
    auto key = tone(48000);
    std::fill(key.begin() + 12000, key.end(), 0.0f);
    auto fastRelease = tone(48000);
    auto slowRelease = fastRelease;
    for (auto* output : { &fastRelease, &slowRelease })
    {
        engine.reset();
        parameters.release = output == &fastRelease ? 0.0f : 10.0f;
        for (int offset = 0; offset < 48000; offset += 128)
        {
            float* main[] { output->data() + offset };
            const float* detector[] { key.data() + offset };
            engine.process(main, 1, std::min(128, 48000 - offset), parameters, detector, 1);
        }
    }
    require(rms(slowRelease, 36000) < rms(fastRelease, 36000) * 0.8f,
            "Slow release failed to retain reduction after the external key stopped.");
    std::cout << "PASS slow-attack scale and external-key release hold\n";
}

void testOversamplingIdentity()
{
    auto maximumError = 0.0f;
    for (const auto sampleRate : { 44100.0, 48000.0, 96000.0 })
        for (int oversampling = 0; oversampling < 3; ++oversampling)
            for (int resolution = 0; resolution < 4; ++resolution)
            {
                still::ResonanceEngine engine;
                engine.prepare(sampleRate);
                const auto preparedLatency = static_cast<size_t>(engine.getLatencySamples());
                still::Parameters parameters;
                parameters.sidechain = true;
                parameters.oversampling = oversampling;
                parameters.resolution = resolution;
                parameters.stereoMode = resolution % 2;
                auto left = tone(12288);
                auto right = tone(12288, 3046.875f);
                for (const auto position : { 0, 17, 511, 2047, 3800 })
                    left[static_cast<size_t>(position)] += 0.5f;
                const auto originalLeft = left;
                const auto originalRight = right;
                render(engine, left, &right, parameters, 83);
                for (size_t index = 0; index < left.size(); ++index)
                {
                    const auto expectedLeft = index < preparedLatency ? 0.0f : originalLeft[index - preparedLatency];
                    const auto expectedRight = index < preparedLatency ? 0.0f : originalRight[index - preparedLatency];
                    const auto error = std::max(std::abs(left[index] - expectedLeft), std::abs(right[index] - expectedRight));
                    require(std::isfinite(left[index]) && std::isfinite(right[index]) && error < 0.00002f,
                            "Spectral oversampling changed silent-detector unity or prepared frame latency.");
                    maximumError = std::max(maximumError, error);
                }
            }
    std::cout << "PASS 1x/2x/4x unity and latency across all time resolutions at 44.1/48/96 kHz, error "
              << maximumError << '\n';
}

void testOversamplingBlocksAndDelta()
{
    std::vector<float> firstMode;
    auto largestModeDifference = 0.0f;
    for (int oversampling = 0; oversampling < 3; ++oversampling)
    {
        still::Parameters parameters;
        parameters.oversampling = oversampling;
        parameters.depth = 12.0f;
        parameters.attack = 0.0f;
        parameters.lowEnabled = parameters.highEnabled = false;
        for (auto& band : parameters.bands) band.sensitivityDb = 0.0f;
        const auto original = tone(32000, 1003.17f);
        auto first = original;
        auto second = original;
        auto firstRight = original;
        for (auto& sample : firstRight) sample *= 0.3f;
        auto secondRight = firstRight;
        still::ResonanceEngine firstEngine;
        still::ResonanceEngine secondEngine;
        firstEngine.prepare(testSampleRate);
        secondEngine.prepare(testSampleRate);
        render(firstEngine, first, &firstRight, parameters, 17, latency);
        render(secondEngine, second, &secondRight, parameters, 1024, latency);
        require(first == second && firstRight == secondRight,
                "Warmed spectral oversampling output depends on host block partitioning.");
        require(rms(first, 16000) < rms(original, 16000) * 0.7f,
                "Spectral oversampling failed to suppress an isolated off-bin resonance.");
        for (size_t index = 0; index < first.size(); ++index)
            require(std::abs(firstRight[index] - first[index] * 0.3f) < 0.00002f,
                    "Spectral oversampling changed fully linked stereo balance.");
        if (oversampling == 0)
            firstMode = first;
        else
            for (size_t index = 16000; index < first.size(); ++index)
                largestModeDifference = std::max(largestModeDifference, std::abs(first[index] - firstMode[index]));

        for (const auto mix : { 37.0f, 100.0f })
        {
            parameters.mix = mix;
            parameters.delta = false;
            auto wet = original;
            firstEngine.reset();
            render(firstEngine, wet, nullptr, parameters, 43, latency);
            parameters.delta = true;
            auto delta = original;
            secondEngine.reset();
            render(secondEngine, delta, nullptr, parameters, 173, latency);
            for (size_t index = 0; index < wet.size(); ++index)
            {
                const auto expected = index < latency ? 0.0f : original[index - latency];
                require(std::isfinite(wet[index]) && std::isfinite(delta[index])
                        && std::abs(wet[index] + delta[index] - expected) < 0.00002f,
                        "Spectral oversampling wet plus delta did not reconstruct aligned dry.");
            }
        }
        firstEngine.reset();
        std::vector<float> silence(8192, 0.0f);
        render(firstEngine, silence, nullptr, parameters);
        for (const auto sample : silence)
            require(sample == 0.0f, "Spectral oversampling generated nonzero output from silence.");
    }
    require(largestModeDifference > 0.000001f, "Spectral oversampling selection did not change off-bin processing.");
    std::cout << "PASS 1x/2x/4x block partition, suppression, stereo link, mixed/delta identity and silence\n";
}

void testOversamplingAutomation()
{
    for (const auto silentDetector : { false, true })
    {
        still::ResonanceEngine engine;
        still::ResonanceEngine resetReference;
        engine.prepare(testSampleRate);
        resetReference.prepare(testSampleRate);
        still::Parameters parameters;
        parameters.sidechain = silentDetector;
        parameters.depth = 18.0f;
        parameters.attack = 0.0f;
        auto left = tone(48000, 1003.17f);
        auto right = tone(48000, 3046.875f);
        left[0] = 0.75f;
        const auto originalLeft = left;
        const auto originalRight = right;
        auto expectedLeft = originalLeft;
        auto expectedRight = originalRight;
        auto previousSegment = -1;
        for (int offset = 0; offset < static_cast<int>(left.size()); offset += 79)
        {
            const auto segment = offset / 4096;
            if (segment != previousSegment)
            {
                resetReference.prepare(testSampleRate);
                previousSegment = segment;
            }
            parameters.oversampling = segment % 3;
            parameters.resolution = segment % 4;
            parameters.stereoMode = segment % 2;
            const auto count = std::min(79, static_cast<int>(left.size()) - offset);
            float* channels[] { left.data() + offset, right.data() + offset };
            float* referenceChannels[] { expectedLeft.data() + offset, expectedRight.data() + offset };
            engine.process(channels, 2, count, parameters);
            resetReference.process(referenceChannels, 2, count, parameters);
        }
        for (size_t index = 0; index < left.size(); ++index)
        {
            require(std::isfinite(left[index]) && std::isfinite(right[index])
                    && std::abs(left[index]) < 1.0f && std::abs(right[index]) < 1.0f,
                    "Spectral oversampling automation produced non-finite audio or a large gain spike.");
            require(std::abs(left[index] - expectedLeft[index]) < 0.00002f
                    && std::abs(right[index] - expectedRight[index]) < 0.00002f,
                    "Hot spectral oversampling did not match a fresh-engine reset at the same callback boundary.");
        }
    }

    StillAudioProcessor processor;
    processor.setRateAndBufferSizeDetails(testSampleRate, 97);
    processor.prepareToPlay(testSampleRate, 97);
    juce::AudioBuffer<float> buffer(2, 97);
    juce::MidiBuffer midi;
    auto* oversampling = processor.parameters.getParameter("oversampling");
    require(oversampling != nullptr, "Processor oversampling automation parameter is missing.");
    for (int block = 0; block < 180; ++block)
    {
        const auto mode = (block / 19) % 3;
        oversampling->setValueNotifyingHost(oversampling->convertTo0to1(static_cast<float>(mode)));
        for (int sample = 0; sample < buffer.getNumSamples(); ++sample)
            for (int channel = 0; channel < buffer.getNumChannels(); ++channel)
                buffer.setSample(channel, sample, 0.2f * static_cast<float>(std::sin(0.13 * (block * 97 + sample))));
        processor.processBlock(buffer, midi);
        require(processor.readParameters().oversampling == mode && processor.getLatencySamples() == latency,
                "Processor oversampling automation changed latency or failed to reach the engine parameters.");
        for (int channel = 0; channel < buffer.getNumChannels(); ++channel)
            for (int sample = 0; sample < buffer.getNumSamples(); ++sample)
                require(std::isfinite(buffer.getSample(channel, sample)) && std::abs(buffer.getSample(channel, sample)) < 1.0f,
                        "Processor oversampling automation produced unsafe audio.");
    }
    std::cout << "PASS oversampling full-reset equivalence, quality/basis automation, finite bounds and processor latency\n";
}

void testActiveCausalPhase()
{
    constexpr int impulseOffset = 4800;
    constexpr int arrival = impulseOffset + latency;
    constexpr float impulseAmplitude = 0.5f;
    constexpr int sampleCount = 32768;
    const auto key = tone(sampleCount, 1000.0f);
    std::vector<float> firstMode;
    auto largestModeDifference = 0.0f;
    for (int oversampling = 0; oversampling < 3; ++oversampling)
    {
        still::ResonanceEngine engine;
        engine.prepare(testSampleRate);
        still::Parameters parameters;
        parameters.sidechain = true;
        parameters.oversampling = oversampling;
        std::vector<float> response(sampleCount, 0.0f);
        response[impulseOffset] = impulseAmplitude;
        for (int offset = 0; offset < sampleCount; offset += 127)
        {
            float* main[] { response.data() + offset };
            const float* detector[] { key.data() + offset };
            engine.process(main, 1, std::min(127, sampleCount - offset), parameters, detector, 1);
        }
        double totalEnergy = 0.0;
        double preEnergy = 0.0;
        double tailEnergy = 0.0;
        auto peakIndex = 0;
        for (int index = 0; index < sampleCount; ++index)
        {
            const auto value = response[static_cast<size_t>(index)];
            require(std::isfinite(value), "Active-sidechain impulse generated non-finite audio.");
            const auto energy = static_cast<double>(value) * value;
            totalEnergy += energy;
            if (index < arrival) preEnergy += energy;
            if (index > arrival) tailEnergy += energy;
            if (std::abs(value) > std::abs(response[static_cast<size_t>(peakIndex)])) peakIndex = index;
        }
        require(totalEnergy > 0.01 && preEnergy < totalEnergy * 0.0000001,
                "Active minimum-phase processing generated appreciable pre-latency impulse energy.");
        require(peakIndex == arrival, "Spectral oversampling moved the active impulse peak away from declared latency.");
        require(tailEnergy > totalEnergy * 0.00001 && tailEnergy > preEnergy * 1000.0,
                "Active impulse lacks the expected asymmetric causal suppression tail.");

        auto largestPhase = 0.0;
        auto keyMagnitude = 1.0;
        for (const auto frequency : { 900.0, 1000.0, 1100.0, 1200.0 })
        {
            std::complex<double> transfer {};
            for (int index = 0; index < sampleCount; ++index)
            {
                const auto angle = -2.0 * juce::MathConstants<double>::pi * frequency * (index - arrival) / testSampleRate;
                transfer += static_cast<double>(response[static_cast<size_t>(index)])
                    * std::complex<double>(std::cos(angle), std::sin(angle));
            }
            transfer /= impulseAmplitude;
            largestPhase = std::max(largestPhase, std::abs(std::arg(transfer)));
            if (frequency == 1000.0) keyMagnitude = std::abs(transfer);
        }
        require(keyMagnitude < 0.99, "Active-sidechain impulse failed to reveal a notch at the detector frequency.");
        require(largestPhase > 0.005, "Active suppression remained a real zero-phase mask instead of a causal complex response.");
        if (oversampling == 0)
            firstMode = response;
        else
            for (size_t index = 0; index < response.size(); ++index)
                largestModeDifference = std::max(largestModeDifference, std::abs(response[index] - firstMode[index]));
        std::cout << "Active impulse " << (1 << oversampling) << "x: pre-energy ratio=" << preEnergy / totalEnergy
                  << ", tail ratio=" << tailEnergy / totalEnergy << ", largest phase=" << largestPhase << " rad\n";
    }
    require(largestModeDifference > 0.0000001f, "Spectral oversampling did not affect the active causal impulse response.");
    std::cout << "PASS active-sidechain causal impulse, asymmetric tail, complex phase and fixed-latency quality modes\n";
}





void testOversamplingModeTransitions()
{
    const auto original = tone(49152, 1003.17f);
    const auto processSchedule = [&](int blockSize)
    {
        still::ResonanceEngine engine;
        engine.prepare(testSampleRate);
        still::Parameters parameters;
        parameters.depth = 12.0f;
        parameters.attack = 0.0f;
        parameters.release = 10.0f;
        auto signal = original;
        for (int segment = 0; segment < 12; ++segment)
        {
            parameters.oversampling = segment % 3;
            parameters.hard = segment % 2 != 0;
            const auto end = (segment + 1) * 4096;
            const auto settleEnd = segment * 4096 + latency / 2;
            for (int offset = segment * 4096; offset < end;)
            {
                const auto nextBlock = offset < settleEnd ? std::min(256, settleEnd - offset) : blockSize;
                const auto count = std::min(nextBlock, end - offset);
                float* channels[] { signal.data() + offset };
                engine.process(channels, 1, count, parameters);
                offset += count;
            }
        }
        return signal;
    };
    const auto smallBlocks = processSchedule(17);
    const auto largeBlocks = processSchedule(1024);
    auto maximumError = 0.0f;
    for (size_t sample = 0; sample < original.size(); ++sample)
    {
        require(std::isfinite(smallBlocks[sample]) && std::isfinite(largeBlocks[sample])
                && std::abs(smallBlocks[sample]) < 1.0f && std::abs(largeBlocks[sample]) < 1.0f,
                "Simultaneous spectral oversampling/Soft-Hard automation generated unsafe audio.");
        maximumError = std::max(maximumError, std::abs(smallBlocks[sample] - largeBlocks[sample]));
    }
    require(maximumError < 0.00002f, "Simultaneous spectral oversampling/Soft-Hard transitions depend on host block partition.");
    still::ResonanceEngine strongHistoryEngine;
    still::ResonanceEngine weakHistoryEngine;
    strongHistoryEngine.prepare(testSampleRate);
    weakHistoryEngine.prepare(testSampleRate);
    constexpr int warmupSamples = 24000;
    constexpr int transitionSamples = 32768;
    const auto continuousInput = tone(warmupSamples + transitionSamples, 1003.17f);
    auto strongHistory = std::vector<float>(continuousInput.begin(), continuousInput.begin() + warmupSamples);
    auto weakHistory = strongHistory;
    still::Parameters parameters;
    parameters.attack = 0.0f;
    parameters.depth = 18.0f;
    render(strongHistoryEngine, strongHistory, nullptr, parameters, 127);
    parameters.depth = -18.0f;
    render(weakHistoryEngine, weakHistory, nullptr, parameters, 127);
    require(rms(strongHistory, 12000) < rms(weakHistory, 12000) * 0.7f,
            "Mode-reset fixture did not establish distinct active Soft contrast histories.");
    parameters.hard = true;
    parameters.oversampling = 2;
    parameters.attack = parameters.release = 10.0f;
    auto fromStrongHistory = std::vector<float>(continuousInput.begin() + warmupSamples, continuousInput.end());
    auto fromWeakHistory = fromStrongHistory;
    render(strongHistoryEngine, fromStrongHistory, nullptr, parameters, 127);
    render(weakHistoryEngine, fromWeakHistory, nullptr, parameters, 127);
    auto historyError = 0.0f;
    for (int sample = still::ResonanceEngine::fftSize * 8; sample < transitionSamples; ++sample)
    {
        const auto strong = fromStrongHistory[static_cast<size_t>(sample)];
        const auto weak = fromWeakHistory[static_cast<size_t>(sample)];
        require(std::isfinite(strong) && std::isfinite(weak), "Mode-reset fixture generated non-finite audio.");
        historyError = std::max(historyError, std::abs(strong - weak));
    }
    require(historyError < 0.00002f,
            "Simultaneous spectral oversampling/Soft-Hard transition retained an incompatible previous contrast history.");
    std::cout << "PASS simultaneous oversampling/Soft-Hard transitions, maximum block error " << maximumError
              << ", post-reset history error " << historyError << '\n';
}

void testRateScaledGeometry()
{
    struct RateCase { double rate; int frame; };
    const std::array<RateCase, 12> cases {{
        { 48000.0, 2048 }, { 96000.0, 4096 }, { 44100.0, 2048 }, { 192000.0, 8192 },
        { 384000.0, 16384 }, { 8000.0, 2048 }, { 88200.0, 4096 }, { 176400.0, 8192 },
        { 352800.0, 16384 }, { 705600.0, 32768 }, { 768000.0, 32768 }, { 48000.0, 2048 }
    }};
    still::ResonanceEngine engine;
    StillAudioProcessor processor;
    for (const auto& fixture : cases)
    {
        engine.prepare(fixture.rate);
        require(engine.getLatencySamples() == fixture.frame && engine.getTailSamples() == fixture.frame * 9,
                "Prepared sample rate selected incorrect analysis-frame latency or tail.");
        require(engine.getTailSamples() <= still::ResonanceEngine::maximumTailSamples,
                "Prepared tail exceeds the preallocated maximum geometry.");
        processor.setRateAndBufferSizeDetails(fixture.rate, 257);
        processor.prepareToPlay(fixture.rate, 257);
        require(processor.getLatencySamples() == fixture.frame
                && std::abs(processor.getTailLengthSeconds() - fixture.frame * 9.0 / fixture.rate) < 0.000001,
                "Processor host latency or tail did not update after a sample-rate change.");
        still::Parameters parameters;
        parameters.sidechain = true;
        parameters.oversampling = 2;
        parameters.resolution = 0;
        std::vector<float> signal(static_cast<size_t>(fixture.frame * 3 + 33), 0.0f);
        for (const auto position : { 0, 17, fixture.frame - 1, fixture.frame + 17 })
            signal[static_cast<size_t>(position)] = 0.5f;
        const auto original = signal;
        render(engine, signal, nullptr, parameters, 257);
        for (size_t index = 0; index < signal.size(); ++index)
        {
            const auto expected = index < static_cast<size_t>(fixture.frame) ? 0.0f : original[index - fixture.frame];
            require(std::isfinite(signal[index]) && std::abs(signal[index] - expected) < 0.00002f,
                    "Rate-scaled 4x transform failed exact delayed-impulse reconstruction after re-prepare.");
        }
        engine.prepare(fixture.rate);
        parameters.sidechain = false;
        parameters.oversampling = 0;
        signal.resize(static_cast<size_t>(fixture.frame * 3));
        for (size_t sample = 0; sample < signal.size(); ++sample)
            signal[sample] = static_cast<float>(0.125 * std::sin(juce::MathConstants<double>::twoPi * 64.0
                * static_cast<double>(sample) / fixture.frame));
        render(engine, signal, nullptr, parameters, 257);
        auto spectrumPeak = -120.0f;
        int peakIndex = 0;
        for (int index = 0; index < still::ResonanceEngine::displaySize; ++index)
            if (engine.getSpectrum(index) > spectrumPeak)
            {
                spectrumPeak = engine.getSpectrum(index);
                peakIndex = index;
            }
        require(std::abs(spectrumPeak - 20.0 * std::log10(0.125)) < 0.02,
                "Sample-rate re-prepare retained an incorrect Hann sum or detector normalization.");
        const double toneHz = 64.0 * engine.getSampleRate() / fixture.frame;
        const double expectedIndex = (still::ResonanceEngine::displaySize - 1)
            * std::log(toneHz / 20.0) / std::log(1000.0);
        require(std::abs(peakIndex - expectedIndex) <= 1.0,
                "Spectrum peak has moved away from the input frequency on the editor's log axis.");
        for (const auto sample : signal)
            require(std::isfinite(sample) && std::abs(sample) < 0.5f, "Rate-scaled active processing generated unsafe audio.");
    }
    for (const auto rate : { 352800.0, 768000.0 })
    {
        engine.prepare(rate);
        const int frame = rate == 352800.0 ? 16384 : 32768;
        require(engine.getLatencySamples() == frame && engine.getTailSamples() == frame * 9,
                "Maximum-rate frame or tail crossed its rate-specific boundary.");
    }
    engine.prepare(std::numeric_limits<double>::infinity());
    require(engine.getLatencySamples() == 2048 && engine.getSampleRate() == 44100.0,
            "Invalid preparation rate did not restore safe default geometry.");
    std::cout << "PASS ten sample rates to 768 kHz: latency, tail, 4x identity, frequency axis, normalization and repeated prepare\n";
}

void testHighRateRoutingAndTail()
{
    constexpr double highRate = 96000.0;
    constexpr int expectedLatency = 4096;
    for (int oversampling = 0; oversampling < 3; ++oversampling)
    {
        still::ResonanceEngine wetEngine;
        still::ResonanceEngine deltaEngine;
        wetEngine.prepare(highRate);
        deltaEngine.prepare(highRate);
        still::Parameters parameters;
        parameters.oversampling = oversampling;
        parameters.depth = 18.0f;
        parameters.attack = 0.0f;
        parameters.mix = 37.0f;
        parameters.lowEnabled = parameters.highEnabled = false;
        for (auto& band : parameters.bands) band.sensitivityDb = 0.0f;
        std::vector<float> original(expectedLatency * 6);
        for (size_t sample = 0; sample < original.size(); ++sample)
            original[sample] = static_cast<float>(0.2 * std::sin(juce::MathConstants<double>::twoPi
                * 1003.17 * static_cast<double>(sample) / highRate));
        auto wet = original;
        auto delta = original;
        render(wetEngine, wet, nullptr, parameters, 43, expectedLatency);
        parameters.delta = true;
        render(deltaEngine, delta, nullptr, parameters, 173, expectedLatency);
        for (size_t index = 0; index < original.size(); ++index)
        {
            const auto dry = index < expectedLatency ? 0.0f : original[index - expectedLatency];
            require(std::isfinite(wet[index]) && std::isfinite(delta[index])
                    && std::abs(wet[index] + delta[index] - dry) < 0.00002f,
                    "96 kHz wet plus delta failed to reconstruct the 4096-sample delayed dry path.");
        }
        require(rms(wet, expectedLatency * 4) < rms(original, expectedLatency * 4) * 0.95f,
                "96 kHz routing fixture did not exercise active suppression.");
    }
    still::ResonanceEngine engine;
    engine.prepare(highRate);
    still::Parameters parameters;
    parameters.depth = 18.0f;
    parameters.attack = 0.0f;
    parameters.release = 10.0f;
    parameters.oversampling = 2;
    parameters.resolution = 0;
    constexpr int burstSamples = 2048;
    const auto tailSamples = engine.getTailSamples();
    std::vector<float> burst(static_cast<size_t>(burstSamples + tailSamples + expectedLatency), 0.0f);
    for (int sample = 0; sample < burstSamples; ++sample)
        burst[static_cast<size_t>(sample)] = static_cast<float>(0.2 * std::sin(juce::MathConstants<double>::twoPi
            * 1000.0 * sample / highRate));
    render(engine, burst, nullptr, parameters, 257);
    for (size_t sample = 0; sample < burst.size(); ++sample)
    {
        require(std::isfinite(burst[sample]), "96 kHz resonant burst generated non-finite output.");
        if (sample >= static_cast<size_t>(burstSamples + tailSamples))
            require(std::abs(burst[sample]) < 0.0000001f, "96 kHz resonant burst exceeded the prepared conservative tail.");
    }
    std::cout << "PASS 96 kHz active 1x/2x/4x mixed/delta identity and 4x burst-tail flush\n";
}

void testMaximumTransformSwitches()
{
    constexpr int maximumFrame = 16384;
    const std::array<int, 5> modes { 2, 0, 1, 2, 0 };
    std::vector<float> original(maximumFrame * modes.size());
    for (size_t sample = 0; sample < original.size(); ++sample)
        original[sample] = static_cast<float>(0.2 * std::sin(juce::MathConstants<double>::twoPi
            * 1003.17 * static_cast<double>(sample) / 384000.0));
    const auto processSchedule = [&](int blockSize)
    {
        still::ResonanceEngine engine;
        engine.prepare(384000.0);
        still::Parameters parameters;
        parameters.depth = 18.0f;
        parameters.attack = 0.0f;
        parameters.release = 10.0f;
        parameters.resolution = 0;
        auto signal = original;
        for (size_t segment = 0; segment < modes.size(); ++segment)
        {
            parameters.oversampling = modes[segment];
            const auto begin = static_cast<int>(segment) * maximumFrame;
            const auto end = begin + maximumFrame;
            const auto settleEnd = begin + maximumFrame / 2;
            for (int offset = begin; offset < end;)
            {
                const auto nextBlock = offset < settleEnd ? std::min(256, settleEnd - offset) : blockSize;
                const auto count = std::min(nextBlock, end - offset);
                float* channels[] { signal.data() + offset };
                engine.process(channels, 1, count, parameters);
                offset += count;
            }
        }
        return signal;
    };
    const auto smallBlocks = processSchedule(79);
    const auto largeBlocks = processSchedule(4096);
    auto maximumError = 0.0f;
    for (size_t sample = 0; sample < original.size(); ++sample)
    {
        require(std::isfinite(smallBlocks[sample]) && std::isfinite(largeBlocks[sample])
                && std::abs(smallBlocks[sample]) < 1.0f && std::abs(largeBlocks[sample]) < 1.0f,
                "Maximum-sized spectral switching overflowed or generated unsafe audio.");
        maximumError = std::max(maximumError, std::abs(smallBlocks[sample] - largeBlocks[sample]));
    }
    require(maximumError < 0.00002f, "Maximum-sized spectral switching depends on host block partition.");
    std::cout << "PASS maximum 131072-point transform switching, block error " << maximumError << '\n';
}







void testIndependentChannelMaskReuse()
{
    for (const auto rate : { 48000.0, 96000.0 })
    {
        still::ResonanceEngine stereo, monoLeft, monoRight;
        stereo.prepare(rate);
        monoLeft.prepare(rate);
        monoRight.prepare(rate);
        still::Parameters parameters;
        parameters.oversampling = 2;
        parameters.resolution = 3;
        parameters.stereoLink = 0.0f;
        parameters.depth = 12.0f;
        parameters.hard = rate == 96000.0;
        std::array<float, 256> left {}, right {}, independentLeft {}, independentRight {};
        auto distinctOutputObserved = false;
        for (int block = 0; block < 64; ++block)
        {
            parameters.delta = block >= 16 && block < 32;
            parameters.trimDb = block >= 16 ? 6.0f : 0.0f;
            parameters.mix = block >= 24 ? 63.0f : 100.0f;
            for (int sample = 0; sample < 256; ++sample)
            {
                const auto time = static_cast<double>(block * 256 + sample) / rate;
                left[static_cast<size_t>(sample)] = static_cast<float>(0.15 * std::sin(juce::MathConstants<double>::twoPi * 997.0 * time)
                    + 0.05 * std::sin(juce::MathConstants<double>::twoPi * 7011.0 * time));
                right[static_cast<size_t>(sample)] = block < 32 ? left[static_cast<size_t>(sample)]
                    : static_cast<float>(0.11 * std::sin(juce::MathConstants<double>::twoPi * 3503.0 * time + 0.3));
            }
            independentLeft = left;
            independentRight = right;
            float* stereoChannels[] { left.data(), right.data() };
            float* leftChannel[] { independentLeft.data() };
            float* rightChannel[] { independentRight.data() };
            stereo.process(stereoChannels, 2, 256, parameters);
            monoLeft.process(leftChannel, 1, 256, parameters);
            monoRight.process(rightChannel, 1, 256, parameters);
            require(std::memcmp(left.data(), independentLeft.data(), sizeof(left)) == 0
                    && std::memcmp(right.data(), independentRight.data(), sizeof(right)) == 0,
                    "Shared or distinct stereo masks must exactly match independent mono processing with link disabled.");
            if (block > 48)
                for (int sample = 0; sample < 256; ++sample)
                    distinctOutputObserved = distinctOutputObserved
                        || std::abs(left[static_cast<size_t>(sample)] - right[static_cast<size_t>(sample)]) > 0.01f;
        }
        require(distinctOutputObserved, "Distinct stereo-mask stimulus must produce distinct outputs.");
    }
    std::cout << "PASS active shared/distinct masks match independent mono, including mix/trim/delta\n";
}

void testFullLinkHistoryAndSensitivityGuards()
{
    juce::ScopedNoDenormals noDenormals;
    still::ResonanceEngine linked, independent;
    linked.prepare(testSampleRate);
    independent.prepare(testSampleRate);
    still::Parameters parameters;
    parameters.hard = true;
    parameters.depth = 18.0f;
    parameters.attack = 0.0f;
    parameters.release = 10.0f;
    parameters.sidechain = true;
    parameters.lowEnabled = parameters.highEnabled = false;
    for (auto& band : parameters.bands) band.sensitivityDb = 0.0f;
    std::array<float, 256> left {}, right {}, expectedLeft {}, expectedRight {}, keyLeft {}, keyRight {};
    auto maximumHistoryError = 0.0f;
    auto historyAsymmetry = 0.0f;
    constexpr auto warmBlocks = 48;
    constexpr auto settlingBlocks = 480;
    for (int block = 0; block < warmBlocks + settlingBlocks + 32; ++block)
    {
        for (int sample = 0; sample < 256; ++sample)
        {
            const auto phase = juce::MathConstants<double>::twoPi * 997.0 * (block * 256 + sample) / testSampleRate;
            const auto value = static_cast<float>(std::sin(phase));
            left[static_cast<size_t>(sample)] = right[static_cast<size_t>(sample)] = 0.15f * value;
            keyLeft[static_cast<size_t>(sample)] = block < warmBlocks ? 0.3f * value : 0.0f;
            keyRight[static_cast<size_t>(sample)] = block < warmBlocks ? 0.01f * value : 0.0f;
        }
        expectedLeft = left;
        expectedRight = right;
        const auto measuring = block >= warmBlocks + settlingBlocks;
        float* actualChannels[] { left.data(), right.data() };
        float* expectedChannels[] { expectedLeft.data(), expectedRight.data() };
        const float* detector[] { keyLeft.data(), keyRight.data() };
        parameters.stereoLink = 0.0f;
        independent.process(expectedChannels, 2, 256, parameters, detector, 2);
        parameters.stereoLink = measuring ? 100.0f : 0.0f;
        linked.process(actualChannels, 2, 256, parameters, detector, 2);
        if (measuring)
            for (int sample = 0; sample < 256; ++sample)
            {
                const auto position = static_cast<size_t>(sample);
                maximumHistoryError = std::max({ maximumHistoryError, std::abs(left[position] - expectedLeft[position]),
                                                std::abs(right[position] - expectedRight[position]) });
                historyAsymmetry = std::max(historyAsymmetry, std::abs(expectedLeft[position] - expectedRight[position]));
            }
    }
    require(historyAsymmetry > 0.001f, "Full-link history guard did not retain distinct slow-release contrast histories.");
    require(maximumHistoryError < 0.000002f, "Full link incorrectly shared distinct previous contrast histories.");

    linked.prepare(testSampleRate);
    independent.prepare(testSampleRate);
    parameters = {};
    parameters.depth = 12.0f;
    parameters.attack = 0.0f;
    parameters.bands[0].frequency = 937.5f;
    auto maximumSensitivityError = 0.0f;
    auto sensitivityAsymmetry = 0.0f;
    for (int block = 0; block < 96; ++block)
    {
        const auto segment = block / 32;
        parameters.bands[0].sensitivityDb = segment == 0 ? 12.0f : segment == 1 ? 0.0f : 9.0f;
        parameters.bands[0].balance = segment == 0 ? 85.0f : segment == 1 ? 0.0f : -80.0f;
        parameters.balance = segment == 0 ? 0.0f : segment == 1 ? 65.0f : -45.0f;
        parameters.hard = segment == 2;
        parameters.oversampling = segment == 2 ? 2 : 0;
        parameters.resolution = segment == 2 ? 2 : 1;
        for (int sample = 0; sample < 256; ++sample)
        {
            const auto time = static_cast<double>(block * 256 + sample) / testSampleRate;
            left[static_cast<size_t>(sample)] = right[static_cast<size_t>(sample)]
                = static_cast<float>(0.15 * std::sin(juce::MathConstants<double>::twoPi * 937.5 * time)
                    + 0.08 * std::sin(juce::MathConstants<double>::twoPi * 3046.875 * time));
        }
        expectedLeft = left;
        expectedRight = right;
        float* actualChannels[] { left.data(), right.data() };
        float* expectedChannels[] { expectedLeft.data(), expectedRight.data() };
        parameters.stereoLink = 0.0f;
        independent.process(expectedChannels, 2, 256, parameters);
        parameters.stereoLink = 100.0f;
        linked.process(actualChannels, 2, 256, parameters);
        for (int sample = 0; sample < 256; ++sample)
        {
            const auto position = static_cast<size_t>(sample);
            maximumSensitivityError = std::max({ maximumSensitivityError, std::abs(left[position] - expectedLeft[position]),
                                                std::abs(right[position] - expectedRight[position]) });
            sensitivityAsymmetry = std::max(sensitivityAsymmetry, std::abs(expectedLeft[position] - expectedRight[position]));
        }
    }
    require(sensitivityAsymmetry > 0.01f, "Full-link sensitivity guard did not generate distinct channel responses.");
    require(maximumSensitivityError < 0.000002f, "Full link incorrectly shared asymmetric sensitivities or channel weights.");
    std::cout << "PASS full-link history/sensitivity/weight guards, errors=" << maximumHistoryError << '/'
              << maximumSensitivityError << ", required asymmetry=" << historyAsymmetry << '/' << sensitivityAsymmetry << '\n';
}

void testDetectorSpectrumAliasHistories()
{
    juce::ScopedNoDenormals noDenormals;
    auto maximumError = 0.0f;
    for (const auto rate : { 48000.0, 96000.0 })
    {
        still::ResonanceEngine stereo, firstReference, secondReference;
        stereo.prepare(rate);
        firstReference.prepare(rate);
        secondReference.prepare(rate);
        still::Parameters parameters;
        parameters.stereoLink = 0.0f;
        parameters.depth = 12.0f;
        parameters.oversampling = 2;
        parameters.resolution = 1;
        parameters.hard = rate == 96000.0;
        std::array<float, 256> left {}, right {}, first {}, second {}, keyLeft {}, keyRight {}, firstKey {}, secondKey {};
        auto previousMidSide = false;
        for (int block = 0; block < 192; ++block)
        {
            const auto stage = block / 24;
            const auto midSide = stage >= 3 && stage <= 5;
            if (midSide != previousMidSide)
            {
                firstReference.reset();
                secondReference.reset();
                previousMidSide = midSide;
            }
            parameters.stereoMode = midSide ? 1 : 0;
            parameters.sidechain = stage != 7;
            for (int sample = 0; sample < 256; ++sample)
            {
                const auto position = static_cast<size_t>(sample);
                const auto time = static_cast<double>(block * 256 + sample) / rate;
                left[position] = static_cast<float>(0.15 * std::sin(juce::MathConstants<double>::twoPi * 997.0 * time)
                    + 0.04 * std::cos(juce::MathConstants<double>::twoPi * 7021.0 * time));
                right[position] = static_cast<float>(0.13 * std::sin(juce::MathConstants<double>::twoPi * 3049.0 * time + 0.4));
                const auto leftMatches = stage == 0 || stage == 1 || stage == 3 || stage == 4 || stage == 6;
                const auto rightMatches = stage == 0 || stage == 2 || stage == 3 || stage == 6;
                keyLeft[position] = leftMatches ? left[position] : left[position] * 0.37f;
                keyRight[position] = rightMatches ? right[position] : right[position] * 1.71f;
                first[position] = midSide ? left[position] + right[position] : left[position];
                second[position] = midSide ? left[position] - right[position] : right[position];
                firstKey[position] = midSide ? keyLeft[position] + keyRight[position] : keyLeft[position];
                secondKey[position] = midSide ? keyLeft[position] - keyRight[position] : keyRight[position];
            }
            float* actual[] { left.data(), right.data() };
            float* expectedFirst[] { first.data() };
            float* expectedSecond[] { second.data() };
            const float* detector[] { keyLeft.data(), keyRight.data() };
            const float* firstDetector[] { firstKey.data() };
            const float* secondDetector[] { secondKey.data() };
            stereo.process(actual, 2, 256, parameters, detector, 2);
            firstReference.process(expectedFirst, 1, 256, parameters, firstDetector, 1);
            secondReference.process(expectedSecond, 1, 256, parameters, secondDetector, 1);
            for (int sample = 0; sample < 256; ++sample)
            {
                const auto position = static_cast<size_t>(sample);
                const auto expectedLeft = midSide ? (first[position] + second[position]) * 0.5f : first[position];
                const auto expectedRight = midSide ? (first[position] - second[position]) * 0.5f : second[position];
                require(std::isfinite(left[position]) && std::isfinite(right[position]), "Detector spectrum alias produced nonfinite audio.");
                maximumError = std::max({ maximumError, std::abs(left[position] - expectedLeft), std::abs(right[position] - expectedRight) });
            }
        }
    }
    require(maximumError < 0.000002f, "Detector spectrum reuse changed mixed/all-match history or LR/MS routing.");
    std::cout << "PASS detector all/mixed/no-match histories and LR/MS switches versus independent references, error=" << maximumError << '\n';
}

void testConcurrentIndependentEngines()
{
    const auto renderSequence = [](double rate, std::uint32_t initialNoiseState)
    {
        juce::ScopedNoDenormals noDenormals;
        still::ResonanceEngine engine;
        engine.prepare(rate);
        const auto frame = engine.getLatencySamples();
        std::vector<float> result(static_cast<size_t>(frame * 6));
        std::array<float, 256> left {}, right {}, keyLeft {}, keyRight {};
        still::Parameters parameters;
        parameters.oversampling = 2;
        parameters.resolution = 3;
        auto noiseState = initialNoiseState;
        for (int offset = 0; offset < frame * 3; offset += 256)
        {
            const auto stage = offset / frame;
            parameters.hard = stage > 0;
            parameters.attack = stage == 1 ? 0.0f : 7.0f;
            parameters.release = stage == 1 ? 9.0f : 0.0f;
            parameters.sidechain = stage > 0;
            parameters.bands[0].balance = stage == 1 ? 40.0f : -25.0f;
            parameters.bands[0].sensitivityDb = 9.0f;
            parameters.oversampling = stage == 2 ? 0 : 2;
            parameters.resolution = stage == 2 ? 1 : 3;
            parameters.delta = stage == 2;
            for (int sample = 0; sample < 256; ++sample)
            {
                noiseState ^= noiseState << 13;
                noiseState ^= noiseState >> 17;
                noiseState ^= noiseState << 5;
                const auto noise = static_cast<float>(0.04 * (static_cast<double>(noiseState) * (2.0 / 4294967295.0) - 1.0));
                const auto time = static_cast<double>(offset + sample) / rate;
                left[static_cast<size_t>(sample)] = noise + static_cast<float>(0.14 * std::sin(juce::MathConstants<double>::twoPi * 997.0 * time));
                right[static_cast<size_t>(sample)] = -noise + static_cast<float>(0.09 * std::sin(juce::MathConstants<double>::twoPi * 5017.0 * time));
                keyLeft[static_cast<size_t>(sample)] = left[static_cast<size_t>(sample)] * 1.3f;
                keyRight[static_cast<size_t>(sample)] = right[static_cast<size_t>(sample)] * 0.7f;
            }
            float* channels[] { left.data(), right.data() };
            const float* detector[] { keyLeft.data(), keyRight.data() };
            engine.process(channels, 2, 256, parameters, detector, 2);
            for (int sample = 0; sample < 256; ++sample)
            {
                require(std::isfinite(left[static_cast<size_t>(sample)]) && std::isfinite(right[static_cast<size_t>(sample)]),
                        "Concurrent-engine stimulus produced nonfinite output.");
                result[static_cast<size_t>((offset + sample) * 2)] = left[static_cast<size_t>(sample)];
                result[static_cast<size_t>((offset + sample) * 2 + 1)] = right[static_cast<size_t>(sample)];
            }
        }
        return result;
    };
    for (const auto rate : { 96000.0, 384000.0 })
    {
        constexpr std::uint32_t firstSeed = 0x3c6ef372u;
        constexpr std::uint32_t secondSeed = 0xa54ff53au;
        const auto expectedFirst = renderSequence(rate, firstSeed);
        const auto expectedSecond = renderSequence(rate, secondSeed);
        std::promise<void> start;
        const auto gate = start.get_future().share();
        auto first = std::async(std::launch::async, [&, gate] { gate.wait(); return renderSequence(rate, firstSeed); });
        auto second = std::async(std::launch::async, [&, gate] { gate.wait(); return renderSequence(rate, secondSeed); });
        start.set_value();
        require(first.get() == expectedFirst && second.get() == expectedSecond,
                "Concurrent independent engines changed output, indicating shared mutable transform scratch.");
    }
    std::cout << "PASS concurrent independent engines exactly match sequential 96/384 kHz renders through hot 4x/1x changes\n";
}

void testRealFftPlanContract()
{
    juce::ScopedNoDenormals noDenormals;
    const auto& plan = still::RealFftPlan::shared();
    const auto& referencePlan = still::FftPlan::shared();
    struct alignas(16) Workspace { std::array<float, still::RealFftPlan::maximumSize + 8> values {}; };
    auto workspace = std::make_unique<Workspace>();
    auto scratch = std::make_unique<Workspace>();
    double maximumForwardError = 0.0;
    double maximumInverseError = 0.0;
    double maximumRoundTripError = 0.0;
    for (int size = still::RealFftPlan::minimumSize; size <= still::RealFftPlan::maximumSize; size *= 2)
        for (int stimulus = 0; stimulus < 4; ++stimulus)
        {
            std::vector<std::complex<float>> original(static_cast<size_t>(size + 8), { 1234.5f, -6789.0f });
            std::uint32_t noiseState = 0x510e527fu;
            for (int index = 0; index < size; ++index)
            {
                noiseState ^= noiseState << 13;
                noiseState ^= noiseState >> 17;
                noiseState ^= noiseState << 5;
                const auto noise = static_cast<float>(static_cast<double>(noiseState) * (2.0 / 4294967295.0) - 1.0);
                const auto value = stimulus == 0 ? noise : stimulus == 1 ? 1.0f
                    : stimulus == 2 ? (index % 2 == 0 ? 1.0f : -1.0f) : (index == 0 ? 1.0f : 0.0f);
                original[static_cast<size_t>(index)] = { value, 0.0f };
            }
            auto actual = original;
            auto expected = original;
            workspace->values.fill(0.125f);
            scratch->values.fill(-0.25f);
            require(plan.perform(actual.data(), size, false, workspace->values.data(), scratch->values.data()),
                    "Real FFT rejected valid aligned production geometry.");
            auto nonredundant = original;
            require(plan.perform(nonredundant.data(), size, false, workspace->values.data(), scratch->values.data(), false),
                    "Real FFT rejected valid nonredundant forward geometry.");
            for (int bin = 0; bin <= size / 2; ++bin)
                require(nonredundant[static_cast<size_t>(bin)] == actual[static_cast<size_t>(bin)],
                        "Nonredundant forward FFT differs from the default positive-frequency result.");
            for (int bin = size / 2 + 1; bin < size + 8; ++bin)
                require(nonredundant[static_cast<size_t>(bin)] == original[static_cast<size_t>(bin)],
                        "Nonredundant forward FFT modified unused negative-frequency storage or output guards.");
            referencePlan.performScalar(expected.data(), size, false);
            double forwardDifference = 0.0, forwardEnergy = 0.0;
            for (int bin = 0; bin < size; ++bin)
            {
                const auto position = static_cast<size_t>(bin);
                forwardDifference += static_cast<double>(std::norm(actual[position] - expected[position]));
                forwardEnergy += static_cast<double>(std::norm(expected[position]));
                require(std::isfinite(actual[position].real()) && std::isfinite(actual[position].imag()),
                        "Real FFT produced nonfinite forward output.");
            }
            maximumForwardError = std::max(maximumForwardError, std::sqrt(forwardDifference / forwardEnergy));
            require(actual[0].imag() == 0.0f && actual[static_cast<size_t>(size / 2)].imag() == 0.0f,
                    "Real FFT DC/Nyquist endpoints must be explicitly real.");
            for (int bin = 1; bin < size / 2; ++bin)
                require(actual[static_cast<size_t>(size - bin)] == std::conj(actual[static_cast<size_t>(bin)]),
                        "Real FFT must publish an exactly Hermitian full spectrum.");
            if (stimulus == 1 || stimulus == 2)
            {
                const auto endpoint = stimulus == 1 ? 0 : size / 2;
                require(actual[static_cast<size_t>(endpoint)] == std::complex<float>(static_cast<float>(size), 0.0f),
                        "Real FFT swapped or mis-scaled the packed DC/Nyquist endpoints.");
                for (int bin = 0; bin < size; ++bin)
                    if (bin != endpoint)
                        require(std::abs(actual[static_cast<size_t>(bin)]) < 0.000002f,
                                "Pure DC/Nyquist input leaked into an incorrect frequency bin.");
            }
            if (stimulus == 3)
                for (int bin = 0; bin < size; ++bin)
                    require(std::abs(actual[static_cast<size_t>(bin)] - std::complex<float>(1.0f, 0.0f)) < 0.000002f,
                            "Unit impulse real FFT did not produce unit frequency response.");
            expected = actual;
            std::vector<std::complex<float>> poisonedNegativeHalf;
            if (stimulus == 0)
            {
                poisonedNegativeHalf = actual;
                for (int bin = size / 2 + 1; bin < size; ++bin)
                    poisonedNegativeHalf[static_cast<size_t>(bin)] = bin % 2 == 0
                        ? std::complex<float>(std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity())
                        : std::complex<float>(12345.5f, -6789.0f);
            }
            referencePlan.performScalar(expected.data(), size, true);
            require(plan.perform(actual.data(), size, true, workspace->values.data(), scratch->values.data()),
                    "Real FFT rejected valid Hermitian inverse geometry.");
            require(plan.perform(nonredundant.data(), size, true, workspace->values.data(), scratch->values.data(), false),
                    "Real FFT rejected nonredundant inverse geometry.");
            require(nonredundant == actual,
                    "Nonredundant FFT round-trip differs from the full-Hermitian default path.");
            if (stimulus == 0)
            {
                require(plan.perform(poisonedNegativeHalf.data(), size, true, workspace->values.data(), scratch->values.data()),
                        "Real FFT rejected its nonredundant-half inverse input.");
                require(poisonedNegativeHalf == actual,
                        "Real FFT inverse consumed the unused negative-frequency half or changed its output guards.");
            }
            double inverseDifference = 0.0, inverseEnergy = 0.0;
            for (int index = 0; index < size; ++index)
            {
                const auto position = static_cast<size_t>(index);
                inverseDifference += static_cast<double>(std::norm(actual[position] - expected[position]));
                inverseEnergy += static_cast<double>(std::norm(expected[position]));
                maximumRoundTripError = std::max(maximumRoundTripError,
                    static_cast<double>(std::abs(actual[position] - original[position])));
                require(std::isfinite(actual[position].real()) && actual[position].imag() == 0.0f,
                        "Real FFT inverse must return finite real samples.");
            }
            maximumInverseError = std::max(maximumInverseError, std::sqrt(inverseDifference / inverseEnergy));
            for (int index = size; index < size + 8; ++index)
                require(actual[static_cast<size_t>(index)] == original[static_cast<size_t>(index)]
                        && workspace->values[static_cast<size_t>(index)] == 0.125f
                        && scratch->values[static_cast<size_t>(index)] == -0.25f,
                        "Real FFT overwrote caller-buffer or aligned-workspace guards.");
        }
    require(maximumForwardError < 0.000002 && maximumInverseError < 0.000002 && maximumRoundTripError < 0.000004,
            "Real FFT exceeds the scalar-reference numerical bounds.");

    std::array<std::complex<float>, 8> buffer;
    buffer.fill({ 0.25f, -0.5f });
    const auto originalBuffer = buffer;
    workspace->values.fill(0.125f);
    scratch->values.fill(-0.25f);
    const auto rejected = [&](std::complex<float>* values, int size, float* work, float* temporary)
    {
        require(!plan.perform(values, size, false, work, temporary), "Real FFT accepted invalid geometry or workspace.");
    };
    for (const auto size : { 0, 1, 2048, 4097, still::RealFftPlan::maximumSize * 2 })
        rejected(buffer.data(), size, workspace->values.data(), scratch->values.data());
    rejected(nullptr, 4096, workspace->values.data(), scratch->values.data());
    rejected(buffer.data(), 4096, nullptr, scratch->values.data());
    rejected(buffer.data(), 4096, workspace->values.data(), nullptr);
    rejected(buffer.data(), 4096, workspace->values.data(), workspace->values.data());
    rejected(buffer.data(), 4096, workspace->values.data() + 1, scratch->values.data());
    rejected(buffer.data(), 4096, workspace->values.data(), scratch->values.data() + 1);
    require(buffer == originalBuffer
            && std::all_of(workspace->values.begin(), workspace->values.end(), [](float value) { return value == 0.125f; })
            && std::all_of(scratch->values.begin(), scratch->values.end(), [](float value) { return value == -0.25f; }),
            "Rejected real FFT call must leave all caller memory untouched.");
    std::cout << "PASS production real FFT endpoints/guards through 131072, relative errors=" << maximumForwardError
              << '/' << maximumInverseError << ", round-trip=" << maximumRoundTripError << '\n';
}

void testFftPlanScalarEquivalence()
{
    const auto& plan = still::FftPlan::shared();
    double maximumRoundTripError = 0.0;
    for (int size = 4096; size <= still::FftPlan::maximumSize; size *= 2)
        for (int stimulus = 0; stimulus < 3; ++stimulus)
        {
            std::vector<std::complex<float>> original(static_cast<size_t>(size));
            std::uint32_t noiseState = 0xbb67ae85u;
            for (int index = 0; index < size; ++index)
            {
                noiseState ^= noiseState << 13;
                noiseState ^= noiseState >> 17;
                noiseState ^= noiseState << 5;
                const auto real = static_cast<float>(static_cast<double>(noiseState) * (2.0 / 4294967295.0) - 1.0);
                const auto phase = juce::MathConstants<double>::twoPi * 37.0 * index / size;
                if (stimulus == 0)
                    original[static_cast<size_t>(index)] = index == size / 3 ? std::complex<float>(0.75f, -0.25f)
                                                                          : std::complex<float>();
                else if (stimulus == 1)
                    original[static_cast<size_t>(index)] = { real, static_cast<float>(0.4 * std::sin(phase)) };
                else
                    original[static_cast<size_t>(index)] = { static_cast<float>(0.7 * std::sin(phase)), 0.0f };
            }
            for (const auto inverse : { false, true })
            {
                auto accelerated = original;
                auto scalar = original;
                plan.perform(accelerated.data(), size, inverse);
                plan.performScalar(scalar.data(), size, inverse);
                require(std::memcmp(accelerated.data(), scalar.data(), accelerated.size() * sizeof(accelerated[0])) == 0,
                        "FFT vector/scalar outputs must be byte-identical for forward and inverse transforms.");
            }
            auto roundTrip = original;
            plan.perform(roundTrip.data(), size, false);
            plan.perform(roundTrip.data(), size, true);
            for (int index = 0; index < size; ++index)
                maximumRoundTripError = std::max(maximumRoundTripError,
                    static_cast<double>(std::abs(roundTrip[static_cast<size_t>(index)] - original[static_cast<size_t>(index)])));
        }
    require(maximumRoundTripError < 4.0e-6, "FFT round-trip error exceeds single-precision safety bound.");
    std::array<std::complex<float>, 8> guard {};
    guard[0] = { 0.25f, -0.5f };
    const auto originalGuard = guard;
    plan.perform(guard.data(), 0, false);
    plan.perform(guard.data(), 7, false);
    plan.perform(guard.data(), still::FftPlan::maximumSize * 2, true);
    plan.perform(nullptr, 4096, false);
    require(guard == originalGuard, "FFT invalid geometry must leave memory untouched.");
    std::cout << "PASS exact scalar/" << (still::FftPlan::hasSse2 ? "SSE2" : "portable")
              << " FFT equivalence through 131072, round-trip error=" << maximumRoundTripError << '\n';
}

int snapshot(const juce::String& path)
{
    StillAudioProcessor processor;
    processor.prepareToPlay(testSampleRate, 512);
    juce::AudioBuffer<float> buffer(2, 512);
    juce::MidiBuffer midi;
    for (int block = 0; block < 120; ++block)
    {
        for (int sample = 0; sample < buffer.getNumSamples(); ++sample)
        {
            const auto time = static_cast<double>(block * buffer.getNumSamples() + sample) / testSampleRate;
            const auto value = 0.16f * static_cast<float>(std::sin(2.0 * juce::MathConstants<double>::pi * 937.5 * time))
                + 0.10f * static_cast<float>(std::sin(2.0 * juce::MathConstants<double>::pi * 3046.875 * time))
                + 0.05f * static_cast<float>(std::sin(2.0 * juce::MathConstants<double>::pi * 6093.75 * time));
            buffer.setSample(0, sample, value);
            buffer.setSample(1, sample, value * 0.8f);
        }
        processor.processBlock(buffer, midi);
    }
    std::unique_ptr<juce::AudioProcessorEditor> editor(processor.createEditor());
    const auto image = editor->createComponentSnapshot(editor->getLocalBounds(), true, 1.5f);
    const juce::File file(path);
    require(file.getParentDirectory().createDirectory().wasOk(), "Could not create snapshot directory.");
    auto stream = file.createOutputStream();
    require(stream != nullptr, "Could not open snapshot file.");
    stream->setPosition(0);
    stream->truncate();
    require(juce::PNGImageFormat().writeImageToStream(image, *stream), "Could not write UI snapshot.");
    std::cout << "Saved Still editor snapshot: " << file.getFullPathName() << '\n';
    return 0;
}
}

int main(int argc, char* argv[])
{
    try
    {
        juce::ScopedJuceInitialiser_GUI initialiseJuce;
        if (argc == 3 && juce::String(argv[1]) == "--snapshot")
            return snapshot(juce::String(argv[2]));
        const auto sensitivityMath = stillTests::checkSensitivityMath();
        std::cout << "PASS analytical sensitivity trig: " << sensitivityMath.equationValues
                  << " values; component/unit-magnitude error="
                  << sensitivityMath.maximumAnalyticComponentError << '/' << sensitivityMath.maximumUnitMagnitudeError << '\n';
        const auto engineFft = stillTests::checkEngineFft();
        std::cout << "PASS " << engineFft.cases << " Engine FFT cases and " << engineFft.fallbackCases
                  << " exact forced-PFFFT cases, " << engineFft.exactStagedInverseCases << " exact staged inverse comparisons, AVX="
                  << engineFft.avxBackend << ", relative forward/inverse=" << engineFft.maximumForwardRelative << '/'
                  << engineFft.maximumInverseRelative << ", roundtrip absolute=" << engineFft.maximumRoundtripAbsolute << '\n';
        const auto detectorEnvelope = stillTests::checkDetectorEnvelope();
        std::cout << "PASS fixed detector precision: " << detectorEnvelope.coefficients << " coefficient pairs, "
                  << detectorEnvelope.updates << " separately rounded updates, " << detectorEnvelope.legacyDifferences
                  << " superseded-regrouping differences\n";
        const auto frequencyCoefficients = stillTests::checkFrequencyCoefficients();
        std::cout << "PASS equation-derived frequency precision: " << frequencyCoefficients.preparations << " preparations, "
                  << frequencyCoefficients.pairs << " bin pairs, " << frequencyCoefficients.maximumGeometryPairs
                  << " safely independent maximum-geometry pairs\n";
        testIdentityAndLatency();
        testInitialDryAndBypass();
        testStartupNormalization();
        testSuppressionAndStereoLink();
        testFocusAndDelta();
        testHighFrequencyTelemetry();
        testBlockPartitionAndFiniteValues();
        testDisplaySubscription();
        testStereoDisplayPeaks();
        testStereoSidechainAndQuality();
        testMixTrimAndDepth();
        testSensitivityBands();
        testAnalyticalSensitivityFilters();
        testContinuousSensitivityAutomation();
        testEnvelopeUpdatesAcrossBlockBoundaries();
        testControlsChangedAfterActivation();
        testCutQParameterMapping();
        const auto parameterMappings = stillTests::checkParameterMappings();
        std::cout << "PASS equation-derived continuous parameter maps: " << parameterMappings.values << " values, "
                  << parameterMappings.engineReads << " direct engine reads, " << parameterMappings.apvtsRoundtripDifferences
                  << " observed APVTS re-mapping differences, " << parameterMappings.restoredControls << " state controls\n";
        testState();
        testBurstTail();
        testResolutionAutomationAndSampleRates();
        testStereoModeAutomation();
        testStereoBasisResetEquivalence();
        testEnvelopeTiming();
        testOversamplingIdentity();
        testOversamplingBlocksAndDelta();
        testOversamplingAutomation();
        testActiveCausalPhase();
        testOversamplingModeTransitions();
        testRateScaledGeometry();
        testHighRateRoutingAndTail();
        testMaximumTransformSwitches();
        testFftPlanScalarEquivalence();
        testRealFftPlanContract();
        std::cout << "PASS " << stillTests::checkDirectRealFft() << " exact direct-real FFT cases with aliases/guards/FTZ\n";
        const auto fastMathResults = stillTests::checkFastMath();
        std::cout << "PASS fast-math guards/tails/FTZ, stable ULP=" << fastMathResults.maximumStableUlps[0]
                  << '/' << fastMathResults.maximumStableUlps[1] << ", complex relative="
                  << fastMathResults.maximumComplexRelativeError << ", phase log/gain="
                  << fastMathResults.maximumPhaseAbsoluteError << '/' << fastMathResults.maximumPhaseGainRelativeError << '\n';
        const auto detectorKernelResults = stillTests::checkDetectorKernels();
        std::cout << "PASS " << detectorKernelResults.averagingCases << " exact detector neighbor cases; magnitude maxULP="
                  << detectorKernelResults.maximumMagnitudeUlps << ", relative=" << detectorKernelResults.maximumMagnitudeRelativeError << '\n';
        std::cout << "PASS " << stillTests::checkContrastKernels() << " exact paired/scalar contrast cases with FTZ/DAZ guards\n";
        std::cout << "PASS " << stillTests::checkBulkMagnitudes() << " exact bulk/scalar magnitudes with tails/specials/FTZ\n";
        std::cout << "PASS " << stillTests::checkSpectralKernels() << " exact M/S, power/minimum and wrapped overlap-add cases\n";
        std::cout << "PASS " << stillTests::checkControlScheduler() << " control-maintenance phase/priority/reset checks\n";
        const auto gainMappings = stillTests::checkGainMappings();
        std::cout << "PASS equation-derived gain reference: " << gainMappings.values << " values; legacy float/double differences="
                  << gainMappings.legacyFloatDifferences << '/' << gainMappings.legacyDoubleDifferences << ", maxULP="
                  << gainMappings.maximumLegacyFloatUlps << '/' << gainMappings.maximumLegacyDoubleUlps << '\n';
        const auto envelopeCoefficients = stillTests::checkEnvelopeCoefficients();
        std::cout << "PASS equation-derived envelope reference: " << envelopeCoefficients.maps << " float maps, "
                  << envelopeCoefficients.tables << " pole/step pairs, " << envelopeCoefficients.updates << " split updates; "
                  << envelopeCoefficients.separatelyRoundedComplements << " independently rounded complements, "
                  << envelopeCoefficients.legacyRecurrenceDifferences << " old-recurrence differences\n";
        const auto positivePowResults = stillTests::checkPositivePow();
        std::cout << "PASS " << positivePowResults.values << " positive power values, relative="
                  << positivePowResults.maximumRelativeError << ", ULP=" << positivePowResults.maximumUlps << '\n';
        testIndependentChannelMaskReuse();
        testFullLinkHistoryAndSensitivityGuards();
        testDetectorSpectrumAliasHistories();
        testConcurrentIndependentEngines();
        runStillPresetStoreTests();
        runStillEditorTests();
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << "FAIL " << error.what() << '\n';
        return 1;
    }
}
