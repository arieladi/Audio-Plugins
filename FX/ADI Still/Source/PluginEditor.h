#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include "PluginProcessor.h"
#include "PresetStore.h"

class StillLookAndFeel final : public juce::LookAndFeel_V4
{
public:
    StillLookAndFeel();
    juce::Label* createSliderTextBox(juce::Slider&) override;
    juce::Slider::SliderLayout getSliderLayout(juce::Slider&) override;
    void drawButtonText(juce::Graphics&, juce::TextButton&, bool highlighted, bool down) override;
    void drawRotarySlider(juce::Graphics& graphics, int left, int top, int width, int height,
                          float position, float startAngle, float endAngle, juce::Slider& slider) override;
    void drawButtonBackground(juce::Graphics& graphics, juce::Button& button,
                              const juce::Colour& background, bool highlighted, bool down) override;
};

class StillSlider final : public juce::Slider
{
public:
    std::function<void()> onImmediateValueChange;
    void valueChanged() override
    {
        if (onImmediateValueChange)
            onImmediateValueChange();
    }
};

class StillControl final : public juce::Component
{
public:
    StillControl(StillAudioProcessor& processor, const juce::String& parameter,
                 const juce::String& title, const juce::String& suffix, bool warm = false);
    ~StillControl() override;
    void setAccent(juce::Colour colour) { slider.setColour(juce::Slider::rotarySliderFillColourId, colour); }
    void bind(const juce::String& parameter, const juce::String& title, const juce::String& suffix);
    void resized() override;

private:
    StillAudioProcessor& processor;
    juce::RangedAudioParameter* target = nullptr;
    juce::Label label;
    StillSlider slider;
    std::unique_ptr<juce::ParameterAttachment> attachment;
    std::unique_ptr<ParameterHistory::Gesture> gesture;
    bool updating = false;
};

class StillChoice final : public juce::Component
{
public:
    StillChoice(StillAudioProcessor& processor, const juce::String& parameter,
                const juce::String& title, bool segmented = false);
    void bind(const juce::String& parameter, const juce::String& title);
    void resized() override;

private:
    void updateButtons();
    StillAudioProcessor& processor;
    juce::RangedAudioParameter* target = nullptr;
    bool segmented;
    juce::Label label;
    juce::ComboBox choice;
    std::array<juce::TextButton, 4> buttons;
    int segmentCount = 0;
    std::unique_ptr<juce::ParameterAttachment> attachment;
};

class StillToggleAttachment final
{
public:
    StillToggleAttachment(StillAudioProcessor& processor, const juce::String& identifier, juce::TextButton& button, bool inverted = false);
    ~StillToggleAttachment();

private:
    juce::TextButton& button;
    const bool inverted;
    juce::ParameterAttachment attachment;
};

class StillSpectrum final : public juce::Component
{
public:
    explicit StillSpectrum(StillAudioProcessor& processor);
    ~StillSpectrum() override;
    void paint(juce::Graphics& graphics) override;
    void mouseDown(const juce::MouseEvent& event) override;
    void mouseDrag(const juce::MouseEvent& event) override;
    void mouseUp(const juce::MouseEvent& event) override;
    void mouseDoubleClick(const juce::MouseEvent& event) override;
    void mouseWheelMove(const juce::MouseEvent& event, const juce::MouseWheelDetails& wheel) override;
    void setSelectedNode(int node);
    void refreshDisplay();
    std::function<void(int)> onSelectionChanged;

private:
    juce::Rectangle<float> getPlot() const;
    float frequencyToX(float frequency) const;
    float sensitivityToY(float sensitivity) const;
    juce::Point<float> nodePosition(int node) const;
    int hitNode(juce::Point<float> position) const;
    void endDrag();
    StillAudioProcessor& processor;
    int selectedNode = 3;
    bool dragging = false;
    std::vector<float> lastControlValues;
    std::array<float, still::ResonanceEngine::displaySize> lastSpectrum {}, lastReduction {};
    juce::Rectangle<float> lastCurveBounds;
    double lastCurveRate = 0.0;
    int lastCurveChannels = 0;
    int lastRange = -1;
    bool curveDirty = true;
    std::array<juce::Path, 2> sensitivityPaths;
    bool refreshControlValues();
    std::array<juce::RangedAudioParameter*, 2> draggedParameters {};
    std::unique_ptr<ParameterHistory::Gesture> gesture;
};

class StillAudioProcessorEditor final : public juce::AudioProcessorEditor, private juce::Timer,
                                        private juce::ChangeListener
{
public:
    explicit StillAudioProcessorEditor(StillAudioProcessor& processor);
    ~StillAudioProcessorEditor() override;
    void paint(juce::Graphics& graphics) override;
    void resized() override;
    bool keyPressed(const juce::KeyPress& key) override;
    void mouseDown(const juce::MouseEvent& event) override;

private:
    void timerCallback() override;
    void selectNode(int node);
    void changeListenerCallback(juce::ChangeBroadcaster*) override;
    void updateHistoryButtons();
    void updateComparisonButtons();
    juce::Rectangle<int> scaledLogicalRect(float x, float y, float w, float h) const;
    void refreshPresets(const juce::File& selected = {});
    void applyPreset(const StillPresetStore::Preset& preset);
    void choosePresetFile(bool save);
    void showPresetResult(const juce::Result& result, const juce::String& success);
    StillAudioProcessor& processor;
    StillLookAndFeel lookAndFeel;
    juce::TooltipWindow tooltips { this, 500 };
    StillSpectrum spectrum;
    StillChoice mode;
    StillControl depth;
    StillControl sharpness;
    StillControl selectivity;
    StillControl attack;
    StillControl release;
    StillControl bandFrequency;
    StillControl bandSensitivity;
    StillControl bandQ;
    StillControl bandBalance;
    StillChoice bandType;
    StillChoice stereoMode;
    StillControl stereoLink;
    StillControl balance;
    StillChoice resolution;
    StillChoice oversampling;
    StillControl inputTrim;
    StillControl mix;
    StillControl trim;
    juce::TextButton bandEnabled { "ENABLED" };
    juce::TextButton sidechain { "EXTERNAL SIDECHAIN" };
    juce::TextButton bypass { "BYPASS" };
    juce::TextButton power { "Power" };
    juce::TextButton delta { "DIFF" };
    juce::TextButton slotA { "A" };
    juce::TextButton slotB { "B" };
    juce::TextButton copySlot { "A > B" };
    juce::TextButton undo { "UNDO" };
    juce::TextButton redo { "REDO" };
    juce::ComboBox presetBrowser;
    juce::TextButton savePreset { "SAVE" };
    juce::TextButton loadPreset { "LOAD" };
    juce::Label presetStatus;
    juce::Array<juce::File> presetFiles;
    std::unique_ptr<juce::FileChooser> presetChooser;
    bool presetDialogActive = false;
    std::array<juce::TextButton, 6> bandTabs;
    std::unique_ptr<StillToggleAttachment> bandEnabledAttachment;
    StillToggleAttachment sidechainAttachment;
    StillToggleAttachment bypassAttachment;
    StillToggleAttachment deltaAttachment;
    StillToggleAttachment powerAttachment;
    int lastMeterPixels = -1;
    int lastHeldMeterPixels = -1;
    int lastReductionTenths = -1;
    int selectedNode = 3;
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(StillAudioProcessorEditor)
};
