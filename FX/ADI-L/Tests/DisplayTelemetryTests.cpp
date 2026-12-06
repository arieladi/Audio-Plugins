#include "../Source/DspEngine.h"
#include <algorithm>
#include <bit>
#include <cmath>
#include <iostream>
#include <memory>
#include <numbers>
#include <stdexcept>
#include <vector>

namespace
{
void checkDisplay(bool condition, const char* reason)
{
    if (!condition) throw std::runtime_error(reason);
}

void checkQueueAndWindow()
{
    auto history = std::make_unique<adil::DisplayTelemetry>();
    history->prepare(8000);
    checkDisplay(!history->beginBlock(false), "Display capture starts disabled");
    history->enable(true);
    checkDisplay(history->beginBlock(false), "Enabled display capture accepts audio");
    for (int sample = 0; sample < 8000; ++sample)
    {
        const auto impulse = sample < 40;
        history->add(impulse ? 2.0f : 0.0f, impulse ? 1.0f : 0.0f,
                     impulse ? 0.5f : 0.0f, impulse ? 0.5 : 0.0, -15, -14, -13);
    }
    adil::DisplayFrame frame;
    int frames = 0, peakFrames = 0;
    std::uint64_t prior = 0;
    while (history->pop(frame))
    {
        ++frames;
        checkDisplay(frame.samplePosition == prior + frame.samples, "Display sample clock is contiguous");
        prior = frame.samplePosition;
        if (frame.outputPeak > 0)
        {
            ++peakFrames;
            checkDisplay(frame.inputPeak == 2 && frame.outputPeak == 1, "Bucket retains transient peaks");
            checkDisplay(std::abs(frame.gainReduction - 6.0206f) < 0.0001f, "Bucket retains short reduction peak");
        }
        if (frame.samplePosition >= 48 && frame.samplePosition <= 2960)
            checkDisplay(std::abs(frame.rms - static_cast<float>(10 * std::log10(40.0 / 2960))) < 0.0001f,
                         "Rolling RMS retains a constant short-pulse plateau");
        if (frame.samplePosition >= 3008)
            checkDisplay(frame.rms == -160, "Rolling RMS expires after its window");
    }
    checkDisplay(frames == 500 && peakFrames == 3, "Five millisecond pulse occupies only its two-millisecond buckets");

    history->reset();
    history->beginBlock(false);
    for (int sample = 0; sample < 8000; ++sample)
    {
        const auto value = 0.5 * std::sin(2 * std::numbers::pi * 1000 * sample / 8000);
        history->add(static_cast<float>(std::abs(value)), static_cast<float>(std::abs(value)), 0, value * value, -15, -14, -13);
    }
    while (history->pop(frame)) {}
    checkDisplay(std::abs(frame.rms + 6.0206f) < 0.0002f, "Sine-referenced RMS equals sine peak level");

    // More than sixteen seconds with no consumer must remain bounded and must
    // retain valid, ordered old frames rather than racing an overwrite.
    history->reset();
    for (int sample = 0; sample < 200000; ++sample)
        history->add(0.1f, 0.1f, 0, 0.01, -20, -20, -20);
    frames = 0;
    prior = 0;
    while (history->pop(frame))
    {
        ++frames;
        checkDisplay(frame.samplePosition > prior && frame.outputPeak == 0.1f, "Stalled display queue remains valid and ordered");
        prior = frame.samplePosition;
    }
    checkDisplay(frames > 100 && frames < 12500, "Display queue has a finite bound");
    history->add(0.2f, 0.2f, 0, 0.04, -14, -14, -14);
    history->enable(false);
    checkDisplay(!history->beginBlock(false) && !history->pop(frame), "Closing display discards stale history");
    history->enable(true);
    checkDisplay(!history->beginBlock(true), "Paused meters do not record display history");
}

void checkAudioIdentity()
{
    constexpr int block = 512;
    std::array<std::vector<float>, 2> first{std::vector<float>(block), std::vector<float>(block)}, second = first, key = first;
    for (int mode = 0; mode < 10; ++mode)
    {
        adil::EngineSettings settings;
        settings.styleIndex = mode < 8 ? mode : 5;
        settings.oversampling = mode == 8 ? 2 : mode == 9 ? 4 : 1;
        settings.truePeak = mode == 9;
        settings.externalSidechain = (mode & 1) != 0;
        settings.dcRemoval = mode == 2;
        settings.unity = mode == 3;
        settings.audition = mode == 4;
        settings.inputGainDb = 6;
        settings.outputGainDb = -0.5f;
        adil::DspEngine disabled, enabled;
        disabled.prepare(48000, block, juce::AudioChannelSet::stereo(), settings);
        enabled.prepare(48000, block, juce::AudioChannelSet::stereo(), settings);
        disabled.setBackgroundActive(false);
        enabled.setBackgroundActive(false);
        enabled.enableDisplayHistory(true);
        bool received = false;
        for (int iteration = 0; iteration < 24; ++iteration)
        {
            if (iteration == 12) enabled.setLoudnessRecording(false);
            if (iteration == 16) enabled.resetLoudness();
            for (int channel = 0; channel < 2; ++channel)
                for (int sample = 0; sample < block; ++sample)
                {
                    const auto phase = (iteration * block + sample) * (channel == 0 ? 0.057f : 0.071f);
                    first[channel][sample] = std::sin(phase) * 0.8f + std::cos(phase * 0.13f) * 0.05f;
                    second[channel][sample] = first[channel][sample];
                    key[channel][sample] = std::cos(phase * 0.81f) * 1.2f;
                }
            float* firstPointers[]{first[0].data(), first[1].data()};
            float* secondPointers[]{second[0].data(), second[1].data()};
            const float* keyPointers[]{key[0].data(), key[1].data()};
            disabled.process(firstPointers, keyPointers, block, settings);
            enabled.process(secondPointers, keyPointers, block, settings);
            for (int channel = 0; channel < 2; ++channel)
                for (int sample = 0; sample < block; ++sample)
                    checkDisplay(std::bit_cast<std::uint32_t>(first[channel][sample]) == std::bit_cast<std::uint32_t>(second[channel][sample]),
                                 "Display capture must preserve every output sample bit");
            adil::DisplayFrame frame;
            while (enabled.popDisplayFrame(frame))
            {
                received = true;
                checkDisplay(std::isfinite(frame.rms) && std::isfinite(frame.gainReduction), "Display values remain finite");
            }
            checkDisplay(!disabled.popDisplayFrame(frame), "Closed editor publishes no display frames");
        }
        checkDisplay(received, "Enabled editor receives history for every style");
    }
}

void checkAlignedPulse()
{
    constexpr int block = 2048;
    adil::EngineSettings settings;
    settings.styleIndex = 5;
    settings.inputGainDb = 0;
    adil::DspEngine engine;
    engine.prepare(48000, block, juce::AudioChannelSet::stereo(), settings);
    engine.setBackgroundActive(false);
    engine.enableDisplayHistory(true);
    std::array<std::vector<float>, 2> audio{std::vector<float>(block), std::vector<float>(block)};
    constexpr int onset = 4800, length = 240;
    std::uint64_t inputOnset = 0, outputOnset = 0;
    float maximumReduction = 0;
    int inputBuckets = 0;
    for (int iteration = 0; iteration < 12; ++iteration)
    {
        for (int sample = 0; sample < block; ++sample)
        {
            const auto position = iteration * block + sample;
            audio[0][sample] = audio[1][sample] = position >= onset && position < onset + length ? 2.0f : 0.0f;
        }
        float* pointers[]{audio[0].data(), audio[1].data()};
        engine.process(pointers, nullptr, block, settings);
        adil::DisplayFrame frame;
        while (engine.popDisplayFrame(frame))
        {
            if (frame.inputPeak > 1.5f)
            {
                ++inputBuckets;
                if (inputOnset == 0) inputOnset = frame.samplePosition;
                maximumReduction = std::max(maximumReduction, frame.gainReduction);
            }
            if (frame.outputPeak > 0.1f && outputOnset == 0) outputOnset = frame.samplePosition;
        }
    }
    checkDisplay(inputOnset == outputOnset && inputOnset > static_cast<std::uint64_t>(onset),
                 "Input and output transient history share the latency-aligned bucket");
    checkDisplay(inputBuckets <= 4 && maximumReduction > 5.5f,
                 "A five millisecond limiting event survives a 2048-sample callback without meter hold");
}

void checkIndependentLoudnessRecording()
{
    constexpr int block = 512;
    adil::EngineSettings settings;
    settings.styleIndex = 0;
    adil::DspEngine engine;
    engine.prepare(48000, block, juce::AudioChannelSet::stereo(), settings);
    engine.setBackgroundActive(false);
    engine.enableDisplayHistory(true);
    std::array<std::vector<float>, 2> audio{std::vector<float>(block), std::vector<float>(block)};
    auto render = [&](int blocks, float level)
    {
        for (int index = 0; index < blocks; ++index)
        {
            for (int sample = 0; sample < block; ++sample)
                audio[0][sample] = audio[1][sample] = level * std::sin(static_cast<float>((index * block + sample) * 2 * std::numbers::pi * 1000 / 48000));
            float* channels[]{audio[0].data(), audio[1].data()};
            engine.process(channels, nullptr, block, settings);
        }
    };
    render(100, 0.5f);
    const auto recorded = engine.getMeterSnapshot();
    checkDisplay(recorded.momentaryLUFS > -160, "Loudness recording has acquired a measurement");
    adil::DisplayFrame frame;
    while (engine.popDisplayFrame(frame)) {}
    engine.setLoudnessRecording(false);
    render(100, 0.05f);
    const auto held = engine.getMeterSnapshot();
    checkDisplay(held.momentaryLUFS == recorded.momentaryLUFS
        && held.shortTermLUFS == recorded.shortTermLUFS
        && held.integratedLUFS == recorded.integratedLUFS, "Loudness pause holds its three readouts");
    checkDisplay(held.outputPeak[0] < recorded.outputPeak[0] - 10 && engine.popDisplayFrame(frame),
                 "Loudness pause leaves output metering and history active");
    engine.resetLoudness();
    render(1, 0.05f);
    const auto reset = engine.getMeterSnapshot();
    checkDisplay(reset.momentaryLUFS == -160 && reset.integratedLUFS == -160 && reset.outputPeak[0] > -40,
                 "Loudness reset leaves peak meters intact");
    engine.setLoudnessRecording(true);
    render(100, 0.05f);
    checkDisplay(engine.getMeterSnapshot().momentaryLUFS < recorded.momentaryLUFS - 15,
                 "Loudness recording resumes at the current signal level");
}
}

void runDisplayTelemetryTests()
{
    checkQueueAndWindow();
    checkAudioIdentity();
    checkAlignedPulse();
    checkIndependentLoudnessRecording();
    std::cout << "PASS display queue, rolling RMS, transient alignment, and capture audio identity\n";
}
