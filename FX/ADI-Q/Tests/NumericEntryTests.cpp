#include "PluginEditor.h"
#include "NumericValueLabel.h"
#include <array>
#include <atomic>
#include <cmath>
#include <iostream>
#include <stdexcept>

#if JUCE_WINDOWS
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace
{
void requireEntry(bool condition, const char* message)
{
    if (!condition) throw std::runtime_error(message);
}

void drainEntryCallbacks()
{
    auto completed = std::make_shared<std::atomic<bool>>(false);
    requireEntry(juce::MessageManager::callAsync([completed] { completed->store(true); }),
        "Numeric entry callback marker must post successfully");
   #if JUCE_WINDOWS
    const auto deadline = juce::Time::getMillisecondCounterHiRes() + 100.0;
    for (int iteration = 0; iteration < 10000 && !completed->load()
         && juce::Time::getMillisecondCounterHiRes() < deadline; ++iteration)
    {
        MSG message {};
        if (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE))
        {
            if (message.message == WM_QUIT) { PostQuitMessage(static_cast<int>(message.wParam)); break; }
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        else juce::Thread::sleep(1);
    }
   #elif JUCE_MODAL_LOOPS_PERMITTED
    juce::MessageManager::getInstance()->runDispatchLoopUntil(100);
   #endif
    requireEntry(completed->load(), "Numeric entry callback queue must drain within the test deadline");
}

template <typename Type, typename Predicate>
Type* findEntryComponent(juce::Component& component, Predicate predicate)
{
    if (auto* result = dynamic_cast<Type*>(&component); result != nullptr && predicate(*result)) return result;
    for (auto* child : component.getChildren())
        if (auto* result = findEntryComponent<Type>(*child, predicate)) return result;
    return nullptr;
}

juce::MouseEvent entryMouseEvent(juce::Component& component, int clicks = 1)
{
    const auto now = juce::Time::getCurrentTime();
    const auto position = component.getLocalBounds().toFloat().getCentre();
    return { juce::Desktop::getInstance().getMainMouseSource(), position,
        juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier), 1, 0, 0, 0, 0,
        &component, &component, now, position, now, clicks, false };
}

struct EntryFixture
{
    std::unique_ptr<ADIQAudioProcessor> processor = std::make_unique<ADIQAudioProcessor>();
    std::unique_ptr<ADIQAudioProcessorEditor> editor;

    EntryFixture()
    {
        set("filter_status0", 2.0f); set("freq0", 1000.0f); set("gain0", 6.0f); set("q0", 1.0f);
        reopen();
        auto* graph = findEntryComponent<juce::Component>(*editor,
            [](const auto& component) { return component.getName() == "EQ graph"; });
        requireEntry(graph != nullptr, "Numeric entry tests require an EQ graph");
        const auto plot = graph->getLocalBounds().toFloat().reduced(30, 14).withTrimmedBottom(26);
        const float halfHeight = std::floor(plot.getHeight() * 0.4f);
        const juce::Point<float> position(plot.getX() + std::log(100.0f) / std::log(3000.0f) * plot.getWidth(),
            plot.getY() + halfHeight * 0.5f);
        auto mouse = entryMouseEvent(*graph).withNewPosition(position);
        graph->mouseDown(mouse); graph->mouseUp(mouse);
    }

    void reopen()
    {
        editor.reset();
        editor = std::make_unique<ADIQAudioProcessorEditor>(*processor);
        editor->setVisible(true);
        requireEntry(editor->getPeer() == nullptr, "Numeric entry tests must never create a native peer");
    }

    juce::RangedAudioParameter& parameter(const char* name)
    {
        auto* parameter = processor->parameters.getParameter(name);
        requireEntry(parameter != nullptr, "Requested numeric test parameter is missing");
        return *parameter;
    }

    void set(const char* name, float value)
    {
        auto& target = parameter(name);
        target.setValueNotifyingHost(target.convertTo0to1(value));
    }

