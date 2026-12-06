#include "../Source/LoudnessMeter.h"

#include <cmath>
#include <numbers>
#include <stdexcept>
#include <string>
#include <vector>

namespace
{
void requireLoudness(bool condition, const std::string& message)
{
    if (!condition)
        throw std::runtime_error("Loudness: " + message);
}

void feedTone(adil::LoudnessMeter& meter, double rate, double seconds, float amplitude, int channelCount = 1, int blockSize = 257)
{
    std::vector<float> samples(static_cast<std::size_t>(blockSize));
    std::vector<const float*> pointers(static_cast<std::size_t>(channelCount), samples.data());
    const auto total = static_cast<int>(std::llround(rate * seconds));
    for (int offset = 0; offset < total; offset += blockSize)
    {
        const auto count = std::min(blockSize, total - offset);
        for (int sample = 0; sample < count; ++sample)
            samples[static_cast<std::size_t>(sample)] = amplitude * static_cast<float>(std::sin(2.0 * std::numbers::pi * 1000.0 * (offset + sample) / rate));
        meter.process(pointers.data(), count);
    }
}

void testSilenceAndTone()
{
    for (const auto rate : {44100.0, 48000.0, 96000.0})
    {
        adil::LoudnessMeter meter;
        meter.prepare(rate, 1);
        feedTone(meter, rate, 4.0, 0.0f);
        const auto silence = meter.snapshot();
        requireLoudness(std::isinf(silence.momentary) && silence.momentary < 0.0f, "silence momentary");
        requireLoudness(std::isinf(silence.integrated) && silence.integrated < 0.0f, "silence integrated");
        requireLoudness(silence.range == 0.0f, "silence range");
        meter.reset();
        feedTone(meter, rate, 6.0, 0.1f);
        const auto tone = meter.snapshot();
        requireLoudness(std::abs(tone.integrated + 23.0f) < 0.08f, "calibrated mono 1kHz integrated at " + std::to_string(rate));
        requireLoudness(std::abs(tone.momentary - tone.shortTerm) < 0.01f, "steady window agreement");
        requireLoudness(tone.range < 0.02f, "steady tone range");
        requireLoudness(std::abs(tone.peak + 20.0f) < 0.01f, "sample peak calibration");
        requireLoudness(tone.maxMomentary >= tone.momentary - 0.001f, "momentary maximum");
        meter.reset();
        requireLoudness(std::isinf(meter.snapshot().peak), "reset peak");
        requireLoudness(std::isinf(meter.snapshot().integrated), "reset integration");
    }
}

void testChannelsAndPartition()
{
    adil::LoudnessMeter mono, stereo, partitioned, excluded, weighted;
    mono.prepare(48000.0, 1);
    stereo.prepare(48000.0, 2);
    partitioned.prepare(48000.0, 1);
    excluded.prepare(48000.0, 2, 1);
    weighted.prepare(48000.0, 1);
    requireLoudness(weighted.setChannelWeight(0, 1.41), "explicit surround weight");
    requireLoudness(!weighted.setChannelWeight(1, 1.0), "invalid channel rejection");
    feedTone(mono, 48000.0, 6.0, 0.1f, 1, 1);
    feedTone(stereo, 48000.0, 6.0, 0.1f, 2, 512);
    feedTone(partitioned, 48000.0, 6.0, 0.1f, 1, 1031);
    feedTone(excluded, 48000.0, 6.0, 0.1f, 2);
    feedTone(weighted, 48000.0, 6.0, 0.1f);
    const auto reference = mono.snapshot();
    requireLoudness(std::abs(stereo.snapshot().integrated - reference.integrated - 3.0103f) < 0.002f, "stereo energy sum");
    requireLoudness(partitioned.snapshot().integrated == reference.integrated, "block-independent integration");
    requireLoudness(partitioned.snapshot().momentary == reference.momentary, "block-independent window");
    requireLoudness(excluded.snapshot().integrated == reference.integrated, "LFE excluded from loudness");
    requireLoudness(std::abs(weighted.snapshot().integrated - reference.integrated - 1.49219f) < 0.002f, "surround energy weighting");
}

void testGatesRangeAndPause()
{
    adil::LoudnessMeter meter;
    meter.prepare(48000.0, 1);
    feedTone(meter, 48000.0, 12.0, 0.1f);
    const auto before = meter.snapshot();
    std::vector<float> quiet(48000, 0.0f);
    const float* pointers[]{quiet.data()};
    for (int second = 0; second < 6; ++second)
        meter.process(pointers, static_cast<int>(quiet.size()), false);
    const auto paused = meter.snapshot();
    requireLoudness(paused.integrated == before.integrated && paused.range == before.range, "pause freezes accumulated measures");
    requireLoudness(paused.maxMomentary == before.maxMomentary && paused.peak == before.peak, "pause freezes maxima");
    requireLoudness(paused.momentary < -90.0f, "momentary continues during pause");
    meter.reset();
    feedTone(meter, 48000.0, 8.0, 0.00001f);
    requireLoudness(std::isinf(meter.snapshot().integrated), "absolute gate");
    meter.reset();
    feedTone(meter, 48000.0, 20.0, 0.1f);
    feedTone(meter, 48000.0, 20.0, 0.001f);
    requireLoudness(std::abs(meter.snapshot().integrated + 23.0f) < 0.15f, "relative gate excludes quiet passage");
    meter.reset();
    feedTone(meter, 48000.0, 20.0, 0.1f);
    feedTone(meter, 48000.0, 20.0, 0.0316227766f);
    requireLoudness(std::abs(meter.snapshot().range - 10.0f) < 0.08f, "short-term percentile range");
}
}

void runLoudnessTests()
{
    testSilenceAndTone();
    testChannelsAndPartition();
    testGatesRangeAndPause();
}
