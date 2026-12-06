#pragma once
#include <array>
#include <juce_audio_processors/juce_audio_processors.h>

namespace adids {
enum Control {
  detection,
  threshold,
  range,
  bandMode,
  link,
  linkMode,
  ahead,
  aheadOn,
  listenDelta,
  keySource,
  highPass,
  lowPass,
  listenKey,
  midi,
  quality,
  input,
  inputPan,
  output,
  outputPan,
  bypass,
  display,
  controlCount
};
extern const std::array<const char *, controlCount> ids;
juce::AudioProcessorValueTreeState::ParameterLayout parameterLayout();
} // namespace adids