    float value(const char* name)
    {
        auto& target = parameter(name);
        return target.convertFrom0to1(target.getValue());
    }

    juce::Slider& slider(const char* title)
    {
        auto* result = findEntryComponent<juce::Slider>(*editor,
            [title](const auto& component) { return component.getTitle() == title; });
        requireEntry(result != nullptr, "Requested lower numeric slider is missing");
        return *result;
    }

    adiq::NumericValueLabel& label(juce::Slider& slider)
    {
        auto* result = findEntryComponent<adiq::NumericValueLabel>(slider, [](const auto&) { return true; });
        requireEntry(result != nullptr, "Numeric sliders must use the full-selection value label");
        return *result;
    }

    juce::TextButton& button(const char* text)
    {
        auto* result = findEntryComponent<juce::TextButton>(*editor,
            [text](const auto& component) { return component.getButtonText() == text; });
        requireEntry(result != nullptr && static_cast<bool>(result->onClick), "Requested entry-test button is missing");
        return *result;
    }
};

struct EntryParameterListener final : juce::AudioProcessorParameter::Listener
{
    explicit EntryParameterListener(juce::RangedAudioParameter& target) : parameter(target) { parameter.addListener(this); }
    ~EntryParameterListener() override { parameter.removeListener(this); }
    void parameterValueChanged(int, float) override { ++writes; }
    void parameterGestureChanged(int, bool starting) override { if (starting) ++begins; else ++ends; }
    juce::RangedAudioParameter& parameter;
    int writes = 0, begins = 0, ends = 0;
};

void testInvalidNumericEntries()
{
    EntryFixture fixture;
    fixture.button("Settings").onClick();
    struct Target { const char* title; const char* parameter; double initial; const char* validText; double validValue; };
    const std::array<Target, 3> targets {{
        { "Output", "total_output_gain", -3.0, "-6.25 dB", -6.25 },
        { "Gain scale", "total_gain_scale", 75.0, "150 %", 150.0 },
        { "Lookahead", "total_lookahead", 5.0, "5.25 ms", 5.25 }
    }};
    const std::array<const char*, 17> invalidTexts {
        "abc", "12abc", "abc%", "nan", "inf", "1e999", "+", "1.2.3", "1e+",
        "10%junk", "-2x", "0x", "NaN dB", "inf ms", "1e999%", "", "  "
    };
    for (const auto& target : targets)
    {
        auto& slider = fixture.slider(target.title);
        slider.setValue(target.initial, juce::sendNotificationSync);
        fixture.processor->history.clear();
        auto& parameter = fixture.parameter(target.parameter);
        const auto before = parameter.getValue();
        EntryParameterListener listener(parameter);
        auto& label = fixture.label(slider);
        for (const auto* invalid : invalidTexts)
        {
            requireEntry(slider.getValueFromText(invalid) == slider.getValue(),
                "Invalid numeric tokens must return the current value rather than zero or a numeric prefix");
            label.showEditor();
            label.getCurrentTextEditor()->setText(invalid, false);
            label.hideEditor(false);
            requireEntry(parameter.getValue() == before,
                "Invalid global numeric entry must preserve a nonzero normalized parameter exactly");
            requireEntry(listener.writes == 0 && listener.begins == 0 && listener.ends == 0,
                "Rejected numeric entry must not emit host values or gestures");
            requireEntry(!fixture.processor->history.canUndo() && !fixture.processor->history.canRedo(),
                "Rejected numeric entry must not add an undo transaction");
            requireEntry(label.getText() == slider.getTextFromValue(slider.getValue()),
                "Rejected numeric entry must restore the formatted current value");
        }
        label.showEditor();
        label.getCurrentTextEditor()->setText(target.validText, false);
        label.hideEditor(false);
        requireEntry(std::abs(fixture.value(target.parameter) - target.validValue) < 0.001,
            "Valid global numeric entries must retain their supported units");
        requireEntry(fixture.processor->history.undo() && parameter.getValue() == before,
            "A valid numeric edit after rejected entries must undo in one step");
        requireEntry(fixture.processor->history.redo()
            && std::abs(fixture.value(target.parameter) - target.validValue) < 0.001,
            "A valid numeric edit after rejected entries must redo in one step");
    }
    auto& output = fixture.slider("Output");
    requireEntry(std::abs(output.getValueFromText("2x") - 20.0 * std::log10(2.0)) < 0.000001,
        "Positive linear gain multiplier entries must remain supported");
    requireEntry(std::abs(output.getValueFromText("+1.5e1 dB") - 15.0) < 0.000001,
        "Complete signed scientific numeric entries must remain supported");
    auto& lookahead = fixture.slider("Lookahead");
    requireEntry(lookahead.getValueFromText("50%") == lookahead.getNormalisableRange().convertFrom0to1(0.5),
        "Percent-of-range entry must remain supported outside the absolute Gain Scale percentage");
    std::cout << "PASS invalid Output/Gain Scale/Lookahead rejection without host writes or undo; valid units and undo/redo\n";
}

