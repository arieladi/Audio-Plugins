#include "Parameters.h"
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>

namespace adig
{
const std::array<const char*, controlCount> ids{
    "threshold", "upwardThreshold", "ratio",     "upwardRatio", "range",    "style",
    "attack",    "release",         "hold",      "knee",        "ahead",    "aheadOn",
    "keyLevelL", "keyMixL",         "keyLevelR", "keyMixR",     "external", "lowPass",
    "highPass",  "listen",          "wet",       "wetPan",      "dry",      "dryPan",
    "midi",      "quality",         "expert",    "midSide",     "input",    "inputPan",
    "output",    "outputPan",       "bypass",    "display"};
namespace
{
using Range = juce::NormalisableRange<float>;
using Layout = juce::AudioProcessorValueTreeState::ParameterLayout;
constexpr std::array timePosition{0.f, .1f, .25f, .5f, .7f, .9f, 1.f};
constexpr std::array timeValue{0.f, .002f, .05f, .16f, .36f, .91f, 1.f};
constexpr std::array ratioValue{1.f, 1.1f, 1.25f, 1.5f, 2.f, 2.75f, 4.f, 6.f, 8.f, 10.f};

template <std::size_t N>
float interpolate(float n, const std::array<float, N>& x, const std::array<float, N>& y)
{
    for (std::size_t i = 1; i < N; ++i)
        if (n <= x[i])
            return y[i - 1] + (n - x[i - 1]) / (x[i] - x[i - 1]) * (y[i] - y[i - 1]);
    return y.back();
}
template <class F, class I> Range mapped(float low, float high, F forward, I inverse)
{
    auto physical = [=](float n)
    {
        if (n <= 0.f) return low;
        if (n >= 1.f) return high;
        return std::clamp(forward(n), low, high);
    };
    return {low, high, [physical](float, float, float n) { return physical(n); },
            [=](float, float, float v)
            {
                if (v <= low) return 0.f;
                if (v >= high) return 1.f;
                const float estimate = std::clamp(inverse(v), 0.f, 1.f);
                const float approximate = physical(estimate);
                if (approximate == v) return estimate;
                // The logarithm and its inverse can round a few floats apart.
                // Recover the original physical value when a preset stores it.
                const float neighbour = std::nextafter(estimate, approximate < v ? 1.f : 0.f);
                if (physical(neighbour) == v) return neighbour;
                auto lower = std::bit_cast<std::uint32_t>(approximate < v ? estimate : 0.f);
                auto upper = std::bit_cast<std::uint32_t>(approximate < v ? 1.f : estimate);
                while (upper - lower > 1u)
                {
                    const auto midpoint = lower + (upper - lower) / 2u;
                    const auto candidate = physical(std::bit_cast<float>(midpoint));
                    if (candidate == v) return std::bit_cast<float>(midpoint);
                    if (candidate < v) lower = midpoint;
                    else upper = midpoint;
                }
                const auto a = std::bit_cast<float>(lower);
                const auto b = std::bit_cast<float>(upper);
                return v - physical(a) <= physical(b) - v ? a : b;
            }};
}
Range duration(float limit)
{
    return mapped(
        0, limit, [limit](float n) { return limit * interpolate(n, timePosition, timeValue); },
        [limit](float v) { return interpolate(v / limit, timeValue, timePosition); });
}
Range ratioRange()
{
    constexpr std::array positions{0.f, .1f, .2f, .3f, .4f, .5f, .6f, .7f, .8f, .9f};
    return mapped(
        1, 100,
        [positions](float n)
        {
            return n <= .9f ? interpolate(n, positions, ratioValue)
                            : 10.f + 90.f * interpolate((n - .9f) * 10.f, timePosition, timeValue);
        },
        [positions](float r)
        {
            return r <= 10 ? interpolate(r, ratioValue, positions)
                           : .9f + .1f * interpolate((r - 10.f) / 90.f, timeValue, timePosition);
        });
}
Range levelRange()
{
    // A quadratic taper meets the constant dB-per-turn section with the same slope.
    constexpr float join = .24127471f;
    const float amplitude = std::pow(10.f, 72.f * (join - .5f) / 20.f);
    return mapped(
        0, std::pow(10.f, 36.f / 20.f), [amplitude](float n)
        { return n < join ? amplitude * (n / join) * (n / join) : std::pow(10.f, 72.f * (n - .5f) / 20.f); },
        [amplitude](float g)
        { return g < amplitude ? join * std::sqrt(g / amplitude) : .5f + 20.f * std::log10(g) / 72.f; });
}
enum class Unit
{
    db,
    ms,
    hz,
    balance,
    ratio,
    amplitude
};
void number(Layout& layout, Control id, const char* name, Range scaling, float initial, Unit unit)
{
    auto format = [unit](float value, int)
    {
        switch (unit)
        {
        case Unit::amplitude:
            return value == 0 ? juce::String("-inf dB") : juce::String(20 * std::log10(value), 2) + " dB";
        case Unit::db:
            return juce::String(value, 2) + " dB";
        case Unit::ratio:
            return juce::String(value, 2) + ":1";
        case Unit::ms:
            return value >= 1000 ? juce::String(value / 1000, 3) + " s" : juce::String(value, 3) + " ms";
        case Unit::hz:
            return juce::String(value, value < 1000 ? 2 : 0) + " Hz";
        case Unit::balance:
            return juce::String(value, 3);
        }
        return juce::String();
    };
    auto parse = [unit](const juce::String& text)
    {
        const auto t = text.trim().toLowerCase();
        const float v = t.getFloatValue();
        if (unit == Unit::amplitude)
            return t.contains("inf") ? 0.f : std::pow(10.f, v / 20);
        if (unit == Unit::ms && t.endsWith("s") && !t.endsWith("ms"))
            return v * 1000;
        if (unit == Unit::hz && (t.endsWith("k") || t.endsWith("khz")))
            return v * 1000;
        return v;
    };
    auto attributes =
        juce::AudioParameterFloatAttributes().withStringFromValueFunction(format).withValueFromStringFunction(
            parse);
    layout.add(std::make_unique<juce::AudioParameterFloat>(juce::ParameterID{ids[id], 1}, name, scaling,
                                                           initial, attributes));
}
void toggle(Layout& layout, Control id, const char* name, bool initial)
{
    layout.add(std::make_unique<juce::AudioParameterBool>(juce::ParameterID{ids[id], 1}, name, initial));
}
void choices(Layout& layout, Control id, const char* name, juce::StringArray values)
{
    layout.add(std::make_unique<juce::AudioParameterChoice>(juce::ParameterID{ids[id], 1}, name, values, 0));
}
} // namespace
juce::AudioProcessorValueTreeState::ParameterLayout parameterLayout()
{
    Layout layout;
    number(layout, threshold, "Threshold", {-60, 0}, -18, Unit::db);
    number(layout, upwardThreshold, "Upward Threshold", {-30, 0}, -6, Unit::db);
    number(layout, ratio, "Ratio", ratioRange(), 10, Unit::ratio);
    number(layout, upwardRatio, "Upward Ratio", {1, 3}, 1.5f, Unit::ratio);
    number(layout, range, "Range", duration(100), 50, Unit::db);
    choices(layout, style, "Style", {"Classic", "Clean", "Vocal", "Guitar", "Upward", "Ducking"});
    number(layout, attack, "Attack",
           mapped(
               0, 1000, [](float n) { return 1000 * n * n * n * n; },
               [](float v) { return std::sqrt(std::sqrt(v / 1000)); }),
           1, Unit::ms);
    number(
        layout, release, "Release",
        mapped(
            0, 5000, [](float n)
            { return n < .9f ? 2500.f * (n / .9f) * (n / .9f) * (n / .9f) : 2500.f + (n - .9f) * 25000.f; },
            [](float v) { return v < 2500 ? .9f * std::cbrt(v / 2500) : .9f + (v - 2500) / 25000.f; }),
        100, Unit::ms);
    number(layout, hold, "Hold", duration(250), 2, Unit::ms);
    number(layout, knee, "Knee", {0, 30}, 0, Unit::db);
    number(layout, ahead, "Lookahead", duration(10), 0, Unit::ms);
    toggle(layout, aheadOn, "Enable Lookahead", false);
    number(layout, keyLevelL, "Left Key Level", {-36, 36}, 0, Unit::db);
    number(layout, keyMixL, "Left Key Mix", {-1, 1}, 0, Unit::balance);
    number(layout, keyLevelR, "Right Key Level", {-36, 36}, 0, Unit::db);
    number(layout, keyMixR, "Right Key Mix", {-1, 1}, 0, Unit::balance);
    toggle(layout, external, "External Key", false);
    const auto frequency = mapped(
        5, 30000, [](float n) { return 5.f * std::pow(6000.f, n); },
        [](float v) { return std::log(v / 5.f) / std::log(6000.f); });
    number(layout, lowPass, "Key Low Pass", frequency, 30000, Unit::hz);
    number(layout, highPass, "Key High Pass", frequency, 5, Unit::hz);
    toggle(layout, listen, "Listen to Key", false);
    number(layout, wet, "Wet Level", levelRange(), 1, Unit::amplitude);
    number(layout, wetPan, "Wet Pan", {-1, 1}, 0, Unit::balance);
    number(layout, dry, "Dry Level", levelRange(), 0, Unit::amplitude);
    number(layout, dryPan, "Dry Pan", {-1, 1}, 0, Unit::balance);
    toggle(layout, midi, "MIDI Trigger", true);
    choices(layout, quality, "Oversampling", {"Off", "2x", "4x"});
    toggle(layout, expert, "Expert Mode", false);
    toggle(layout, midSide, "Mid/Side", false);
    number(layout, input, "Input Level", levelRange(), 1, Unit::amplitude);
    number(layout, inputPan, "Input Pan", {-1, 1}, 0, Unit::balance);
    number(layout, output, "Output Level", levelRange(), 1, Unit::amplitude);
    number(layout, outputPan, "Output Pan", {-1, 1}, 0, Unit::balance);
    toggle(layout, bypass, "Bypass", false);
    toggle(layout, display, "Show Display", true);
    return layout;
}
} // namespace adig
