#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_gui_basics/juce_gui_basics.h>
#include <memory>

namespace adi
{
// True for a primary Ctrl+click (Windows/Linux) or Cmd+click (macOS).
inline bool isCommandResetClick(const juce::MouseEvent& event) noexcept
{
    return !event.mods.isPopupMenu()
        && event.mods.withoutMouseButtons() == juce::ModifierKeys::commandModifier;
}

inline void enableCommandClickReset(juce::Slider& slider, double defaultValue)
{
    slider.setDoubleClickReturnValue(true, defaultValue, juce::ModifierKeys::commandModifier);
}

inline void enableCommandClickReset(juce::Slider& slider, const juce::RangedAudioParameter& parameter)
{
    enableCommandClickReset(slider, static_cast<double>(parameter.convertFrom0to1(parameter.getDefaultValue())));
}

// Forwards Ctrl/Cmd+click on a slider's value readout label back to the slider.
inline bool forwardCommandResetClick(juce::Slider& slider, const juce::MouseEvent& event)
{
    if (!isCommandResetClick(event))
        return false;
    slider.mouseDown(event.getEventRelativeTo(&slider));
    return true;
}

class CommandResetSliderLabel : public juce::Label
{
public:
    explicit CommandResetSliderLabel(juce::Slider& ownerSlider) : owner(ownerSlider) {}

    void mouseDown(const juce::MouseEvent& event) override
    {
        if (forwardCommandResetClick(owner, event))
            return;
        juce::Label::mouseDown(event);
    }

protected:
    juce::Slider& owner;
};

inline juce::Label* createCommandResetSliderTextBox(juce::LookAndFeel_V4& look, juce::Slider& slider)
{
    using Base = juce::LookAndFeel_V4;
    std::unique_ptr<juce::Label> base(look.Base::createSliderTextBox(slider));
    auto* label = new CommandResetSliderLabel(slider);
    base->copyAllExplicitColoursTo(*label);
    label->setJustificationType(base->getJustificationType());
    label->setKeyboardType(juce::TextInputTarget::decimalKeyboard);
    label->setFont(base->getFont());
    label->setEditable(base->isEditableOnSingleClick(), base->isEditableOnDoubleClick(), base->doesLossOfFocusDiscardChanges());
    return label;
}
}