void testLowerFullSelection()
{
    EntryFixture fixture;
    const std::array<const char*, 4> names { "Frequency", "Gain", "Q", "Dynamic range" };
    const std::array<const char*, 4> values { "F#1", "3.5", "2.5", "-4" };
    for (size_t index = 0; index < names.size(); ++index)
    {
        auto& slider = fixture.slider(names[index]);
        auto& label = fixture.label(slider);
        label.showEditor();
        auto* text = label.getCurrentTextEditor();
        requireEntry(dynamic_cast<adiq::NumericValueEditor*>(text) != nullptr,
            "Lower numeric boxes must open the full-selection editor");
        auto event = entryMouseEvent(*text);
        text->mouseDown(event); text->mouseUp(event);
        requireEntry(text->getHighlightedRegion().getLength() == text->getText().length(),
            "A single click must select the entire numeric value including its unit");
        text->mouseDoubleClick(entryMouseEvent(*text, 2));
        requireEntry(text->getHighlightedRegion().getLength() == text->getText().length(),
            "A second click must not replace full selection with one word");
        text->setHighlightedRegion({ 0, 1 });
        requireEntry(text->keyPressed(juce::KeyPress('a', juce::ModifierKeys::commandModifier, 0))
            && text->getHighlightedRegion().getLength() == text->getText().length(),
            "Ctrl+A must select all text in every lower numeric box");
        text->insertTextAtCaret(values[index]);
        requireEntry(text->getText() == values[index], "Typing after double-click must replace the whole old value");
        label.hideEditor(false);
        if (index == 0) requireEntry(std::abs(fixture.value("freq0") - 46.24930284) < 0.0001,
            "Lower frequency double-click note entry must preserve the exact note frequency");
        if (index == 1) requireEntry(std::abs(fixture.value("gain0") - 3.5f) < 0.001f,
            "Lower gain entry must commit the supplied gain");
        if (index == 2) requireEntry(std::abs(fixture.value("q0") - 2.5f) < 0.001f,
            "Lower Q entry must commit the supplied quality");
        if (index == 3) requireEntry(std::abs(fixture.value("target_gain0") - fixture.value("gain0") + 4.0f) < 0.001f,
            "Lower dynamic range entry must commit the relative target gain");
    }
    auto& label = fixture.label(fixture.slider("Frequency"));
    const auto before = fixture.value("freq0");
    label.showEditor();
    label.getCurrentTextEditor()->setText("8kHz", false);
    label.getCurrentTextEditor()->keyPressed(juce::KeyPress(juce::KeyPress::escapeKey));
    drainEntryCallbacks();
    requireEntry(label.getCurrentTextEditor() == nullptr && fixture.value("freq0") == before,
        "Escape must still cancel lower numeric edits without committing");
    std::cout << "PASS lower numeric click/double-click/Ctrl+A selection, note precision and Escape\n";
}

