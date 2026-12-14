#pragma once
#include "Processor.h"
#include <functional>
#include <utility>
#include <vector>

namespace adig
{
// The window: a compact fixed-size panel. The top strip holds undo, redo, A/B, copy, the preset
// name and help; the main area the level controls (left), the level display (centre) and the
// style and time controls (right); the EXPERT tab opens the side-chain panel underneath; the
// bottom strip holds MIDI learn, oversampling, channel mode, bypass and the input and output
// levels. Every coordinate is in WindowLayout.h.
class Editor final : public juce::AudioProcessorEditor, private juce::Timer
{
public:
    explicit Editor(Processor&);
    ~Editor() override;
    void resized() override;
    void paint(juce::Graphics&) override;
    void visibilityChanged() override;
    void mouseDown(const juce::MouseEvent&) override;
    // Reads every parameter again and lays the window out for it (the timer does this 25 times a
    // second; the snapshot tool calls it directly).
    void syncToParameters();

private:
    friend struct WindowShotsAccess;
    struct Theme;
    struct Knob;
    struct Hot;
    struct Display;
    struct KeyBar;
    struct BarLevel;
    struct LevelPanel;
    struct LearnLayer;
    Processor& proc;
    std::unique_ptr<Theme> theme;
    std::vector<std::unique_ptr<Knob>> knobs;
    std::vector<std::unique_ptr<Hot>> hots;
    std::unique_ptr<Display> display;
    std::unique_ptr<KeyBar> keyBar;
    std::array<std::unique_ptr<BarLevel>, 2> barLevels;
    std::array<std::unique_ptr<LevelPanel>, 2> levelPanels;
    std::unique_ptr<LearnLayer> learnLayer;
    std::unique_ptr<juce::TextEditor> entry;
    std::vector<std::pair<juce::Component*, Control>> learnables;
    std::array<Knob*, controlCount> knobFor{};
    Hot *undoButton = nullptr, *redoButton = nullptr, *styleButton = nullptr, *expertTab = nullptr,
        *midiLearnButton = nullptr, *displaySwitch = nullptr;
    std::array<float, controlCount> shown{};
    juce::uint32 statusUntil = 0;
    int presetIndex = 0;
    std::array<juce::MemoryBlock, 2> snapshots;
    int selectedSlot = 0;
    juce::Array<juce::File> presetFiles;
    juce::String presetName{"Default Setting"}, statusMessage;
    std::unique_ptr<juce::FileChooser> chooser;
    bool advanced = false, upward = false, displayOn = true, bypassed = false, selectingMidiTarget = false;
    int openPanel = -1;
    unsigned ringSeen = 0;
    juce::uint32 ringTime = 0;

    void timerCallback() override;
    float read(Control) const;
    void write(Control, float physical);
    void writeNormalised(Control, float normalised);
    juce::RangedAudioParameter* parameter(Control) const;
    Knob& addKnob(Control, const char* kind, juce::Colour, bool bipolar, juce::Component* parent = nullptr);
    Hot& addHot(const juce::String& name, std::function<void(juce::Graphics&, Hot&, juce::Rectangle<float>)>,
                std::function<void()> onClick, juce::Component* parent = nullptr);
    void learnable(juce::Component&, Control);
    void typeValue(juce::Component& near, Control);
    void closeEntry();
    void togglePanel(int which);
    void chooseSlot(int);
    void showPresetMenu();
    void showStyleMenu();
    void showQualityMenu();
    void showChannelMenu();
    void showMidiMenu();
    void showHelpMenu();
    void toggleMidiLearn();
    void armLearn(Control);
    void updateLearnStatus();
    void updateLevelRing();
    Knob* partnerOf(Control) const;
    void refreshPresets();
    void choosePreset(int);
    void stepPreset(int direction);
    void browsePreset(bool saving);
    void setStatus(const juce::String&);
    int barTop() const;
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(Editor)
};
} // namespace adig
