#include "Parameters.h"
#include "../../../Shared/DecimalFloat.h"
#include "adi/mix/compressor/ControlMapping.hpp"
#include "adi/mix/key_eq/Settings.hpp"
#include <algorithm>
#include <bit>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <numbers>

namespace adic {
const std::array<juce::String, controlCount> ids = [] {
  std::array<juce::String, controlCount> result;
  constexpr std::array globalIds{"style",         "threshold",
                                 "autoThreshold", "lockThreshold",
                                 "ratio",         "knee",
                                 "range",         "attack",
                                 "release",       "autoRelease",
                                 "ahead",         "hold",
                                 "character",     "characterRouting",
                                 "drive",         "wet",
                                 "wetPan",        "dry",
                                 "dryPan",        "autoGain",
                                 "showKey",       "keySource",
                                 "keyLevel",      "sync",
                                 "offset",        "length",
                                 "link",          "linkMode",
                                 "linkCentre",    "linkSurround",
                                 "linkTop",       "linkLfe"};
  constexpr std::array bandSuffix{"Used",  "Enabled",   "Frequency",
                                  "Gain",  "Q",         "Shape",
                                  "Slope", "Placement", "Speakers"};
  constexpr std::array outputIds{
      "listenKey", "listenDelta", "mix",      "input",         "inputPan",
      "output",    "outputPan",   "bypass",   "quality",       "maxAhead",
      "midi",      "meterScale",  "showKnee", "showInputMeter"};
  static_assert(globalIds.size() == firstBand &&
                listenKey + outputIds.size() == controlCount);
  std::copy(globalIds.begin(), globalIds.end(), result.begin());
  for (int b = 0; b < 6; ++b)
    for (std::size_t f = 0; f < bandSuffix.size(); ++f)
      result[static_cast<std::size_t>(firstBand + b * 9) + f] =
          "band" + juce::String(b + 1) + bandSuffix[f];
  std::copy(outputIds.begin(), outputIds.end(), result.begin() + listenKey);
  return result;
}();
namespace {
using Range = juce::NormalisableRange<float>;
using Layout = juce::AudioProcessorValueTreeState::ParameterLayout;
constexpr std::array timePosition{0.f, .1f, .25f, .5f, .7f, .9f, 1.f};
constexpr std::array timeValue{0.f, .002f, .05f, .16f, .36f, .91f, 1.f};
constexpr std::array ratioValue{1.f,   1.1f, 1.25f, 1.5f, 2.f,
                                2.75f, 4.f,  6.f,   8.f,  10.f};

template <std::size_t N>
float interpolate(float n, const std::array<float, N> &x,
                  const std::array<float, N> &y) {
  for (std::size_t i = 1; i < N; ++i)
    if (n <= x[i])
      return y[i - 1] + (n - x[i - 1]) / (x[i] - x[i - 1]) * (y[i] - y[i - 1]);
  return y.back();
}
template <class F, class I>
Range mapped(float low, float high, F forward, I inverse) {
  auto physical = [=](float n) {
    if (n <= 0.f)
      return low;
    if (n >= 1.f)
      return high;
    return std::clamp(forward(n), low, high);
  };
  return {low, high, [physical](float, float, float n) { return physical(n); },
          [=](float, float, float v) {
            if (v <= low)
              return 0.f;
            if (v >= high)
              return 1.f;
            const float estimate = std::clamp(inverse(v), 0.f, 1.f);
            const float approximate = physical(estimate);
            if (approximate == v)
              return estimate;
            // The logarithm and its inverse can round a few floats apart.
            // Recover the original physical value when a preset stores it.
            const float neighbour =
                std::nextafter(estimate, approximate < v ? 1.f : 0.f);
            if (physical(neighbour) == v)
              return neighbour;
            auto lower =
                std::bit_cast<std::uint32_t>(approximate < v ? estimate : 0.f);
            auto upper =
                std::bit_cast<std::uint32_t>(approximate < v ? 1.f : estimate);
            while (upper - lower > 1u) {
              const auto midpoint = lower + (upper - lower) / 2u;
              const auto candidate = physical(std::bit_cast<float>(midpoint));
              if (candidate == v)
                return std::bit_cast<float>(midpoint);
              if (candidate < v)
                lower = midpoint;
              else
                upper = midpoint;
            }
            const auto a = std::bit_cast<float>(lower);
            const auto b = std::bit_cast<float>(upper);
            return v - physical(a) <= physical(b) - v ? a : b;
          }};
}
Range ratioRange() {
  constexpr std::array positions{0.f, .1f, .2f, .3f, .4f,
                                 .5f, .6f, .7f, .8f, .9f};
  return mapped(
      1, 100,
      [positions](float n) {
        return n <= .9f ? interpolate(n, positions, ratioValue)
                        : 10.f + 90.f * interpolate((n - .9f) * 10.f,
                                                    timePosition, timeValue);
      },
      [positions](float r) {
        return r <= 10 ? interpolate(r, ratioValue, positions)
                       : .9f + .1f * interpolate((r - 10.f) / 90.f, timeValue,
                                                 timePosition);
      });
}
Range geometric(float low, float high) {
  const float scale = high / low;
  return mapped(
      low, high, [=](float n) { return low * std::pow(scale, n); },
      [=](float value) { return std::log(value / low) / std::log(scale); });
}
Range filterRange(adi::mix::key_eq::MovingLane lane, float low, float high) {
  const bool frequency = lane == adi::mix::key_eq::MovingLane::FrequencyLog2;
  const auto forward = [=](float n) {
    float value = 0.f;
    adi::mix::key_eq::mapTarget(lane, n, value);
    return frequency ? static_cast<float>(std::exp(static_cast<double>(value) * std::numbers::ln2)) : value;
  };
  return mapped(low, forward(1.f), forward,
                [=](float value) { return std::log(value / low) / std::log(high / low); });
}
Range levelRange() {
  constexpr float join = .2f;
  constexpr float start = .083176377f;
  return mapped(
      0, std::pow(10.f, 1.8f),
      [](float n) {
        return n < join ? start * (n / join) * (n / join)
                        : std::pow(10.f, 3.6f * (n - .5f));
      },
      [](float amp) {
        return amp < start ? join * std::sqrt(amp / start)
                           : .5f + std::log10(amp) / 3.6f;
      });
}
// Several controller positions map to the same float duration. Retain the host
// position for detectors whose time law takes a normalized input.
// Adjacent host positions can display the same milliseconds while producing
// distinct envelope coefficients. Keep the original position authoritative.
class TimePosition final : public juce::RangedAudioParameter {
public:
  TimePosition(const juce::ParameterID &parameterId, const juce::String &displayName, Range scale, float initial,
               const juce::AudioParameterFloatAttributes &attributes, const juce::AudioParameterBool* adaptiveMode)
      : RangedAudioParameter(parameterId, displayName, attributes.getAudioProcessorParameterWithIDAttributes()),
        scaling(std::move(scale)), initialPosition(scaling.convertTo0to1(initial)),
        position(initialPosition), format(attributes.getStringFromValueFunction()),
        parse(attributes.getValueFromStringFunction()), automatic(adaptiveMode) {}
  const Range &getNormalisableRange() const override { return scaling; }
  float getValue() const override { return position.load(std::memory_order_relaxed); }
  float getDefaultValue() const override { return initialPosition; }
  int getNumSteps() const override { return AudioProcessorParameterWithID::getNumSteps(); }
  juce::String getLabel() const override {
    return automatic && automatic->get() ? juce::String("%") : juce::RangedAudioParameter::getLabel();
  }
  juce::String getText(float unit, int length) const override {
    if (!automatic) return format(convertFrom0to1(unit), length);
    if (automatic->get()) return juce::String(100.f * unit, 1) + "%";
    const float ms = convertFrom0to1(unit);
    if (ms > 1000.f) return juce::String(ms * .001, 3) + " sec";
    const int digits = ms >= 999.95f ? 0 : (ms >= 99.995f ? 1 : 2);
    return juce::String(ms, digits) + " ms";
  }
  float getValueForText(const juce::String &text) const override {
    if (!automatic) return convertTo0to1(parse(text));
    const auto t = text.trim().toLowerCase();
    const char* begin = t.toRawUTF8();
    const char* end = begin + t.getNumBytesAsUTF8();
    if (begin != end && *begin == '+') {
      ++begin;
      if (begin != end && *begin == '-') return getValue();
    }
    float value{};
    const auto result = adi::fromCharsFloat(begin, end, value);
    if (result.ec != std::errc{} || !std::isfinite(value)) return getValue();
    const auto unit = juce::String::fromUTF8(result.ptr).trim();
    const bool percent = unit == "%";
    const bool ms = unit == "ms" || unit == "millisecond" || unit == "milliseconds";
    const bool seconds = unit == "s" || unit == "sec" || unit == "second" || unit == "seconds";
    if (unit.isNotEmpty() && !percent && !ms && !seconds) return getValue();
    if (percent || (automatic->get() && !ms && !seconds))
      return std::clamp(value * .01f, 0.f, 1.f);
    const float duration = seconds || (!ms && value < 10.f) ? value * 1000.f : value;
    return convertTo0to1(std::clamp(duration, scaling.start, scaling.end));
  }
  void setValue(float next) override {
    if (!std::isfinite(next)) return;
    next = std::clamp(next, 0.f, 1.f);
    if (next == getValue()) return;
    position.store(next, std::memory_order_relaxed);
    if (dirty != nullptr) dirty->store(true, std::memory_order_release);
  }
  std::atomic<bool> *dirty = nullptr;
private:
  Range scaling;
  float initialPosition;
  std::atomic<float> position;
  std::function<juce::String(float,int)> format;
  std::function<float(const juce::String &)> parse;
  const juce::AudioParameterBool* automatic;
};

enum class Unit { db, ms, hz, ratio, amplitude, percent, scalar, panLR, panMS };
void number(Layout &layout, Control id, const juce::String &name, Range scaling,
            float initial, Unit unit, const juce::AudioParameterBool* adaptiveMode = nullptr) {
  auto format = [unit](float value, int) {
    switch (unit) {
    case Unit::amplitude:
      return value == 0 ? juce::String("-inf dB")
                        : juce::String(20 * std::log10(value), 2) + " dB";
    case Unit::db:
      return juce::String(value, 2) + " dB";
    case Unit::ratio:
      return juce::String(value, 2) + ":1";
    case Unit::ms:
      return value >= 1000 ? juce::String(value / 1000, 3) + " s"
                           : juce::String(value, 3) + " ms";
    case Unit::hz:
      return juce::String(value, value < 1000 ? 2 : 0) + " Hz";
    case Unit::percent:
      return juce::String(value * 100.f, 1) + "%";
    case Unit::panLR:
    case Unit::panMS: {
      const bool ms = unit == Unit::panMS;
      if (std::abs(value) < .00005f)
        return juce::String("Center");
      return juce::String(std::abs(value) * 100, 1) +
             (value < 0 ? (ms ? "% Mid" : "% L") : (ms ? "% Side" : "% R"));
    }
    case Unit::scalar:
      return juce::String(value, 3);
    }
    return juce::String();
  };
  auto parse = [unit](const juce::String &text) {
    const auto t = text.trim().toLowerCase();
    const float v = t.getFloatValue();
    if (unit == Unit::percent)
      return v * .01f;
    if (unit == Unit::panLR || unit == Unit::panMS)
      return (t.contains("mid") || t.endsWith("l") ? -std::abs(v) : v) * .01f;
    if (unit == Unit::amplitude)
      return t.contains("inf") ? 0.f : std::pow(10.f, v / 20);
    if (unit == Unit::ms && t.endsWith("s") && !t.endsWith("ms"))
      return v * 1000;
    if (unit == Unit::hz && (t.endsWith("k") || t.endsWith("khz")))
      return v * 1000;
    return v;
  };
  auto attributes = juce::AudioParameterFloatAttributes()
                        .withStringFromValueFunction(format)
                        .withValueFromStringFunction(parse);
  if (id == attack || id == release) {
    layout.add(std::make_unique<TimePosition>(juce::ParameterID{ids[id], 1}, name, scaling, initial, attributes, adaptiveMode));
    return;
  }
  layout.add(std::make_unique<juce::AudioParameterFloat>(
      juce::ParameterID{ids[id], 1}, name, scaling, initial, attributes));
}
void toggle(Layout &layout, Control id, const juce::String &name,
            bool initial) {
  layout.add(std::make_unique<juce::AudioParameterBool>(
      juce::ParameterID{ids[id], 1}, name, initial));
}
void choices(Layout &layout, Control id, const juce::String &name,
             juce::StringArray values, int initial = 0) {
  layout.add(std::make_unique<juce::AudioParameterChoice>(
      juce::ParameterID{ids[id], 1}, name, values, initial));
}
} // namespace

void monitorEnvelopePositions(juce::AudioProcessorValueTreeState &state, std::atomic<bool> *dirty) {
  for (const auto id : {attack, release})
    static_cast<TimePosition*>(state.getParameter(ids[id]))->dirty = dirty;
}

juce::AudioProcessorValueTreeState::ParameterLayout parameterLayout() {
  Layout layout;
  choices(layout, style, "Style",
          {"Clean", "Versatile", "Smooth", "Punch", "Upward", "TTM", "Op-El",
           "Vari-Mu", "Classic", "Opto", "Vocal", "Mastering", "Bus",
           "Pumping"});
  number(layout, threshold, "Threshold", {-60, 0}, -16, Unit::db);
  toggle(layout, autoThreshold, "Auto threshold", false);
  toggle(layout, lockThreshold, "Lock threshold", false);
  number(layout, ratio, "Ratio", ratioRange(), 3.5f, Unit::ratio);
  number(layout, knee, "Knee", {0, 72}, 72.f * .1020269915f, Unit::db);
  number(layout, range, "Range", {0, 60}, 60, Unit::db);
  auto attackScale = mapped(
      .005f, 250.f, [](float n) { return .005f + 249.995f * n * n * n; },
      [](float milliseconds) {
        return std::cbrt((milliseconds - .005f) / 249.995f);
      });
  auto releaseScale = mapped(
      10.f, 2500.f,
      [](float n) {
        return 10.f + 2490.f * std::tan(1.2f * n * n) / std::tan(1.2f);
      },
      [](float milliseconds) {
        return std::sqrt(
            std::atan((milliseconds - 10.f) * std::tan(1.2f) / 2490.f) / 1.2f);
      });
  number(layout, attack, "Attack", attackScale,
         attackScale.convertFrom0to1(.1422777772f), Unit::ms);
  auto adaptiveMode = std::make_unique<juce::AudioParameterBool>(
      juce::ParameterID{ids[autoRelease], 1}, "Auto release", false);
  number(layout, release, "Release", releaseScale,
         releaseScale.convertFrom0to1(.2779431343f), Unit::ms, adaptiveMode.get());
  layout.add(std::move(adaptiveMode));
  number(layout, ahead, "Lookahead", {0, 20}, 0, Unit::ms);
  constexpr std::array holdPos{0.f, .2f, .3f, .5f, .6f, .8f, 1.f};
  constexpr std::array holdVal{0.f, 5.f, 10.f, 40.f, 80.f, 200.f, 500.f};
  number(layout, hold, "Hold",
         mapped(
             0, 500, [](float n) { return adi::mix::compressor::holdMsFromNormalized(n).value_or(0.f); },
             [=](float v) { return interpolate(v, holdVal, holdPos); }),
         0, Unit::ms);
  choices(layout, character, "Character", {"Off", "Tube", "Diode", "Bright"});
  choices(layout, characterRouting, "Character routing",
          {"Before compression", "After compression"}, 1);
  number(layout, drive, "Character drive", {-24, 24}, 0, Unit::db);
  number(layout, wet, "Wet gain", levelRange(), 1, Unit::amplitude);
  number(layout, wetPan, "Wet pan", {-1, 1}, 0, Unit::panMS);
  number(layout, dry, "Dry gain", levelRange(), 0, Unit::amplitude);
  number(layout, dryPan, "Dry pan", {-1, 1}, 0, Unit::panMS);
  toggle(layout, autoGain, "Auto gain", true);
  toggle(layout, showKey, "Show sidechain", false);
  choices(layout, keySource, "Key source",
          {"Internal", "External", "Host sync", "MIDI"});
  number(layout, keyLevel, "Key level", {-36, 36}, 0, Unit::db);
  choices(layout, sync, "Sync",
          {"Whole note", "1/2 note", "1/4 note", "1/8 note", "1/16 note"}, 2);
  number(layout, offset, "Trigger offset", geometric(.5f, 2), 1, Unit::percent);
  number(layout, length, "Trigger length", {0, 1}, .1f, Unit::percent);
  number(layout, link, "Stereo link", {0, 2}, .8042777777f, Unit::percent);
  choices(layout, linkMode, "Link mode",
          {"Mid", "Side", "Mid to Side", "Side to Mid"});
  toggle(layout, linkCentre, "Include center", false);
  toggle(layout, linkSurround, "Include surrounds", true);
  toggle(layout, linkTop, "Include heights", true);
  toggle(layout, linkLfe, "Include LFE", false);
  constexpr std::array hzDefaults{85.f, 480.f, 500.f, 1000.f, 1000.f, 1000.f};
  constexpr std::array qDefaults{1.f, .26f, .5f, 1.f, 1.f, 1.f};
  for (int b = 0; b < 6; ++b) {
    const auto prefix = "Key " + juce::String(b + 1) + " ";
    auto id = [b](BandField field) { return bandControl(b, field); };
    toggle(layout, id(BandField::used), prefix + "Used", b == 0);
    toggle(layout, id(BandField::enabled), prefix + "Enabled", true);
    number(layout, id(BandField::frequency), prefix + "Frequency",
           filterRange(adi::mix::key_eq::MovingLane::FrequencyLog2, 10, 30000), hzDefaults[static_cast<std::size_t>(b)],
           Unit::hz);
    number(layout, id(BandField::gain), prefix + "Gain", {-30, 30},
           b == 1 ? -1.f : 0.f, Unit::db);
    number(layout, id(BandField::q), prefix + "Q", filterRange(adi::mix::key_eq::MovingLane::Q, .025f, 40.f),
           qDefaults[static_cast<std::size_t>(b)], Unit::scalar);
    choices(layout, id(BandField::shape), prefix + "Shape",
            {"Bell", "Low shelf", "Low cut", "High shelf", "High cut", "Notch",
             "Band pass", "Tilt shelf", "Flat tilt", "All pass"},
            b == 0 ? 2 : 0);
    choices(layout, id(BandField::slope), prefix + "Slope",
            {"6 dB/oct", "12 dB/oct", "18 dB/oct", "24 dB/oct", "30 dB/oct",
             "36 dB/oct", "48 dB/oct", "72 dB/oct", "96 dB/oct", "Brickwall"},
            1);
    choices(layout, id(BandField::placement), prefix + "Placement",
            {"Stereo", "Mid", "Side"});
    choices(layout, id(BandField::speakers), prefix + "Speakers",
            {"All", "All except LFE", "All heights", "Front and center", "LFE",
             "Center", "Front", "Front center", "Wide", "Side surrounds",
             "Surround", "Rear surrounds", "Center surround", "Top front",
             "Top surround", "Top rear"},
            1);
  }
  toggle(layout, listenKey, "Audition key", false);
  toggle(layout, listenDelta, "Audition triggering", false);
  number(layout, mix, "Mix", {0, 2}, 1, Unit::percent);
  number(layout, input, "Input", levelRange(), 1, Unit::amplitude);
  number(layout, inputPan, "Input pan", {-1, 1}, 0, Unit::panLR);
  number(layout, output, "Output", levelRange(), 1, Unit::amplitude);
  number(layout, outputPan, "Output pan", {-1, 1}, 0, Unit::panLR);
  toggle(layout, bypass, "Bypass", false);
  choices(layout, quality, "Oversampling",
          {"Off", "2x", "4x", "8x", "16x", "32x"});
  choices(layout, maxAhead, "Maximum lookahead",
          {"Off", "1 ms", "2 ms", "5 ms", "10 ms", "20 ms"});
  toggle(layout, midi, "MIDI control", true);
  choices(layout, meterScale, "Meter scale",
          {"9 dB", "18 dB", "36 dB", "72 dB", "90 dB"}, 3);
  toggle(layout, showKnee, "Show transfer curve", false);
  toggle(layout, showInputMeter, "Show input meters", false);
  return layout;
}
} // namespace adic
