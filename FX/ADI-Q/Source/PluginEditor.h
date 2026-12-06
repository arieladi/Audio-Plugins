#pragma once

#include "PluginProcessor.h"
#include <functional>

namespace adiq
{
float boundedDisplayGain(float base, float target, float gainScale, float current);
}

class ADIQAudioProcessorEditor final : public juce::AudioProcessorEditor
{
public:
    explicit ADIQAudioProcessorEditor(ADIQAudioProcessor&, std::function<double()> outputWheelClock = {});
    ~ADIQAudioProcessorEditor() override;
    void paint(juce::Graphics&) override;
    void resized() override;
    void parentHierarchyChanged() override;
    void visibilityChanged() override;
    bool keyPressed(const juce::KeyPress&) override;
    float getDisplayRange() const;
    void advanceDisplayRange(double elapsedSeconds);

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ADIQAudioProcessorEditor)
};
