#include "Parameters.h"
#include "adi/mix/deesser/ControlMapping.hpp"
#include <algorithm>
#include <cmath>

namespace adids {
const std::array<const char *, controlCount> ids{
    "detection", "threshold", "range",     "bandMode",    "link",
    "linkMode",  "ahead",     "aheadOn",   "listenDelta", "keySource",
    "highPass",  "lowPass",   "listenKey", "midi",        "quality",
    "input",     "inputPan",  "output",    "outputPan",   "bypass",
    "display"};

namespace {
using Range = juce::NormalisableRange<float>;
using Forward = std::optional<float> (*)(float) noexcept;
Range mappedRange(Forward forward) {
  const float low = *forward(0), high = *forward(1);
  return {low, high, [forward](float, float, float u) { return *forward(u); },
          [forward](float lo, float hi, float physical) {
            if (physical <= lo)
              return 0.f;
            if (physical >= hi)
              return 1.f;
            // Return the lower edge of a rounded float plateau. Used by host/UI
            // writers.
            float left = 0, right = 1;
            for (int step = 0; step < 27; ++step) {
              const float midpoint = (left + right) * .5f;
              if (*forward(midpoint) < physical)
                left = midpoint;
              else
                right = midpoint;
            }
            return right;
          }};
}
} // namespace

juce::AudioProcessorValueTreeState::ParameterLayout parameterLayout() {
  using namespace adi::mix::deesser;
  juce::AudioProcessorValueTreeState::ParameterLayout layout;
  auto id = [](Control c) { return juce::ParameterID(ids[c], 1); };
  auto choice = [&](Control c, const char *name, juce::StringArray options,
                    int selected = 0) {
    layout.add(std::make_unique<juce::AudioParameterChoice>(id(c), name,
                                                            options, selected));
  };
  auto toggle = [&](Control c, const char *name, bool enabled) {
    layout.add(
        std::make_unique<juce::AudioParameterBool>(id(c), name, enabled));
  };
  auto number = [&](Control c, const char *name, Range scaling, float initial,
                    const char *suffix, int digits) {
    auto attributes =
        juce::AudioParameterFloatAttributes()
            .withStringFromValueFunction([=](float v, int) {
              if (c == input || c == output)
                return v == 0 ? juce::String("-inf dB")
                              : juce::String(20.f * std::log10(v), 2) + " dB";
              if (c == link)
                return juce::String(v * 200, 1) + "%";
              return juce::String(v, digits) + suffix;
            })
            .withValueFromStringFunction([=](const juce::String &text) {
              const auto t = text.trim().toLowerCase();
              const float value = t.getFloatValue();
              if (c == input || c == output)
                return t.contains("inf") ? 0.f : std::pow(10.f, value / 20.f);
              if (c == link)
                return value / 200.f;
              if ((c == highPass || c == lowPass) &&
                  (t.endsWith("k") || t.endsWith("khz")))
                return value * 1000.f;
              return value;
            });
    layout.add(std::make_unique<juce::AudioParameterFloat>(
        id(c), name, scaling, initial, attributes));
  };
  choice(detection, "Detection", {"Single Vocal", "Allround"});
  number(threshold, "Threshold", mappedRange(thresholdFromNormalized),
         *thresholdFromNormalized(.4f), " dB", 2);
  number(range, "Range", {0, 24}, 6, " dB", 2);
  choice(bandMode, "Band Processing", {"Wide Band", "Split Band"});
  number(link, "Stereo Link", {0, 1}, .5f, "%", 1);
  choice(linkMode, "Stereo Link Mode", {"Mid", "Side"});
  number(ahead, "Lookahead", {0, 15}, 12, " ms", 2);
  toggle(aheadOn, "Enable Lookahead", true);
  toggle(listenDelta, "Audition Triggering", false);
  choice(keySource, "Key Source", {"Internal", "External"});
  // Preserve the factory control coordinates, including the precision below
  // the displayed frequencies. Saved settings retain their physical values.
  number(highPass, "Key High Pass", mappedRange(frequencyFromNormalized),
         *frequencyFromNormalized(.544068038463593f),
         " Hz", 1);
  number(lowPass, "Key Low Pass", mappedRange(frequencyFromNormalized),
         *frequencyFromNormalized(.845098316669464f),
         " Hz", 1);
  toggle(listenKey, "Audition Sidechain", false);
  toggle(midi, "MIDI Control", true);
  choice(quality, "Oversampling", {"Off", "2x", "4x"});
  number(input, "Input Level", mappedRange(gainFromNormalized), 1, " dB", 2);
  number(inputPan, "Input Pan", {-1, 1}, 0, "", 3);
  number(output, "Output Level", mappedRange(gainFromNormalized), 1, " dB", 2);
  number(outputPan, "Output Pan", {-1, 1}, 0, "", 3);
  toggle(bypass, "Bypass", false);
  toggle(display, "Show Display", true);
  return layout;
}
} // namespace adids
