#pragma once
#include "FileAudition.h"
#include <juce_gui_basics/juce_gui_basics.h>

namespace adi::view
{
class ReferenceBar final : public juce::Component
{
  public:
    ReferenceBar()
    {
        syncButton.setButtonText("Sync");
        syncButton.setTitle("Align the reference to ten seconds of the playing song");
        syncButton.onClick=[this]{if(onSync)onSync();};
        offsetButton.setTitle("Clear the reference time offset");
        offsetButton.onClick=[this]{if(onClearSync)onClearSync();};
        addAndMakeVisible(syncButton);
        addAndMakeVisible(offsetButton);
        matchButton.setButtonText("Match loudness");
        matchButton.setTitle("Measure A and B loudness for five seconds");
        matchButton.onClick=[this] { if(onMatch) onMatch(); };
        gainBox.setSliderStyle(juce::Slider::LinearBar);
        gainBox.setTextBoxStyle(juce::Slider::TextBoxLeft,false,88,22);
        gainBox.setRange(-24.,6.,.1);
        gainBox.setNumDecimalPlacesToDisplay(1);
        gainBox.setTextValueSuffix(" dB");
        gainBox.setTitle("Reference B gain");
        gainLabel.setText("B gain",juce::dontSendNotification);
        gainLabel.setJustificationType(juce::Justification::centredRight);
        addAndMakeVisible(gainLabel);
        gainBox.onValueChange=[this]
        {
            if(gainBox.isMouseButtonDown())
            {
                if(onPreviewGain)onPreviewGain(gainBox.getValue());
            }
            else if(onGain)onGain(gainBox.getValue());
        };
        gainBox.onDragEnd=[this] { if(onGain) onGain(gainBox.getValue()); };
        addAndMakeVisible(matchButton);
        addAndMakeVisible(gainBox);
        hearA.setButtonText("Hear A");
        hearB.setButtonText("Hear B");
        hearB.setColour(juce::TextButton::buttonOnColourId, juce::Colour(0xffa34350));
        addAndMakeVisible(hearA);
        addAndMakeVisible(hearB);
        hearA.onClick = [this]
        {
            if (onHear)
                onHear(false);
        };
        hearB.onClick = [this]
        {
            if (onHear)
                onHear(true);
        };
        for (size_t i = 0; i < slots.size(); ++i)
        {
            auto &button = slots[i];
            button.setButtonText(juce::String(static_cast<int>(i) + 1));
            button.onClick = [this, i]
            {
                if (onSlot)
                    onSlot(static_cast<int>(i));
            };
            addAndMakeVisible(button);
        }
        for (size_t i = 0; i < loops.size(); ++i)
        {
            auto &b = loops[i];
            const auto letter = juce::String::charToString("ABCD"[i]);
            b.setButtonText(letter);
            b.setTitle("Reference loop " + letter);
            b.setTooltip("Select loop " + letter + " or set its source-frame range");
            b.onClick = [this, i]
            {
                if (onLoop)
                    onLoop(static_cast<int>(i));
            };
            addAndMakeVisible(b);
        }
    }
    static int preferredHeight(int width) noexcept { return width < 470 ? 88 : 66; }
    void resized() override
    {
        auto r = getLocalBounds();
        const bool narrow = getWidth() < 470;
        auto syncRow = narrow ? r.removeFromBottom(22) : juce::Rectangle<int>{};
        auto matchRow = r.removeFromBottom(22);
        matchButton.setBounds(matchRow.removeFromLeft(std::min(135,matchRow.getWidth()/2)).reduced(1));
        gainLabel.setBounds(matchRow.removeFromLeft(std::min(50,matchRow.getWidth()/3)));
        gainBox.setBounds(matchRow.removeFromLeft(std::min(115,matchRow.getWidth()/2)).reduced(1));
        if (!narrow) syncRow=matchRow;
        syncButton.setBounds(syncRow.removeFromLeft(std::min(72,syncRow.getWidth()/2)).reduced(1));
        offsetButton.setBounds(syncRow.removeFromLeft(std::min(96,syncRow.getWidth())).reduced(1));
        auto slotRow = r.removeFromTop(r.getHeight() / 2);
        const int width = std::min(38, slotRow.getWidth() / 8);
        for (auto &b : slots)
            b.setBounds(slotRow.removeFromLeft(width).reduced(1, 1));
        const int unit = std::min(38, getWidth() / 7);
        hearA.setBounds(r.removeFromLeft(unit * 3 / 2).reduced(1, 0));
        hearB.setBounds(r.removeFromLeft(unit * 3 / 2).reduced(1, 0));
        for (auto &b : loops)
            b.setBounds(r.removeFromLeft(unit).reduced(1, 0));
    }
    int slotAt(juce::Point<int> position) const
    {
        for (size_t i = 0; i < slots.size(); ++i)
            if (slots[i].getBounds().contains(position))
                return static_cast<int>(i);
        return -1;
    }
    void show(const juce::ValueTree &node, bool playable, bool hearing, int selected, bool measuring = false, bool syncing = false)
    {
        const int selectedSlot = ReferenceBank::selected(node);
        for (size_t i = 0; i < slots.size(); ++i)
        {
            const int slot = static_cast<int>(i);
            const auto path = node[ReferenceBank::pathKey(slot)].toString();
            const auto name =
                juce::File::isAbsolutePath(path) ? juce::File(path).getFileName() : juce::String("Empty");
            const auto description = "Reference " + juce::String(slot + 1) + " - " + name;
            slots[i].setTitle(description);
            slots[i].setTooltip(description);
            slots[i].setToggleState(selectedSlot == slot, juce::dontSendNotification);
        }
        const auto offset=FileAudition::slotOffset(node,selectedSlot);
        syncButton.setEnabled(playable && !measuring);
        syncButton.setButtonText(syncing ? "Cancel sync" : "Sync");
        offsetButton.setVisible(offset.has_value());
        offsetButton.setEnabled(!syncing);
        if(offset)offsetButton.setButtonText((*offset>=0?"+":"")+juce::String(*offset,3)+" s");
        matchButton.setEnabled(playable && !syncing);
        matchButton.setButtonText(measuring ? "Cancel match" : "Match loudness");
        gainBox.setEnabled(playable && !measuring);
        if (!gainBox.isMouseButtonDown() && !gainBox.hasKeyboardFocus(true))
            gainBox.setValue(FileAudition::slotGain(node,selectedSlot),juce::dontSendNotification);
        hearA.setToggleState(!hearing, juce::dontSendNotification);
        hearB.setToggleState(hearing, juce::dontSendNotification);
        hearB.setEnabled(playable);
        for (size_t i = 0; i < loops.size(); ++i)
        {
            loops[i].setEnabled(playable);
            loops[i].setToggleState(selected == static_cast<int>(i), juce::dontSendNotification);
        }
    }
    std::function<void(bool)> onHear;
    std::function<void()> onMatch, onSync, onClearSync;
    std::function<void(double)> onGain, onPreviewGain;
    std::function<void(int)> onLoop;
    std::function<void(int)> onSlot;

