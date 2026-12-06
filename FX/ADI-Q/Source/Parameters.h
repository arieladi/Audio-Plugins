#pragma once

#include "../ThirdParty/ZLEqualizer/source/zlp/zlp.hpp"

namespace adiq
{
inline constexpr int legacyParameterCount = 609;
inline constexpr int version2ParameterCount = legacyParameterCount + 24 * 5 + 1;
inline constexpr int version3ParameterCount = version2ParameterCount + 1;
inline constexpr int version4ParameterCount = version3ParameterCount + 24;
inline constexpr int parameterCount = version4ParameterCount + 24;
inline constexpr int stateVersion = 5;
inline constexpr auto analyzerModeParameterId = "analyzer_mode";

inline constexpr int parameterCountForVersion(int version)
{
    return version == 1 ? legacyParameterCount : version == 2 ? version2ParameterCount
        : version == 3 ? version3ParameterCount : version == 4 ? version4ParameterCount : version == stateVersion ? parameterCount : 0;
}

inline juce::AudioProcessorValueTreeState::ParameterLayout parameterLayout()
{
    auto layout = zlp::getParameterLayout();
    for (int index = 0; index < 24; ++index)
    {
        const auto suffix = juce::String(index);
        const auto title = "Band " + juce::String(index + 1) + " ";
        layout.add(std::make_unique<juce::AudioParameterFloat>(juce::ParameterID("slope" + suffix, 2),
            title + "Slope", juce::NormalisableRange<float>(-1.0f, 96.0f, 0.01f), -1.0f));
        layout.add(std::make_unique<juce::AudioParameterBool>(juce::ParameterID("spectral_on" + suffix, 2),
            title + "Spectral", false));
        layout.add(std::make_unique<juce::AudioParameterFloat>(juce::ParameterID("spectral_density" + suffix, 2),
            title + "Spectral Density", juce::NormalisableRange<float>(0.0f, 100.0f, 0.1f), 50.0f));
        layout.add(std::make_unique<juce::AudioParameterBool>(juce::ParameterID("spectral_tilt" + suffix, 2),
            title + "Spectral Tilt", true));
        layout.add(std::make_unique<juce::AudioParameterBool>(juce::ParameterID("spectral_auto" + suffix, 2),
            title + "Spectral Auto Threshold", true));
    }
    layout.add(std::make_unique<juce::AudioParameterChoice>(juce::ParameterID("spectral_resolution", 2),
        "Spectral Resolution", juce::StringArray { "Low", "Medium", "High" }, 1));
    layout.add(std::make_unique<juce::AudioParameterChoice>(juce::ParameterID(analyzerModeParameterId, 3),
        "Analyzer Mode", juce::StringArray { "Off", "In", "Out", "In + Out" }, 3));
    for (int index = 0; index < 24; ++index)
    {
        const auto suffix = juce::String(index);
        layout.add(std::make_unique<juce::AudioParameterChoice>(juce::ParameterID("spectral_slope" + suffix, 4),
            "Band " + juce::String(index + 1) + " Spectral Slope", juce::StringArray { "Use band slope", "18 dB/oct", "30 dB/oct" }, 0));
    }
    for (int index = 0; index < 24; ++index)
        layout.add(std::make_unique<juce::AudioParameterChoice>(juce::ParameterID("spectral_key" + juce::String(index), 5),
            "Band " + juce::String(index + 1) + " Spectral Input",
            juce::StringArray { "Follow global", "Internal", "External" }, 0));
    return layout;
}

inline int spectralOrder(int bandOrder, int slopeChoice) noexcept
{
    return slopeChoice == 1 ? 3 : slopeChoice == 2 ? 5 : bandOrder;
}

inline bool isParameterInVersion(const juce::AudioProcessor& processor, const juce::String& identifier, int version)
{
    const auto& parameters = processor.getParameters();
    for (int index = 0; index < std::min(parameterCountForVersion(version), parameters.size()); ++index)
        if (const auto* parameter = dynamic_cast<const juce::RangedAudioParameter*>(parameters[index]);
            parameter != nullptr && parameter->paramID == identifier)
            return true;
    return false;
}

inline bool isLegacyParameter(const juce::AudioProcessor& processor, const juce::String& identifier)
{
    return isParameterInVersion(processor, identifier, 1);
}
}