void testGlobalNumericAndAnalyzerState()
{
    EntryFixture fixture;
    fixture.button("Settings").onClick();
    auto& scale = fixture.slider("Gain scale");
    requireEntry(scale.getTextFromValue(100.0) == "100.0%", "Gain Scale must use percentage units");
    requireEntry(std::abs(scale.getValueFromText("100%") - 100.0) < 0.001,
        "A percent Gain Scale entry must remain an absolute percentage rather than a normalized endpoint");
    auto& label = fixture.label(scale);
    label.showEditor();
    label.getCurrentTextEditor()->setText("75%", false);
    label.hideEditor(false);
    requireEntry(std::abs(fixture.value("total_gain_scale") - 75.0f) < 0.001f,
        "The processing Gain Scale box must commit its percentage directly");
    auto& scaleParameter = fixture.parameter("total_gain_scale");
    requireEntry(scaleParameter.getText(scaleParameter.convertTo0to1(100.0f), 32) == "100.0%"
        && scaleParameter.getText(scaleParameter.convertTo0to1(75.0f), 32) == "75.0%"
        && scaleParameter.getLabel() == "%",
        "Gain Scale host text and unit label must identify an absolute percentage");
    requireEntry(std::abs(scaleParameter.convertFrom0to1(scaleParameter.getValueForText("75.0%")) - 75.0f) < 0.001f,
        "Gain Scale host text must round-trip a formatted percentage");
    fixture.button("Close").onClick();
    drainEntryCallbacks();
    fixture.button("Bypass: Off").onClick();
    requireEntry(fixture.value("total_bypass") == 1.0f && fixture.button("Bypass: On").getToggleState(),
        "Global bypass must have an unambiguous active bypass label and state");
    fixture.button("Bypass: On").onClick();
    requireEntry(fixture.value("total_bypass") == 0.0f && !fixture.button("Bypass: Off").getToggleState(),
        "Turning bypass off must restore the unambiguous processing state");
    requireEntry(fixture.parameter("total_bypass").getText(0.0f, 16) == "Off"
        && fixture.parameter("total_bypass").getText(1.0f, 16) == "On",
        "Host bypass text must report the actual bypass polarity");
    requireEntry(fixture.button("In + Out").getToggleState(), "The default analyzer selection must be visible");
    fixture.button("Off").onClick();
    requireEntry(fixture.value("analyzer_mode") == 0.0f, "Analyzer click must reach its persisted Off parameter state");
    fixture.reopen();
    requireEntry(fixture.button("Off").getToggleState(), "Off must remain selected after reopening");
    fixture.button("In").onClick();
    requireEntry(fixture.value("analyzer_mode") == 1.0f, "Analyzer click must select the input-only mode");
    juce::MemoryBlock saved;
    fixture.processor->getStateInformation(saved);
    fixture.button("Out").onClick();
    requireEntry(fixture.value("analyzer_mode") == 2.0f, "Analyzer click must select the output-only mode");
    fixture.button("In + Out").onClick();
    requireEntry(fixture.value("analyzer_mode") == 3.0f, "Analyzer click must enable both feeds in one step");
    fixture.processor->setStateInformation(saved.getData(), static_cast<int>(saved.getSize()));
    fixture.reopen();
    requireEntry(fixture.value("analyzer_mode") == 1.0f, "Analyzer mode must survive host-state save and restore");
    requireEntry(fixture.button("In").getToggleState() && !fixture.button("Out").getToggleState(),
        "Host restore must light only the selected analyzer choice");
    std::cout << "PASS percentage Gain Scale, bypass label/polarity and persisted analyzer modes\n";
}
}

void runADIQNumericEntryTests()
{
    testLowerFullSelection();
    testInvalidNumericEntries();
    testGlobalNumericAndAnalyzerState();
}
