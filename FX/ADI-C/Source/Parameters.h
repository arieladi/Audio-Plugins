#pragma once

#include <array>
#include <juce_audio_processors/juce_audio_processors.h>

namespace adic {
enum Control : int {
  style,
  threshold,
  autoThreshold,
  lockThreshold,
  ratio,
  knee,
  range,
  attack,
  release,
  autoRelease,
  ahead,
  hold,
  character,
  characterRouting,
  drive,
  wet,
  wetPan,
  dry,
  dryPan,
  autoGain,
  showKey,
  keySource,
  keyLevel,
  sync,
  offset,
  length,
  link,
  linkMode,
  linkCentre,
  linkSurround,
  linkTop,
  linkLfe,
  firstBand,
  listenKey = firstBand + 6 * 9,
  listenDelta,
  mix,
  input,
  inputPan,
  output,
  outputPan,
  bypass,
  quality,
  maxAhead,
  midi,
  meterScale,
  showKnee,
  showInputMeter,
  controlCount
};
enum class BandField {
  used,
  enabled,
  frequency,
  gain,
  q,
  shape,
  slope,
  placement,
  speakers
};
constexpr Control bandControl(int zeroBasedBand, BandField field) {
  return static_cast<Control>(firstBand + 9 * zeroBasedBand +
                              static_cast<int>(field));
}
extern const std::array<juce::String, controlCount> ids;
void monitorEnvelopePositions(juce::AudioProcessorValueTreeState &, std::atomic<bool> *);
juce::AudioProcessorValueTreeState::ParameterLayout parameterLayout();
} // namespace adic
