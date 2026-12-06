#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

namespace adiq
{
class NumericValueEditor final : public juce::TextEditor
{
public:
    NumericValueEditor()
    {
        setSelectAllWhenFocused(true);
        setWantsKeyboardFocus(true);
    }

    void mouseDown(const juce::MouseEvent& event) override
    {
        juce::TextEditor::mouseDown(event);
        if (!event.mods.isPopupMenu()) selectAll();
    }

    void mouseUp(const juce::MouseEvent& event) override
    {
        juce::TextEditor::mouseUp(event);
        if (event.mouseWasClicked() && !event.mods.isPopupMenu()) selectAll();
    }

    void mouseDoubleClick(const juce::MouseEvent& event) override
    {
        if (!event.mods.isPopupMenu()) selectAll();
    }

    bool keyPressed(const juce::KeyPress& key) override
    {
        if ((key.getModifiers().isCtrlDown() || key.getModifiers().isCommandDown())
            && (key.getKeyCode() == 'a' || key.getKeyCode() == 'A'))
            return selectAll();
        return juce::TextEditor::keyPressed(key);
    }
};

class NumericValueLabel final : public juce::Label
{
public:
    juce::TextEditor* createEditorComponent() override
    {
        auto* valueEditor = new NumericValueEditor();
        valueEditor->applyFontToAllText(getLookAndFeel().getLabelFont(*this));
        copyAllExplicitColoursTo(*valueEditor);
        return valueEditor;
    }

    void mouseWheelMove(const juce::MouseEvent&, const juce::MouseWheelDetails&) override {}
};
}
