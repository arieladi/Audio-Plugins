#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <vector>

class StillPresetStore final
{
public:
    struct Value
    {
        juce::String id;
        float value = 0.0f;
    };

    struct Preset
    {
        juce::String name;
        std::vector<Value> parameters;
    };

    static constexpr int formatVersion = 1;
    static constexpr int maximumFileBytes = 65536;

    static Preset capture(const juce::AudioProcessor& processor, const juce::String& name);
    static Preset factoryInit(const juce::AudioProcessor& processor);
    static juce::Result validate(const juce::AudioProcessor& processor, const Preset& preset);
    static juce::Result save(const juce::File& file, const juce::AudioProcessor& processor, const Preset& preset);
    static juce::Result load(const juce::File& file, const juce::AudioProcessor& processor, Preset& preset);
    static juce::File userPresetDirectory();
    static juce::Array<juce::File> userPresets();
};
