#pragma once

#include "PluginProcessor.h"
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <vector>

namespace exportTests
{
inline void require(bool ok, const char* message)
{
    if (!ok) throw std::runtime_error(message);
}

inline void set(ADILAudioProcessor& processor, adil::ParameterIndex index, float value)
{
    auto& parameter = processor.parameter(index);
    parameter.setValueNotifyingHost(parameter.convertTo0to1(value));
}

struct Render { int latency; std::vector<float> samples; };
inline Render render(int style, double rate, int block, bool automatic, bool lateMode, bool truePeak)
{
    ADILAudioProcessor processor;
    set(processor, adil::style, static_cast<float>(style));
    set(processor, adil::gain, 12.0f);
    set(processor, adil::output, -1.0f);
    set(processor, adil::truePeak, truePeak ? 1.0f : 0.0f);
    set(processor, adil::oversampling, automatic ? 0.0f : 5.0f);
    set(processor, adil::exportOversampling, automatic ? 1.0f : 0.0f);
    if (!lateMode) processor.setNonRealtime(true);
    processor.prepareToPlay(rate, block);
    const int playbackLatency = processor.getLatencySamples();
    if (lateMode) processor.setNonRealtime(true);
    Render result{processor.getLatencySamples(), {}};
    juce::AudioBuffer<float> audio(2, block);
    juce::MidiBuffer midi;
    const int frames = static_cast<int>(rate * 0.12) + result.latency + block;
    for (int position = 0; position < frames; position += block)
    {
        for (int channel = 0; channel < 2; ++channel)
            for (int i = 0; i < block; ++i)
            {
                const double t = (position + i) / rate;
                audio.setSample(channel, i, t < 0.08
                    ? static_cast<float>(0.75 * std::sin(t * (channel ? 1973.0 : 2351.0)) + ((position + i) % 107 == 0 ? 0.5 : 0.0))
                    : 0.0f);
            }
        processor.processBlock(audio, midi);
        require(processor.getLatencySamples() == result.latency, "Export latency must be stable from the first block");
        for (int i = 0; i < block; ++i)
            for (int channel = 0; channel < 2; ++channel)
            {
                const float value = audio.getSample(channel, i);
                require(std::isfinite(value), "Finite export output");
                result.samples.push_back(value);
            }
    }
    if (automatic)
    {
        require(processor.value(adil::oversampling) == 0.0f, "Export must preserve playback oversampling parameter");
        processor.setNonRealtime(false);
        if (lateMode) require(processor.getLatencySamples() == playbackLatency, "Return to playback restores latency immediately");
        audio.clear();
        processor.processBlock(audio, midi);
        ADILAudioProcessor playbackReference;
        set(playbackReference, adil::style, static_cast<float>(style));
        set(playbackReference, adil::truePeak, truePeak ? 1.0f : 0.0f);
        playbackReference.prepareToPlay(rate, block);
        require(processor.getLatencySamples() == playbackReference.getLatencySamples(), "Playback latency must equal a fresh playback instance");
    }
    processor.releaseResources();
    return result;
}

inline void run()
{
    constexpr std::array<double, 10> rates{44100, 48000, 88200, 96000, 176400, 192000, 352800, 384000, 705600, 768000};
    constexpr std::array<int, 10> stereoCeilings{16, 16, 8, 8, 4, 4, 2, 2, 1, 1};
    for (size_t i = 0; i < rates.size(); ++i)
    {
        require(adil::playbackOversamplingCeiling(rates[i], 2) == stereoCeilings[i], "Stereo playback quality ceiling");
        for (const int channels : {1, 2, 6, 8, 12})
        {
            const int ceiling = adil::playbackOversamplingCeiling(rates[i], channels);
            require(ceiling == 1 || rates[i] * ceiling * std::max(channels,2) <= 1536000.0, "Playback budget must bound internal work");
        }
    }
    {
        ADILAudioProcessor budgeted, manual;
        set(budgeted, adil::oversampling, 5);
        set(manual, adil::oversampling, 1);
        require(!budgeted.isPlaybackBudgetEnabled(), "Manual oversampling is the default");
        juce::MemoryBlock manualState, automaticState;
        budgeted.getStateInformation(manualState);
        budgeted.setPlaybackBudgetEnabled(true);
        require(budgeted.history.undo() && !budgeted.isPlaybackBudgetEnabled(), "Undo restores manual playback");
        require(budgeted.history.redo() && budgeted.isPlaybackBudgetEnabled(), "Redo restores bounded playback");
        budgeted.getStateInformation(automaticState);
        require(budgeted.restoreState(manualState.getData(), static_cast<int>(manualState.getSize())) && !budgeted.isPlaybackBudgetEnabled(), "Legacy project recalls exact manual settings");
        require(budgeted.restoreState(automaticState.getData(), static_cast<int>(automaticState.getSize())) && budgeted.isPlaybackBudgetEnabled(), "Explicit playback policy recalls");
        for (auto* p : {&budgeted, &manual})
        {
            set(*p, adil::gain, 12);
            set(*p, adil::truePeak, 1);
            p->prepareToPlay(384000, 256);
            require(p->activeOversampling() == 2, "Effective stereo quality published on prepare");
        }
        require(budgeted.getLatencySamples() == manual.getLatencySamples(), "Budgeted latency equals manual effective factor");
        juce::AudioBuffer<float> seed(2, 256), result(2,256);
        juce::MidiBuffer midi;
        for (int n = 0; n < 48; ++n)
        {
            for (int ch = 0; ch < 2; ++ch)
                for (int i = 0; i < 256; ++i)
                    seed.setSample(ch, i, 0.9f * std::sin(static_cast<float>((n * 256 + i) * (ch + 1)) * 0.017f));
            result.makeCopyOf(seed, true);
            budgeted.processBlock(seed, midi);
            manual.processBlock(result, midi);
            for (int ch = 0; ch < 2; ++ch)
                require(std::equal(seed.getReadPointer(ch), seed.getReadPointer(ch) + 256, result.getReadPointer(ch)), "Budgeted PCM equals manual effective factor");
        }
        set(budgeted, adil::exportOversampling, 1);
        budgeted.setNonRealtime(true);
        require(budgeted.activeOversampling() == 32, "Offline override keeps full 32x");
        budgeted.setNonRealtime(false);
        require(budgeted.activeOversampling() == 2 && budgeted.value(adil::oversampling) == 5, "Playback resumes at its active factor and preserves the requested factor");
        budgeted.releaseResources();
        require(budgeted.activeOversampling() == 0, "Deactivation relinquishes the playback and export chains");
        budgeted.prepareToPlay(384000, 256);
        require(budgeted.activeOversampling() == 2 && budgeted.getLatencySamples() == manual.getLatencySamples(), "Reactivation rebuilds the limited playback chain");
    }
    ADILAudioProcessor processor;
    require(processor.value(adil::style) == 0.0f && processor.parameter(adil::style).getCurrentValueAsText() == "Transparent",
            "Fresh instance defaults to Transparent");
    require(processor.value(adil::oversampling) == 0 && processor.value(adil::truePeak) == 0
            && processor.value(adil::exportOversampling) == 0, "Fresh quality defaults");
    require(!processor.parameter(adil::exportOversampling).isAutomatable(), "Export preference is not audio automation");
    set(processor, adil::style, 4.0f);
    set(processor, adil::exportOversampling, 1.0f);
    juce::MemoryBlock saved;
    processor.getStateInformation(saved);
    ADILAudioProcessor restored;
    restored.setStateInformation(saved.getData(), static_cast<int>(saved.getSize()));
    require(restored.value(adil::style) == 4 && restored.value(adil::exportOversampling) == 1, "Export preference and prior style persist");
    auto legacy = juce::JSON::parse(juce::String::fromUTF8(static_cast<const char*>(saved.getData()), static_cast<int>(saved.getSize())));
    for (auto name : {"parameters", "comparisonA", "comparisonB"})
        for (int index = adil::exportOversampling; index < adil::parameterCount; ++index)
            legacy[name].getDynamicObject()->removeProperty(adil::parameterIds[static_cast<size_t>(index)]);
    auto oldText = juce::JSON::toString(legacy);
    restored.setStateInformation(oldText.toRawUTF8(), static_cast<int>(oldText.getNumBytesAsUTF8()));
    require(restored.value(adil::style) == 4 && restored.value(adil::exportOversampling) == 0, "Older state restores unchanged with export override off");

    int cases = 0;
    for (double rate : {44100.0, 48000.0})
        for (int block : {256, 2048})
            for (int style = 0; style < 8; ++style)
            for (bool truePeak : {false, true})
            {
                const auto manual = render(style, rate, block, false, false, truePeak);
                for (bool late : {false, true})
                {
                    const auto automatic = render(style, rate, block, true, late, truePeak);
                    require(automatic.latency == manual.latency, "Automatic/manual 32x latency must agree");
                    require(automatic.samples == manual.samples, "Automatic export must equal manual 32x sample for sample, including startup and tail");
                    ++cases;
                }
            }
    std::cout << "PASS export persistence and legacy restore; " << cases << " automatic/manual 32x exact audio and latency cases\n";
}
}
