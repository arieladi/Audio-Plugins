#pragma once
#include <juce_audio_processors/juce_audio_processors.h>
#include <array>

namespace adig
{
enum Control
{
    threshold,
    upwardThreshold,
    ratio,
    upwardRatio,
    range,
    style,
    attack,
    release,
    hold,
    knee,
    ahead,
    aheadOn,
    keyLevelL,
    keyMixL,
    keyLevelR,
    keyMixR,
    external,
    lowPass,
    highPass,
    listen,
    wet,
    wetPan,
    dry,
    dryPan,
    midi,
    quality,
    expert,
    midSide,
    input,
    inputPan,
    output,
    outputPan,
    bypass,
    display,
    controlCount
};
extern const std::array<const char*, controlCount> ids;
juce::AudioProcessorValueTreeState::ParameterLayout parameterLayout();
} // namespace adig
