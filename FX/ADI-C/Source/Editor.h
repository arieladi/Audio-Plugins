#pragma once
#include "Processor.h"

namespace adic {
class Editor final : public juce::AudioProcessorEditor, private juce::Timer {
public:
  explicit Editor(Processor &);
  ~Editor() override;

  void resized() override;
  void paint(juce::Graphics &) override;
  void visibilityChanged() override;

private:
  struct Theme;
  struct Field;
  struct Graph;
  Processor &proc;
  std::unique_ptr<Theme> theme;
  std::array<std::unique_ptr<Field>, controlCount> fields;
  std::unique_ptr<Graph> graph, keyGraph;
  std::array<juce::TextButton, 3> pageButtons;
  std::array<juce::TextButton, 6> bandButtons;
  int page = 0, bandIndex = 0;
  bool keyOpen = false;
  std::array<int, 12> configuration{};
  void layoutControls();
  void selectBand(int index);

  juce::ComboBox presets;
  juce::TextButton previous{"<"}, next{">"}, save{"Save"}, undoButton{"Undo"},
      redoButton{"Redo"};
  juce::TextButton slotA{"A"}, slotB{"B"}, copy{"Copy A to B"},
      options{"Options"};
  juce::Array<juce::File> presetFiles;
  std::unique_ptr<juce::FileChooser> chooser;
  std::array<juce::MemoryBlock, 2> snapshots;
  int selectedSlot = 0;
  juce::Rectangle<int> titleBounds, footerBounds, controlsBounds;
  juce::Rectangle<int> keyBounds;
  juce::String statusMessage, footerText;

  bool selectingMidiTarget = false;
  void mouseDown(const juce::MouseEvent &) override;
  void timerCallback() override;
  float read(Control) const;
  void write(Control, float);
  void updateSlots();
  void chooseSlot(int);
  void refreshPresets(const juce::File &selected = {});
  void choosePreset(int);
  void browsePreset(bool saving);
  void showOptions();
  JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(Editor)
};
} // namespace adic
