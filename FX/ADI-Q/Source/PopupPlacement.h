#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

namespace adiq
{
inline juce::PopupMenu::Options popupAtMouseEvent(juce::Component& target, const juce::MouseEvent& event,
                                                 juce::Component& lifetime)
{
    const auto localPosition = event.getEventRelativeTo(&target).position;
    const auto screenPosition = target.localPointToGlobal(localPosition).roundToInt();
    return juce::PopupMenu::Options().withTargetComponent(target)
        .withTargetScreenArea(juce::Rectangle<int>(screenPosition.x, screenPosition.y, 1, 1))
        .withDeletionCheck(lifetime);
}
}
