#pragma once
#include <array>
#include <juce_audio_processors/juce_audio_processors.h>
namespace adiclip
{
// Display names only; saved states store the index (0-7), so the order is fixed.
inline const juce::StringArray modes{"Soft", "Hard", "Valve", "Tape", "Diode A", "Diode B", "Amp", "Speaker"};
inline const juce::StringArray factors{"Off", "2x", "4x", "8x", "16x", "32x"};
enum Param
{
    input,
    output,
    soften,
    threshold,
    ceiling,
    mode,
    mix,
    midSide,
    target,
    zoom,
    low,
    mid,
    high,
    bandInput = 13,
    bandOutput = 17,
    bandMix = 21,
    bandSoften = 25,
    bandMode = 29,
    link = 33,
    guard,
    bypass,
    delta,
    multi,
    bandLink = 38,
    solo = 42,
    bandBypass = 46,
    online = 50,
    offline,
    count
};
struct Descriptor
{
    juce::String id, name, unit;
    float min = 0, max = 1, step = 1, initial = 0;
    juce::StringArray choices;
};
inline const std::array<Descriptor, count> &descriptors()
{
    static const auto result = []
    {
        std::array<Descriptor, count> d{};
        auto set = [&](int i, const char *id, const char *name, float lo, float hi, float step, float value,
                       const char *unit = "") { d[i] = {id, name, unit, lo, hi, step, value, {}}; };
        set(input, "input", "Input Gain", -24, 24, .1f, 0, "dB");
        set(output, "output", "Output Gain", -24, 24, .1f, 0, "dB");
        set(soften, "soften", "Soften", 0, 100, 1, 0, "%");
        set(threshold, "threshold", "Threshold", -48, 0, .1f, 0, "dB");
        set(ceiling, "ceiling", "Ceiling", -48, 0, .1f, 0, "dB");
        set(mode, "mode", "Soft Mode", 0, 7, 1, 0);
        d[mode].choices = modes;
        set(mix, "mix", "Mix", 0, 100, .1f, 100, "%");
        set(midSide, "midSide", "Mid Side", -100, 100, 1, 0, "%");
        set(target, "target", "Loudness Target", 1, 22, 1, 12);
        set(zoom, "zoom", "Visualizer Zoom", 1, 10, 1, 1);
        set(low, "low", "Crossover Low", 40, 250, 10, 100, "Hz");
        set(mid, "mid", "Crossover Mid", 100, 6000, 100, 1000, "Hz");
        set(high, "high", "Crossover High", 1000, 16000, 100, 10000, "Hz");
        for (int b = 0; b < 4; ++b)
        {
            const auto n = juce::String(b + 1);
            for (auto row : {std::pair{bandInput, "Multi InGain"},
                             {bandOutput, "Multi OutGain"},
                             {bandMix, "Multi Mix"},
                             {bandSoften, "Multi Soften"},
                             {bandMode, "Multi Soft Mode"},
                             {bandLink, "Multi Gain Link"},
                             {solo, "Multi Solo"},
                             {bandBypass, "Multi Bypass"}})
            {
                auto &p = d[row.first + b];
                p.id = "band" + n + "_" + juce::String(row.first);
                p.name = juce::String(row.second) + " " + n;
                if (row.first == bandInput || row.first == bandOutput)
                {
                    p.min = -24;
                    p.max = 24;
                    p.step = .1f;
                    p.unit = "dB";
                }
                if (row.first == bandMix || row.first == bandSoften)
                {
                    p.max = 100;
                    p.unit = "%";
                    p.initial = row.first == bandMix ? 100.f : 0.f;
                }
                if (row.first == bandMode)
                {
                    p.max = 7;
                    p.choices = modes;
                }
            }
        }
        set(link, "link", "Gain Link", 0, 1, 1, 0);
        set(guard, "guard", "Clip Guard", 0, 1, 1, 1);
        set(bypass, "bypass", "Plugin Bypassed", 0, 1, 1, 0);
        set(delta, "delta", "Delta", 0, 1, 1, 0);
        set(multi, "multi", "4 Band Mode", 0, 1, 1, 0);
        set(online, "online", "Oversampling", 0, 5, 1, 1);
        d[online].choices = factors;
        set(offline, "offline", "Export Oversampling", 0, 5, 1, 3);
        d[offline].choices = factors;
        return d;
    }();
    return result;
}
using Values = std::array<float, count>;
inline Values defaults()
{
    Values v{};
    for (int i = 0; i < count; ++i)
        v[i] = descriptors()[i].initial;
    return v;
}
inline juce::AudioProcessorValueTreeState::ParameterLayout layout()
{
    juce::AudioProcessorValueTreeState::ParameterLayout l;
    for (const auto &d : descriptors())
    {
        auto id = juce::ParameterID(d.id, 1);
        if (!d.choices.isEmpty())
            l.add(std::make_unique<juce::AudioParameterChoice>(
                id, d.name, d.choices, (int)d.initial,
                juce::AudioParameterChoiceAttributes().withAutomatable(d.id != "online" &&
                                                                       d.id != "offline")));
        else if (d.min == 0 && d.max == 1)
            l.add(std::make_unique<juce::AudioParameterBool>(id, d.name, d.initial > .5f));
        else
            l.add(std::make_unique<juce::AudioParameterFloat>(
                id, d.name, juce::NormalisableRange<float>(d.min, d.max, d.step), d.initial,
                juce::AudioParameterFloatAttributes().withLabel(d.unit).withStringFromValueFunction(
                    [d](float v, int) { return juce::String(v, d.step < 1 ? 1 : 0); })));
    }
    return l;
}
} // namespace adiclip
