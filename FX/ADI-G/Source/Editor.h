#pragma once
#include "Processor.h"

namespace adig
{
class Editor final : public juce::AudioProcessorEditor, private juce::Timer
{
public:
    explicit Editor(Processor&);
    ~Editor() override;
    void resized() override;
    void visibilityChanged() override;
    void paint(juce::Graphics&) override;
private:
    struct Theme;
    struct Field;
    struct Graph;
    struct KeyFilter;
    Processor& proc;
    std::unique_ptr<Theme> theme;
    std::array<std::unique_ptr<Field>,controlCount> fields;
    std::unique_ptr<Graph> graph;
    std::unique_ptr<KeyFilter> keyFilter;
    std::array<juce::TextButton,6> styleButtons;
    std::array<juce::MemoryBlock,2> snapshots;
    int selectedSlot=0;
    juce::TextButton previous {"<"}, next {">"}, save {"Save"}, slotA {"A"}, slotB {"B"}, copy {"Copy A to B"},
                     undoButton {"Undo"}, redoButton {"Redo"}, options {"Options"}, sideFold {"Side chain"};
    juce::ComboBox presets;
    juce::Array<juce::File> presetFiles;
    std::unique_ptr<juce::FileChooser> chooser;
    juce::Rectangle<int> titleBounds, stylesLabel, bodyBounds, knobsBounds, sideBounds, footerBounds;
    std::array<juce::Rectangle<int>,4> groups;
    bool sideOpen=true, advanced=false, upward=false, displayOn=true;
    juce::String statusMessage;
    void timerCallback() override;
    void mouseDown(const juce::MouseEvent&) override;
    bool selectingMidiTarget=false;
    float read(Control) const;
    void write(Control,float);
    void chooseSlot(int);
    void updateSlots();
    void showOptions();
    void refreshPresets(const juce::File& selected={});
    void choosePreset(int);
    void browsePreset(bool);
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(Editor)
};
}