  private:
    juce::TextButton hearA, hearB, matchButton, syncButton, offsetButton;
    juce::Slider gainBox;
    juce::Label gainLabel;
    std::array<juce::TextButton, 8> slots;
    std::array<juce::TextButton, 4> loops;
};

class ReferenceRangeEditor final : public juce::Component
{
  public:
    ReferenceRangeEditor(int letter, FileLoop current, juce::int64 total, double hz,
                         std::function<void(FileLoop)> changed)
        : length(total), rate(hz), apply(std::move(changed))
    {
        title.setText("Loop " + juce::String::charToString("ABCD"[letter]), juce::dontSendNotification);
        beginLabel.setText("First source frame", juce::dontSendNotification);
        endLabel.setText("End (exclusive)", juce::dontSendNotification);
        start.setTitle("First source frame");
        end.setTitle("Exclusive end source frame");
        start.setText(juce::String(current.valid() ? current.begin : 0), false);
        end.setText(juce::String(current.valid() ? current.end : total), false);
        for (auto *field : {&start, &end})
        {
            field->setInputRestrictions(17, "0123456789");
            field->onTextChange = [this] { refresh(); };
            field->onReturnKey = [this]
            {
                if (save.isEnabled())
                    commit(range());
            };
            field->onEscapeKey = [this] { dismiss(); };
        }
        save.setButtonText("Use loop");
        clear.setButtonText("Clear");
        save.onClick = [this] { commit(range()); };
        clear.onClick = [this] { commit({}); };
        clear.setEnabled(current.valid());
        for (juce::Component *item :
             std::array<juce::Component *, 8>{&title, &beginLabel, &endLabel, &start, &end, &time, &save, &clear})
            addAndMakeVisible(*item);
        setSize(288, 164);
        refresh();
    }
    void resized() override
    {
        auto r = getLocalBounds().reduced(8);
        title.setBounds(r.removeFromTop(24));
        for (auto item : {std::pair{&beginLabel, &start}, std::pair{&endLabel, &end}})
        {
            auto line = r.removeFromTop(30);
            item.first->setBounds(line.removeFromLeft(124));
            item.second->setBounds(line.reduced(0, 2));
        }
        time.setBounds(r.removeFromTop(28));
        auto row = r.removeFromBottom(28);
        clear.setBounds(row.removeFromLeft(80));
        save.setBounds(row.removeFromRight(100));
    }

  private:
    void dismiss()
    {
        if (auto *box = findParentComponentOfClass<juce::CallOutBox>())
            box->dismiss();
    }
    FileLoop range() const { return {start.getText().getLargeIntValue(), end.getText().getLargeIntValue()}; }
    void refresh()
    {
        const auto r = range();
        const bool valid =
            start.getText().isNotEmpty() && end.getText().isNotEmpty() && r.valid() && r.end <= length;
        save.setEnabled(valid);
        time.setText(valid ? juce::String(r.begin / rate, 4) + " s to " + juce::String(r.end / rate, 4) + " s"
                           : "Use frames 0 to " + juce::String(length),
                     juce::dontSendNotification);
    }
    void commit(FileLoop value)
    {
        if (apply)
            apply(value);
        dismiss();
    }
    juce::int64 length;
    double rate;
    std::function<void(FileLoop)> apply;
    juce::Label title, beginLabel, endLabel, time;
    juce::TextEditor start, end;
    juce::TextButton save, clear;
};
} // namespace adi::view
