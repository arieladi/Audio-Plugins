#include "FrequencyText.h"
#include "PluginEditor.h"
#include "PresetStore.h"
#include <array>
#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace
{
void requireFrequency(bool condition, const char* message)
{
    if (!condition) throw std::runtime_error(message);
}

double parsed(const juce::String& text)
{
    const auto frequency = adiq::parseFrequencyText(text);
    requireFrequency(frequency.has_value(), "Valid frequency text was rejected");
    return *frequency;
}

bool samePitch(double actual, double expected)
{
    return actual > 0.0 && std::abs(1200.0 * std::log2(actual / expected)) < 0.003;
}

template <typename Type, typename Predicate>
Type* findFrequencyComponent(juce::Component& component, Predicate predicate)
{
    if (auto* candidate = dynamic_cast<Type*>(&component); candidate != nullptr && predicate(*candidate)) return candidate;
    for (auto* child : component.getChildren())
        if (auto* candidate = findFrequencyComponent<Type>(*child, predicate)) return candidate;
    return nullptr;
}

struct NoteCase
{
    const char* input;
    double frequency;
    const char* display;
};

constexpr std::array<NoteCase, 5> noteCases {{
    { "A4", 440.0, "440.00 Hz" },
    { "F#1", 46.2493028389543, "46.249 Hz" },
    { "C0", 16.3515978312874, "16.352 Hz" },
    { "A#7", 3729.310092144719, "3729.3 Hz" },
    { "C10", 16744.03617923831, "16744 Hz" }
}};

void testFrequencyGrammarAndFormatting()
{
    for (const auto& note : noteCases)
    {
        const auto frequency = parsed(note.input);
        requireFrequency(std::abs(frequency / note.frequency - 1.0) < 1.0e-12, "Note parser must preserve exact 12-TET frequency");
        requireFrequency(adiq::frequencyText(frequency) == note.display, "Frequency display must use five significant digits");
        requireFrequency(adiq::pitchText(frequency) == juce::String(note.input) + " +00", "An exact note must display zero cents");
    }
    for (const auto* input : { "F# 1", "f#1", "  F#1  ", "Gb1", "gb1" })
        requireFrequency(std::abs(parsed(input) - noteCases[1].frequency) < 1.0e-11, "Spacing, case and enharmonic flats must preserve pitch");
    for (const auto* input : { "Db2", "db2", "C#2" })
        requireFrequency(std::abs(parsed(input) - 69.295657744218) < 1.0e-10, "Flat notes must map to their enharmonic pitch");
    requireFrequency(std::abs(parsed("C+1") - parsed("C1")) < 1.0e-12, "Explicit positive octaves must be accepted");
    requireFrequency(std::abs(parsed("C-1") - 8.175798915643707) < 1.0e-12, "The parser must retain signed octave mathematics before parameter clamping");
    for (const auto* input : { "A4+20", "A4 +20", "A4 +20c", "A4 +20 cents" })
    {
        requireFrequency(std::abs(parsed(input) - 440.0 * std::exp2(20.0 / 1200.0)) < 1.0e-10, "Positive cents entry must retain its pitch offset");
        requireFrequency(adiq::pitchText(parsed(input)) == "A4 +20", "Cents input must not be falsely displayed as zero cents");
    }
    for (const auto* input : { "A4-20", "A4 -20c", "A4 -20 cents" })
    {
        requireFrequency(std::abs(parsed(input) - 440.0 * std::exp2(-20.0 / 1200.0)) < 1.0e-10, "Negative cents entry must retain its pitch offset");
        requireFrequency(adiq::pitchText(parsed(input)) == "A4 -20", "Negative cents must keep the correct sign");
    }
    for (const auto* input : { "2k", "2 k", "2kHz", "2 kHz", "2 KHZ", "2e3 Hz" })
        requireFrequency(parsed(input) == 2000.0, "Frequency units must accept compact and spaced kHz forms");
    for (const auto* input : { "440", "+440", "440Hz", "440 Hz", " 440.00 hz " })
        requireFrequency(parsed(input) == 440.0, "Numeric Hz entry must retain the requested value");
    requireFrequency(adiq::pitchText(46.2) == "F#1 -02", "Pitch text must report genuine numerical detuning");
    requireFrequency(adiq::frequencyText(999.9999) == "1000.0 Hz", "Display precision must roll over at powers of ten");
    for (const auto* invalid : { "", "garbage", "A", "F#", "F# +", "A4+-20", "A4--20", "A4 20",
        "A4 +oops", "A4 +20noise", "2kiwi", "2 Hz tail", "440 12", "0", "-440", "nan", "inf", "1e999", "C999999999" })
        requireFrequency(!adiq::parseFrequencyText(invalid), "Malformed frequency text must be rejected instead of becoming a different pitch");
    requireFrequency(adiq::frequencyText(0.0) == "-- Hz" && adiq::pitchText(0.0) == "--", "Invalid displays must avoid logarithms of zero");
    requireFrequency(adiq::pitchText(std::numeric_limits<double>::infinity()) == "--", "Infinite frequency must not reach note indexing");
    std::cout << "PASS frequency grammar, exact note conversion, five-digit Hz and signed cents\n";
}

void testFrequencyParameterAndState()
{
    auto processor = std::make_unique<ADIQAudioProcessor>();
    auto* frequency = processor->parameters.getParameter("freq0");
    requireFrequency(frequency != nullptr && frequency->getNormalisableRange().interval == 0.0f, "Main frequency parameters must not snap to tenths of a hertz");
    const auto& range = frequency->getNormalisableRange();
    requireFrequency(range.start == 10.0f && range.end == 160000.0f
        && range.convertFrom0to1(0.5f) == 1000.0f, "Frequency automation endpoints and midpoint must stay unchanged");
    requireFrequency(processor->parameters.getParameter("side_freq0")->getNormalisableRange().interval == 0.1f,
        "Unrelated detector frequency quantization must stay unchanged");
    for (const auto& note : noteCases)
    {
        processor->history.setValue(*frequency, static_cast<float>(parsed(note.input)));
        const auto stored = processor->parameters.getRawParameterValue("freq0")->load();
        requireFrequency(samePitch(stored, note.frequency), "Physical parameter storage must not quantize entered notes");
        requireFrequency(adiq::pitchText(stored).endsWith("+00"), "Stored exact notes must retain zero-cent readout");
        requireFrequency(adiq::frequencyText(stored) == note.display, "Physical note display must retain reference precision");
        juce::MemoryBlock state;
        processor->getStateInformation(state);
        processor->history.setValue(*frequency, 1234.567f);
        processor->setStateInformation(state.getData(), static_cast<int>(state.getSize()));
        requireFrequency(samePitch(processor->parameters.getRawParameterValue("freq0")->load(), note.frequency),
            "Host state round-trip must retain note tuning");
        const auto preset = ADIQPresetStore::capture(*processor, "Note precision");
        juce::TemporaryFile temporary(".adi-q");
        requireFrequency(ADIQPresetStore::save(temporary.getFile(), *processor, preset).wasOk(), "Precision preset must save");
        ADIQPresetStore::Preset reloaded;
        requireFrequency(ADIQPresetStore::load(temporary.getFile(), *processor, reloaded).wasOk(), "Precision preset must reload");
        const auto entry = std::find_if(reloaded.parameters.begin(), reloaded.parameters.end(), [](const auto& parameter) { return parameter.id == "freq0"; });
        requireFrequency(entry != reloaded.parameters.end() && samePitch(entry->value, note.frequency), "Preset serialization must not round exact notes");
    }
    for (int midi = 4; midi <= 142; ++midi)
    {
        const auto expected = 440.0 * std::exp2((midi - 69.0) / 12.0);
        auto physical = static_cast<float>(expected);
        for (int roundTrip = 0; roundTrip < 20; ++roundTrip)
            physical = range.snapToLegalValue(range.convertFrom0to1(range.convertTo0to1(physical)));
        requireFrequency(samePitch(physical, expected), "Repeated normalized automation conversion must preserve notes within three thousandths of a cent");
    }
    std::cout << "PASS continuous frequency storage, note state/preset round-trips and unchanged automation mapping\n";
}

struct FrequencyGestureListener final : juce::AudioProcessorParameter::Listener
{
    explicit FrequencyGestureListener(juce::RangedAudioParameter& target) : parameter(target) { parameter.addListener(this); }
    ~FrequencyGestureListener() override { parameter.removeListener(this); }
    void parameterValueChanged(int, float) override {}
    void parameterGestureChanged(int, bool begin) override { if (begin) ++begins; else ++ends; }
    juce::RangedAudioParameter& parameter;
    int begins = 0, ends = 0;
};

void testFrequencyPanelPath()
{
    auto processor = std::make_unique<ADIQAudioProcessor>();
    auto editor = std::make_unique<ADIQAudioProcessorEditor>(*processor);
    auto* graph = findFrequencyComponent<juce::Component>(*editor, [](const auto& component) { return component.getName() == "EQ graph"; });
    requireFrequency(graph != nullptr, "Frequency precision test needs the actual editor graph");
    const auto position = graph->getLocalBounds().toFloat().getCentre();
    const auto now = juce::Time::getCurrentTime();
    const juce::MouseEvent click { juce::Desktop::getInstance().getMainMouseSource(), position,
        juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier), 1, 0, 0, 0, 0,
        graph, graph, now, position, now, 2, false };
    graph->mouseDoubleClick(click);
    auto* slider = findFrequencyComponent<juce::Slider>(*editor, [](const auto& component) { return component.getTitle() == "Frequency"; });
    requireFrequency(slider != nullptr && slider->isEnabled(), "The selected band must expose its frequency editor");
    requireFrequency(slider->getMinimum() == 10.0 && slider->getMaximum() == 30000.0,
        "The visible frequency control must share the 10 Hz to 30 kHz graph travel range");
    auto* parameter = processor->parameters.getParameter("freq0");
    FrequencyGestureListener listener(*parameter);
    const auto before = processor->parameters.getRawParameterValue("freq0")->load();
    for (const auto& note : noteCases)
    {
        const auto frequency = slider->valueFromTextFunction(note.input);
        requireFrequency(samePitch(frequency, note.frequency), "The actual panel parser must share exact note conversion");
        slider->setValue(frequency, juce::sendNotificationSync);
        requireFrequency(samePitch(processor->parameters.getRawParameterValue("freq0")->load(), note.frequency),
            "The actual slider and parameter gesture must not reintroduce tenth-hertz snapping");
    }
    requireFrequency(listener.begins == static_cast<int>(noteCases.size()) && listener.ends == listener.begins,
        "Each frequency text change must emit exactly one balanced host gesture");
    const auto afterNotes = processor->parameters.getRawParameterValue("freq0")->load();
    slider->setValue(slider->valueFromTextFunction("garbage"), juce::sendNotificationSync);
    requireFrequency(processor->parameters.getRawParameterValue("freq0")->load() == afterNotes
        && listener.begins == static_cast<int>(noteCases.size()) && listener.ends == listener.begins,
        "Rejected panel text must retain the current value without emitting a host gesture");
    for (size_t index = 0; index < noteCases.size(); ++index)
        requireFrequency(processor->history.undo(), "Every note entry must remain individually undoable");
    requireFrequency(samePitch(processor->parameters.getRawParameterValue("freq0")->load(), before), "Undo must restore the initial exact frequency");
    slider->setValue(slider->valueFromTextFunction("40000"), juce::sendNotificationSync);
    requireFrequency(std::abs(processor->parameters.getRawParameterValue("freq0")->load() - 30000.0f) < 0.03f,
        "Panel text beyond the graph range must clamp to 30 kHz without changing the host automation range");
    requireFrequency(processor->history.undo(), "Clamped panel text must remain undoable");
    std::cout << "PASS actual frequency panel parsing, slider precision and balanced undo/host gestures\n";
}
}

void runADIQFrequencyTextTests()
{
    testFrequencyGrammarAndFormatting();
    testFrequencyParameterAndState();
    testFrequencyPanelPath();
}
