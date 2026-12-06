#pragma once

#include "PluginProcessor.h"
#include <juce_gui_extra/juce_gui_extra.h>

class ADILAudioProcessorEditor final : public juce::AudioProcessorEditor, private juce::Timer
{
public:
    explicit ADILAudioProcessorEditor(ADILAudioProcessor&);
    ~ADILAudioProcessorEditor() override;
    void paint(juce::Graphics&) override;
    void resized() override;
    bool keyPressed(const juce::KeyPress&) override;
    void mouseDown(const juce::MouseEvent&) override;

private:
    class Theme;
    class Control;
    class MeterDisplay;
    class OutputPanel;
    void timerCallback() override;
    void showPresetMenu();
    void choosePreset(bool save);
    void showOptions();
    void showResult(const juce::Result&);
    void setParameter(adil::ParameterIndex index, float value);

    ADILAudioProcessor& processor;
    std::unique_ptr<Theme> theme;
    std::unique_ptr<MeterDisplay> display;
    std::unique_ptr<OutputPanel> outputPanel;
    std::array<std::unique_ptr<Control>, adil::parameterCount> controls;
    juce::TextButton presetButton{"Init"}, saveButton{"Save"}, undoButton{"Undo"}, redoButton{"Redo"};
    juce::TextButton compareButton{"A"}, copyButton{"Copy A > B"}, optionsButton{"Options"};
    juce::TextButton outputButton{"Output options"}, resetButton{"Reset meters"};
    juce::Label status;
    juce::TooltipWindow tooltips{this, 600};
    std::unique_ptr<juce::FileChooser> fileChooser;
    juce::Rectangle<int> gainArea, rackArea, displayArea;
    juce::String transientStatus;
    int statusCountdown = 0;
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ADILAudioProcessorEditor)
};
