#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include "ControlMapping.h"
#include <array>

namespace adil
{
enum ParameterIndex
{
    gain, style, lookahead, attack, release, transientLink, releaseLink, oversampling,
    truePeak, dcRemoval, sidechain, unity, audition, bypass, output, dither, noiseShape,
    centerLink, lfeLink, outputLock, truePeakMeter, meterPause, meterAutoReset,
    meterScale, meterView, midiEnabled, displaySpeed, advanced, loudnessTarget, exportOversampling,
    displayMode, visualizationScale, loudnessTime, loudnessHeadroom, loudnessRelative, loudnessRecording,
    parameterCount
};

inline constexpr std::array<const char*, parameterCount> parameterIds
{
    "inputGain", "style", "lookahead", "attack", "release", "transientLink", "releaseLink", "oversampling",
    "truePeak", "dcRemoval", "sidechain", "unity", "audition", "bypass", "outputGain", "dither", "noiseShape",
    "centerLink", "lfeLink", "outputLock", "truePeakMeter", "meterPause", "meterAutoReset",
    "meterScale", "meterView", "midiEnabled", "displaySpeed", "advanced", "loudnessTarget", "exportOversampling",
    "displayMode", "visualizationScale", "loudnessTime", "loudnessHeadroom", "loudnessRelative", "loudnessRecording"
};

inline juce::StringArray styleNames()
{
    return { "Transparent", "Impact", "Adaptive", "Versatile", "Drive", "Modern", "Glue", "Safety" };
}

inline juce::NormalisableRange<float> decimalControlRange(float minimum, float maximum, int subdivisions)
{
    juce::NormalisableRange<float> range(minimum, maximum, {}, {},
        [subdivisions](float lower, float upper, float value) { return snapDecimalControl(value, lower, upper, subdivisions); });
    range.interval = 1.0f / static_cast<float>(subdivisions);
    return range;
}

inline juce::AudioProcessorValueTreeState::ParameterLayout parameterLayout(const juce::AudioProcessor& processor)
{
    juce::AudioProcessorValueTreeState::ParameterLayout result;
    const auto addFloat = [&](ParameterIndex index, const char* name, juce::NormalisableRange<float> range,
                              float initial, const char* units)
    {
        auto attributes = juce::AudioParameterFloatAttributes{}.withLabel(units).withStringFromValueFunction(
            [index, &processor](float physical, int)
            {
                if ((index == transientLink || index == releaseLink) && processor.getTotalNumOutputChannels() <= 2)
                    physical = std::min(100.0f, physical);
                const auto decimals = index == lookahead ? 3 : index == gain || index == output ? 2 : 1;
                const auto rounded = roundedDisplayValue(physical, decimals);
                return juce::String(rounded, decimals);
            });
        result.add(std::make_unique<juce::AudioParameterFloat>(juce::ParameterID{parameterIds[index], 1}, name,
                   range, initial, attributes));
    };
    const auto addChoice = [&](ParameterIndex index, const char* name, juce::StringArray choices, int initial)
    {
        result.add(std::make_unique<juce::AudioParameterChoice>(juce::ParameterID{parameterIds[index], 1}, name, choices, initial));
    };
    const auto addBool = [&](ParameterIndex index, const char* name, bool initial)
    {
        result.add(std::make_unique<juce::AudioParameterBool>(juce::ParameterID{parameterIds[index], 1}, name, initial));
    };
    addFloat(gain, "Input Gain", decimalControlRange(0.0f, 30.0f, 1000), 0.0f, "dB");
    addChoice(style, "Character", styleNames(), 0);
    addFloat(lookahead, "Lookahead", decimalControlRange(0.0f, 5.0f, 10000), 0.2f, "ms");
    juce::NormalisableRange<float> attackRange(0.0f, 10000.0f,
        [](float, float, float normalized) { return static_cast<float>(attackFromNormalized(normalized)); },
        [](float, float, float milliseconds) { return static_cast<float>(attackToNormalized(milliseconds)); });
    juce::NormalisableRange<float> releaseRange(0.0f, 10000.0f,
        [](float, float, float normalized) { return static_cast<float>(releaseFromNormalized(normalized)); },
        [](float, float, float milliseconds) { return static_cast<float>(releaseToNormalized(milliseconds)); });
    addFloat(attack, "Attack", attackRange, 250.0f, "ms");
    addFloat(release, "Release", releaseRange, 500.0f, "ms");
    addFloat(transientLink, "Transient Link", decimalControlRange(0.0f, 200.0f, 100), 100.0f, "%");
    addFloat(releaseLink, "Release Link", decimalControlRange(0.0f, 200.0f, 100), 100.0f, "%");
    addChoice(oversampling, "Oversampling", { "Off", "2x", "4x", "8x", "16x", "32x" }, 0);
    addBool(truePeak, "True Peak Limiting", false);
    addBool(dcRemoval, "DC Removal", false);
    addBool(sidechain, "External Trigger", false);
    addBool(unity, "Gain Compensation", false);
    addBool(audition, "Removed Signal", false);
    addBool(bypass, "Bypass", false);
    addFloat(output, "Output Level", decimalControlRange(-30.0f, 0.0f, 1000), 0.0f, "dB");
    addChoice(dither, "Dither", { "Off", "16 bit", "18 bit", "20 bit", "22 bit", "24 bit" }, 0);
    addChoice(noiseShape, "Noise Shaping", { "Flat", "Gentle", "Balanced", "Deep" }, 0);
    addBool(centerLink, "Include Center", false);
    addBool(lfeLink, "Include LFE", false);
    addBool(outputLock, "Lock Output", false);
    addBool(truePeakMeter, "True Peak Meter", true);
    addBool(meterPause, "Pause Meters", false);
    addBool(meterAutoReset, "Reset On Playback", true);
    addChoice(meterScale, "Meter Range", { "48 dB", "24 dB", "12 dB", "72 dB" }, 0);
    addChoice(meterView, "Meter Detail", { "Peak", "RMS", "Loudness" }, 2);
    addBool(midiEnabled, "MIDI Control", true);
    addChoice(displaySpeed, "History Speed", { "Fast", "Normal", "Slow" }, 1);
    addBool(advanced, "Advanced Controls", true);
    addFloat(loudnessTarget, "Loudness Target", decimalControlRange(-36.0f, -5.0f, 10), -14.0f, "LUFS");
    result.add(std::make_unique<juce::AudioParameterBool>(juce::ParameterID{parameterIds[exportOversampling], 1},
        "32x Oversampling On Export", false, juce::AudioParameterBoolAttributes{}.withAutomatable(false)));
    // New display settings append IDs so earlier automation domains remain intact.
    addChoice(displayMode, "Display Mode", { "Slow Down", "Fast", "Slow", "Infinite", "Off" }, 0);
    addChoice(visualizationScale, "Display Scale", { "16 dB", "32 dB", "48 dB", "K-12", "K-14", "K-20", "Loudness" }, 2);
    addChoice(loudnessTime, "Loudness Time", { "Momentary", "Short Term", "Integrated" }, 1);
    addChoice(loudnessHeadroom, "Loudness Headroom", { "+9", "+18" }, 0);
    addBool(loudnessRelative, "Relative Loudness", false);
    addBool(loudnessRecording, "Loudness Recording", true);
    return result;
}
}
