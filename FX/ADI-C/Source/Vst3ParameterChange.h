// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include <juce_audio_processors_headless/juce_audio_processors_headless.h>

namespace adic {
inline bool shouldApplyVst3Value(const juce::AudioProcessorParameter& parameter, float next) noexcept {
    const float previous = parameter.getValue();
    if (previous == next) return false;
    if (!juce::approximatelyEqual(previous, next)) return true;
    // Adjacent controller positions can produce distinct detector poles and timing coefficients.
    const auto* identified = dynamic_cast<const juce::AudioProcessorParameterWithID*>(&parameter);
    return identified != nullptr && (identified->paramID == "attack" || identified->paramID == "release" ||
           (identified->paramID.startsWith("band") && identified->paramID.endsWith("Frequency")));
}
}
