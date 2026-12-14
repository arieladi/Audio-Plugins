#include "PluginEditor.h"
#include "FrequencyText.h"
#include "GraphInteraction.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <vector>

#if JUCE_WINDOWS
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace
{
void requireCard(bool condition, const char* message)
{
    if (!condition) throw std::runtime_error(message);
}

void drainCardCallbacks()
{
    auto completed = std::make_shared<std::atomic<bool>>(false);
    requireCard(juce::MessageManager::callAsync([completed] { completed->store(true); }), "Card callback marker must post successfully");
   #if JUCE_WINDOWS
    const auto deadline = juce::Time::getMillisecondCounterHiRes() + 100.0;
    for (int iteration = 0; iteration < 10000 && !completed->load()
         && juce::Time::getMillisecondCounterHiRes() < deadline; ++iteration)
    {
        MSG message {};
        if (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE))
        {
            if (message.message == WM_QUIT)
            {
                PostQuitMessage(static_cast<int>(message.wParam));
                break;
            }
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        else juce::Thread::sleep(1);
    }
   #elif JUCE_MODAL_LOOPS_PERMITTED
    juce::MessageManager::getInstance()->runDispatchLoopUntil(100);
   #endif
    requireCard(completed->load(), "Card callback queue did not drain within the bounded test deadline");
}

template <typename Type, typename Predicate>
Type* findCardComponent(juce::Component& component, Predicate predicate)
{
    if (auto* result = dynamic_cast<Type*>(&component); result != nullptr && predicate(*result)) return result;
    for (auto* child : component.getChildren())
        if (auto* result = findCardComponent<Type>(*child, predicate)) return result;
    return nullptr;
}

juce::MouseEvent cardMouseEvent(juce::Component& component, juce::Point<float> position,
                               juce::Point<float> start, int modifiers = 0, bool dragged = false, int clicks = 1)
{
    const auto now = juce::Time::getCurrentTime();
    return { juce::Desktop::getInstance().getMainMouseSource(), position,
        juce::ModifierKeys(modifiers | juce::ModifierKeys::leftButtonModifier), 1, 0, 0, 0, 0,
        &component, &component, now, start, now, clicks, dragged };
}

struct CardGestureListener final : juce::AudioProcessorParameter::Listener
{
    explicit CardGestureListener(juce::RangedAudioParameter& target) : parameter(target) { parameter.addListener(this); }
    ~CardGestureListener() override { parameter.removeListener(this); }
    void parameterValueChanged(int, float) override { ++writes; }
    void parameterGestureChanged(int, bool starting) override
    {
        if (starting) { ++begins; ++depth; }
        else { ++ends; --depth; }
        requireCard(depth >= 0 && depth <= 1, "Info card host gestures must not overlap or end twice");
    }
    juce::RangedAudioParameter& parameter;
    int begins = 0, ends = 0, depth = 0, writes = 0;
};

struct CardFixture
{
    std::unique_ptr<ADIQAudioProcessor> processor = std::make_unique<ADIQAudioProcessor>();
    std::unique_ptr<ADIQAudioProcessorEditor> editor = std::make_unique<ADIQAudioProcessorEditor>(*processor);
    juce::Component* graph = findCardComponent<juce::Component>(*editor, [](const auto& component) { return component.getName() == "EQ graph"; });

    CardFixture()
    {
        requireCard(graph != nullptr, "Info card fixture needs an EQ graph");
        add(1000.0f, 3.0f);
    }

    juce::RangedAudioParameter& parameter(const char* base, int index = 0)
    {
        auto* result = processor->parameters.getParameter(juce::String(base) + juce::String(index));
        requireCard(result != nullptr, "Info card fixture parameter is missing");
        return *result;
    }

    float value(const char* base, int index = 0)
    {
        auto& result = parameter(base, index);
        return result.convertFrom0to1(result.getValue());
    }

    juce::Point<float> point(float frequency, float gain)
    {
        const auto plot = graph->getLocalBounds().toFloat().reduced(30, 14).withTrimmedBottom(26);
        const float halfHeight = std::floor(plot.getHeight() * 0.4f);
        return { plot.getX() + std::log(frequency / 10.0f) / std::log(3000.0f) * plot.getWidth(),
            plot.getY() + halfHeight - gain / 12.0f * halfHeight };
    }

    void add(float frequency, float gain)
    {
        const auto position = point(frequency, gain);
        graph->mouseDoubleClick(cardMouseEvent(*graph, position, position, 0, false, 2));
        graph->mouseMove(cardMouseEvent(*graph, position, position));
    }

    void select(int index, int modifiers = 0)
    {
        const auto position = point(value("freq", index), value("gain", index));
        graph->mouseDown(cardMouseEvent(*graph, position, position, modifiers));
        graph->mouseUp(cardMouseEvent(*graph, position, position, modifiers));
        graph->mouseMove(cardMouseEvent(*graph, position, position));
    }

    juce::Component& field(const char* name)
    {
        auto* result = findCardComponent<juce::Component>(*editor, [name](const auto& component) { return component.getName() == name; });
        requireCard(result != nullptr && result->isVisible(), "Requested info card field must be visible");
        return *result;
    }

    juce::TextEditor& text()
    {
        auto* result = findCardComponent<juce::TextEditor>(*editor, [](const auto& component) { return component.getName() == "Info value editor" && component.isVisible(); });
        requireCard(result != nullptr, "Info card must keep its value editor open while editing");
        return *result;
    }

    void open(const char* name)
    {
        auto& component = field(name);
        const auto position = component.getLocalBounds().toFloat().getCentre();
        component.mouseDoubleClick(cardMouseEvent(component, position, position, 0, false, 2));
        static_cast<void>(text());
    }

    void enter(const juce::String& value)
    {
        text().setText(value, false);
        text().keyPressed(juce::KeyPress(juce::KeyPress::returnKey));
    }

    juce::Button& button(const char* title)
    {
        auto* result = findCardComponent<juce::Button>(*editor, [title](const auto& component) { return component.getTitle() == title; });
        requireCard(result != nullptr, "Requested info card button must exist");
        return *result;
    }
};

void testCardKeyboardFocusIndication()
{
    CardFixture fixture;
    requireCard(fixture.editor->getPeer() == nullptr, "Focus-indicator checks must stay peerless");
    for (const auto* name : { "Info frequency", "Info gain", "Info Q" })
    {
        auto& field = fixture.field(name);
        const auto before = fixture.value("gain");
        auto renderedPixel = [&field]
        {
            juce::Image buffer(juce::Image::ARGB, field.getWidth(), field.getHeight(), true, juce::SoftwareImageType());
            {
                juce::Graphics graphics(buffer);
                field.paint(graphics);
            }
            return buffer.getPixelAt(1, field.getHeight() / 2);
        };
        field.focusLost(juce::Component::focusChangedDirectly);
        const auto inactive = renderedPixel();
        field.focusGained(juce::Component::focusChangedByTabKey);
        requireCard(renderedPixel() != inactive, "Tab-focused card fields must paint a visible perimeter indicator");
        field.focusLost(juce::Component::focusChangedDirectly);
        requireCard(renderedPixel() == inactive && fixture.value("gain") == before,
            "Focus loss must remove the field indicator without a parameter edit");
    }
    std::cout << "PASS peerless card-field focus perimeter paint and removal\n";
}

void testCardHistoryDuringUnchangedInteractions()
{
    CardFixture fixture;
    fixture.add(2200.0f, 2.0f);
    fixture.select(0, juce::ModifierKeys::commandModifier);
    const auto secondNode = fixture.point(fixture.value("freq", 1), fixture.value("gain", 1));
    fixture.graph->mouseMove(cardMouseEvent(*fixture.graph, secondNode, secondNode));
    fixture.processor->history.clear();
    const auto originalFirst = fixture.value("gain", 0), originalSecond = fixture.value("gain", 1);
    fixture.processor->history.setValue(fixture.parameter("gain", 0), originalFirst + 1.0f);
    requireCard(fixture.processor->history.undo() && fixture.processor->history.canRedo(), "History fixture must retain a redo action");
    CardGestureListener first(fixture.parameter("gain", 0)), second(fixture.parameter("gain", 1));
    fixture.open("Info gain");
    fixture.text().setText("4.5", false);
    requireCard(fixture.processor->history.canRedo() && first.begins == 0 && second.begins == 0,
        "Opening or typing in grouped text must not disable or discard Redo or begin host touches");
    fixture.text().keyPressed(juce::KeyPress(juce::KeyPress::escapeKey));
    requireCard(fixture.processor->history.canRedo(), "Cancelling grouped text must preserve the redo branch");
    fixture.open("Info gain");
    fixture.text().setText("17", false);
    requireCard(fixture.processor->history.redo(), "Redo must safely close an unchanged open text transaction");
    fixture.text().keyPressed(juce::KeyPress(juce::KeyPress::returnKey));
    requireCard(fixture.value("gain", 0) == originalFirst + 1.0f && fixture.value("gain", 1) == originalSecond,
        "Redo during a draft must restore its action and prevent a later stale draft commit");
    requireCard(fixture.processor->history.canUndo() && first.depth == 0 && second.depth == 0,
        "Redo must keep balanced host gestures and a usable Undo");
    requireCard(fixture.processor->history.undo(), "Sentinel undo must remain available");
    juce::Component& solo = fixture.button("Info solo");
    const auto position = solo.getLocalBounds().toFloat().getCentre();
    solo.mouseDown(cardMouseEvent(solo, position, position));
    requireCard(fixture.processor->history.canRedo(), "Stationary held Solo must not grey existing Redo");
    solo.mouseUp(cardMouseEvent(solo, position, position));
    requireCard(fixture.processor->history.redo() && fixture.processor->history.canUndo(), "Solo must preserve the redo action");
    solo.mouseDown(cardMouseEvent(solo, position, position));
    requireCard(fixture.processor->history.canUndo(), "Stationary held Solo must not grey existing Undo");
    solo.mouseUp(cardMouseEvent(solo, position, position));
    std::cout << "PASS grouped text and stationary audition preserve usable history; stale drafts after Redo stay inert\n";
}

void testCardPreferredSideClearance()
{
    for (const auto size : { juce::Point<int>(900, 600), juce::Point<int>(1100, 700), juce::Point<int>(1600, 1000) })
    {
        CardFixture fixture;
        fixture.editor->setSize(size.x, size.y);
        auto* card = findCardComponent<juce::Component>(*fixture.editor,
            [](const auto& component) { return component.getName() == "Band info card"; });
        requireCard(card != nullptr, "Card placement fixture requires its info card");
        for (const float frequency : { 10.0f, 1000.0f, 30000.0f })
            for (const float gain : { 7.3f, -7.3f, 11.0f, -11.0f })
            {
                fixture.parameter("freq").setValueNotifyingHost(fixture.parameter("freq").convertTo0to1(frequency));
                fixture.parameter("gain").setValueNotifyingHost(fixture.parameter("gain").convertTo0to1(gain));
                const auto anchor = fixture.point(fixture.value("freq"), fixture.value("gain"));
                fixture.graph->mouseMove(cardMouseEvent(*fixture.graph, anchor, anchor));
                const auto bounds = fixture.graph->getLocalArea(card, card->getLocalBounds()).toFloat();
                requireCard(bounds.getHeight() == 76.0f, "Edge placement must preserve readable four-row height");
                const auto opposite = anchor.translated(0.0f, gain > 0 ? 20.0f : -20.0f);
                requireCard(!bounds.contains(opposite), "Card edge fallback must not intercept the opposite node corridor");
                if (size == juce::Point<int>(1100, 700) && gain == 7.3f)
                    requireCard(bounds.getBottom() <= anchor.y - 6.0f,
                        "A +7.3 dB card at the standard size must remain above its node with readable content");
            }
    }
    std::cout << "PASS positive/negative node-card clearance including +7.3dB and edge fallback\n";
}

void testCardDraftHistoryCommands()
{
    enum class Command { mouseUndo, mouseRedo, undoKey, redoKey, shiftRedoKey };
    const std::array<const char*, 3> fields { "Info frequency", "Info gain", "Info Q" };
    const std::array<const char*, 3> drafts { "1700 Hz", "8.25 dB", "3.75" };
    for (const bool grouped : { false, true })
        for (size_t field = 0; field < fields.size(); ++field)
            for (const auto command : { Command::mouseUndo, Command::mouseRedo, Command::undoKey, Command::redoKey, Command::shiftRedoKey })
            {
                CardFixture fixture;
                fixture.editor->setVisible(true);
                requireCard(fixture.editor->getPeer() == nullptr, "History routing checks must remain peerless");
                fixture.add(2200.0f, -2.0f);
                if (grouped) fixture.select(0, juce::ModifierKeys::commandModifier);
                const auto secondNode = fixture.point(fixture.value("freq", 1), fixture.value("gain", 1));
                fixture.graph->mouseMove(cardMouseEvent(*fixture.graph, secondNode, secondNode));
                auto* output = fixture.processor->parameters.getParameter("total_output_gain");
                requireCard(output != nullptr, "History routing fixture requires its sentinel parameter");
                fixture.processor->history.clear();
                const auto initialOutput = output->getValue();
                fixture.processor->history.setValue(*output, 1.0f);
                fixture.processor->history.setValue(*output, 2.0f);
                const auto redoOutput = output->getValue();
                requireCard(fixture.processor->history.undo(), "Sentinel setup must leave both history directions available");
                const auto middleOutput = output->getValue();
                drainCardCallbacks();
                std::vector<std::unique_ptr<CardGestureListener>> listeners;
                std::vector<float> initial;
                for (auto* parameter : fixture.processor->getParameters())
                {
                    auto* ranged = dynamic_cast<juce::RangedAudioParameter*>(parameter);
                    requireCard(ranged != nullptr, "History routing test requires ranged parameters");
                    listeners.push_back(std::make_unique<CardGestureListener>(*ranged));
                    initial.push_back(ranged->getValue());
                }
                fixture.open(fields[field]);
                auto* entry = &fixture.text();
                entry->selectAll();
                entry->insertTextAtCaret(drafts[field]);
                requireCard(fixture.processor->history.canUndo() && fixture.processor->history.canRedo(),
                    "Typing a draft must preserve both sentinel history directions");
                const bool redo = command == Command::mouseRedo || command == Command::redoKey || command == Command::shiftRedoKey;
                if (command == Command::mouseUndo || command == Command::mouseRedo)
                {
                    auto* button = findCardComponent<juce::TextButton>(*fixture.editor,
                        [redo](const auto& candidate) { return candidate.getButtonText() == (redo ? "Redo" : "Undo"); });
                    requireCard(button && button->isEnabled() && button->onClick, "The requested header history action must be available");
                    requireCard(!button->getWantsKeyboardFocus() && !button->getMouseClickGrabsKeyboardFocus(),
                        "Mouse history must not blur and commit card text before its click callback");
                    juce::Component& target = *button;
                    const auto point = target.getLocalBounds().toFloat().getCentre();
                    target.mouseDown(cardMouseEvent(target, point, point));
                    requireCard(entry->isVisible() && output->getValue() == middleOutput,
                        "A mouse-down on history must not commit the draft or replay history before release");
                    target.mouseUp(cardMouseEvent(target, point, point));
                }
                else
                {
                    const auto modifiers = juce::ModifierKeys::commandModifier
                        | (command == Command::shiftRedoKey ? juce::ModifierKeys::shiftModifier : 0);
                    requireCard(entry->keyPressed(juce::KeyPress(command == Command::redoKey ? 'y' : 'z', modifiers, 0)),
                        "Card text must intercept a history shortcut before local text undo handles it");
                }
                requireCard(!entry->isVisible(), "History navigation must close the cancelled draft immediately");
                const auto expectedOutput = redo ? redoOutput : initialOutput;
                requireCard(output->getValue() == expectedOutput, "History navigation must replay the pre-existing sentinel");
                // Exercise queued callbacks and direct Return both before and after a later blur.
                entry->keyPressed(juce::KeyPress(juce::KeyPress::returnKey));
                static_cast<juce::Component&>(*entry).focusLost(juce::Component::focusChangedByMouseClick);
                entry->keyPressed(juce::KeyPress(juce::KeyPress::returnKey));
                entry->keyPressed(juce::KeyPress(juce::KeyPress::tabKey));
                entry->keyPressed(juce::KeyPress(juce::KeyPress::tabKey, juce::ModifierKeys::shiftModifier, 0));
                entry->keyPressed(juce::KeyPress('z', juce::ModifierKeys::commandModifier, 0));
                entry->keyPressed(juce::KeyPress('y', juce::ModifierKeys::commandModifier, 0));
                requireCard(!entry->isVisible(), "Callbacks to a cancelled entry must not reopen it or navigate history again");
                auto* card = entry->getParentComponent();
                requireCard(card->keyPressed(juce::KeyPress(juce::KeyPress::returnKey)),
                    "Return at the neutral card must not repeat a header history action");
                drainCardCallbacks();
                for (size_t index = 0; index < listeners.size(); ++index)
                {
                    const auto& listener = *listeners[index];
                    const bool sentinel = &listener.parameter == output;
                    requireCard(listener.parameter.getValue() == (sentinel ? expectedOutput : initial[index])
                        && listener.begins == (sentinel ? 1 : 0) && listener.ends == (sentinel ? 1 : 0)
                        && listener.writes == (sentinel ? 1 : 0) && listener.depth == 0,
                        "Only the existing sentinel may touch or write; cancelled drafts and trailing keys must stay silent");
                }
                requireCard(redo ? fixture.processor->history.undo() : fixture.processor->history.redo(),
                    "The opposite history direction must remain available after draft cancellation");
                requireCard(output->getValue() == middleOutput, "Cancelled drafts must not insert or replace a history entry");
            }
    std::cout << "PASS mouse and keyboard history cancel all single/grouped card drafts before replay, with inert later Return and blur\n";
}

void testHeaderMouseFocusPolicy()
{
    CardFixture fixture;
    requireCard(fixture.editor->getPeer() == nullptr, "Header focus checks must remain peerless");
    for (const auto* label : { "Init", "Save", "Load", "Undo", "Redo", "A / B", "A > B" })
    {
        auto* button = findCardComponent<juce::TextButton>(*fixture.editor,
            [label](const auto& candidate) { return candidate.getButtonText() == label; });
        requireCard(button && !button->getWantsKeyboardFocus() && !button->getMouseClickGrabsKeyboardFocus(),
            "Every header action must leave mouse focus off the button so later Return cannot re-press it");
    }
    std::cout << "PASS all seven header actions decline keyboard and mouse-click focus\n";
}

void testMovedCardFrequencyAndQualityEntry()
{
    for (const auto size : { juce::Point<int>(900, 600), juce::Point<int>(1100, 700) })
        for (const auto frequency : { 25.0f, 19000.0f })
            for (const auto gain : { -10.5f, 10.5f })
            {
                CardFixture fixture;
                fixture.editor->setVisible(true);
                fixture.editor->setSize(size.x, size.y);
                requireCard(fixture.editor->getPeer() == nullptr, "Moved-card editing checks must remain peerless");
                auto* card = fixture.field("Info frequency").getParentComponent();
                const auto initialBounds = card->getBounds();
                fixture.parameter("freq").setValueNotifyingHost(fixture.parameter("freq").convertTo0to1(frequency));
                fixture.parameter("gain").setValueNotifyingHost(fixture.parameter("gain").convertTo0to1(gain));
                fixture.select(0);
                requireCard(card->getBounds() != initialBounds, "The entry fixture must exercise a relocated card");
                for (const bool quality : { false, true })
                {
                    fixture.processor->history.clear();
                    const auto beforeFrequency = fixture.value("freq"), beforeGain = fixture.value("gain"), beforeQuality = fixture.value("q");
                    CardGestureListener frequencyEvents(fixture.parameter("freq")), gainEvents(fixture.parameter("gain")), qualityEvents(fixture.parameter("q"));
                    const auto* name = quality ? "Info Q" : "Info frequency";
                    auto& field = fixture.field(name);
                    const auto point = field.getLocalBounds().toFloat().getCentre();
                    requireCard(fixture.editor->getComponentAt(fixture.editor->getLocalPoint(&field, point).roundToInt()) == &field,
                        "The moved card's actual field bounds must remain the hit target");
                    fixture.open(name);
                    requireCard(fixture.text().getBounds() == field.getBounds(), "Numeric entry must follow its relocated field bounds");
                    const auto target = quality ? 2.75f : frequency < 1000.0f ? 65.0f : 14000.0f;
                    fixture.enter(juce::String(target));
                    requireCard(std::abs(fixture.value(quality ? "q" : "freq") - target) < (quality ? 0.0001f : 0.03f)
                        && fixture.value("gain") == beforeGain && (quality ? fixture.value("freq") == beforeFrequency : fixture.value("q") == beforeQuality),
                        "A relocated field commit must change only its own parameter");
                    requireCard(frequencyEvents.begins == (quality ? 0 : 1) && frequencyEvents.ends == (quality ? 0 : 1)
                        && qualityEvents.begins == (quality ? 1 : 0) && qualityEvents.ends == (quality ? 1 : 0) && gainEvents.begins == 0,
                        "Moved frequency/Q edits must preserve one balanced field-only host gesture");
                    requireCard(fixture.processor->history.undo() && fixture.value("freq") == beforeFrequency
                        && fixture.value("gain") == beforeGain && fixture.value("q") == beforeQuality,
                        "One undo must restore exact values after a relocated field commit");
                    requireCard(fixture.processor->history.redo()
                        && std::abs(fixture.value(quality ? "q" : "freq") - target) < (quality ? 0.0001f : 0.03f),
                        "One redo must restore the relocated field commit");
                }
            }
    std::cout << "PASS frequency and Q editing at relocated cards and minimum editor size, field-only gestures and exact undo\n";
}

void testCardTextEditing()
{
    CardFixture fixture;
    auto* card = findCardComponent<juce::Component>(*fixture.editor, [](const auto& component) { return component.getName() == "Band info card"; });
    requireCard(card != nullptr && card->isVisible(), "The selected hovered node must expose an interactive info card");
    const auto position = fixture.point(fixture.value("freq"), fixture.value("gain"));
    CardGestureListener frequencyListener(fixture.parameter("freq"));
    fixture.graph->mouseDoubleClick(cardMouseEvent(*fixture.graph, position, position, 0, false, 2));
    fixture.enter("F#1");
    requireCard(std::abs(fixture.value("freq") - 46.24930284) < 0.0001, "Node-double-click entry must preserve exact note frequency");
    requireCard(frequencyListener.begins == 1 && frequencyListener.ends == 1, "Info text commit must use one balanced parameter gesture");
    requireCard(fixture.processor->history.undo() && std::abs(fixture.value("freq") - 1000.0f) < 0.01f, "Info text entry must undo once");
    fixture.open("Info gain");
    fixture.text().setText("18", false);
    fixture.text().keyPressed(juce::KeyPress(juce::KeyPress::escapeKey));
    requireCard(std::abs(fixture.value("gain") - 3.0f) < 0.01f, "Escape must discard pending gain text");
    fixture.open("Info Q");
    fixture.enter("2.5");
    requireCard(std::abs(fixture.value("q") - 2.5f) < 0.0001f, "Q entry must update the band parameter");
    requireCard(fixture.processor->history.undo() && std::abs(fixture.value("q") - 1.0f) < 0.0001f, "Q text undo must restore its prior value");
    fixture.open("Info frequency");
    fixture.text().setText("A4", false);
    fixture.text().keyPressed(juce::KeyPress(juce::KeyPress::tabKey));
    requireCard(std::abs(fixture.value("freq") - 440.0f) < 0.001f, "Tab must commit frequency before moving to gain");
    drainCardCallbacks();
    requireCard(fixture.text().isVisible(), "Queued focus notifications must not close the field opened by Tab");
    fixture.text().setText("9.25", false);
    fixture.text().keyPressed(juce::KeyPress(juce::KeyPress::tabKey, juce::ModifierKeys::shiftModifier, 0));
    requireCard(std::abs(fixture.value("gain") - 9.25f) < 0.001f, "Shift-Tab must commit gain before returning to frequency");
    drainCardCallbacks();
    requireCard(fixture.text().isVisible(), "Queued focus notifications must not close the field opened by Shift-Tab");
    fixture.enter("2kHz");
    requireCard(std::abs(fixture.value("freq") - 2000.0f) < 0.01f, "Tab navigation must return to the frequency field");
    fixture.open("Info frequency");
    fixture.enter("40000");
    requireCard(std::abs(fixture.value("freq") - 30000.0f) < 0.03f,
        "Info card frequency entry must clamp to the 30 kHz graph limit");
    requireCard(fixture.processor->history.undo() && std::abs(fixture.value("freq") - 2000.0f) < 0.01f,
        "Clamped card entry must undo to its previous in-range frequency");
    fixture.open("Info frequency");
    fixture.text().selectAll();
    fixture.text().keyPressed(juce::KeyPress(juce::KeyPress::deleteKey));
    requireCard(fixture.value("filter_status") == 2.0f, "Delete inside text must never delete the band");
    fixture.text().keyPressed(juce::KeyPress(juce::KeyPress::escapeKey));
    const auto beforeInvalid = fixture.value("freq");
    fixture.open("Info frequency");
    fixture.enter("garbage");
    requireCard(fixture.value("freq") == beforeInvalid, "Malformed card input must preserve the existing frequency");
    std::cout << "PASS info card exact text entry, Enter/Escape/Tab/Delete, undo and host gestures\n";
}

void testCardFriendlyEntryPrecision()
{
    CardFixture fixture;
    fixture.open("Info frequency");
    requireCard(fixture.text().getText() == "1000.0 Hz", "Card frequency edit must open in readable Hz, not a raw decimal dump");
    fixture.enter("F#1");
    const std::array<const char*, 3> names { "Info frequency", "Info gain", "Info Q" };
    const std::array<const char*, 3> bases { "freq", "gain", "q" };
    fixture.parameter("gain").setValueNotifyingHost(fixture.parameter("gain").convertTo0to1(6.12345f));
    fixture.parameter("q").setValueNotifyingHost(fixture.parameter("q").convertTo0to1(1.23456f));
    fixture.processor->history.clear();
    for (size_t field = 0; field < names.size(); ++field)
    {
        auto& parameter = fixture.parameter(bases[field]);
        const auto before = parameter.getValue();
        CardGestureListener listener(parameter);
        for (int action = 0; action < 3; ++action)
        {
            fixture.open(names[field]);
            const auto expected = field == 0 ? adiq::frequencyText(fixture.value(bases[field]))
                : juce::String(fixture.value(bases[field]), field == 1 ? 2 : 3) + (field == 1 ? " dB" : "");
            requireCard(fixture.text().getText() == expected, "Card entry must use compact field-specific precision and units");
            if (action == 0) fixture.text().keyPressed(juce::KeyPress(juce::KeyPress::returnKey));
            else if (action == 1) static_cast<juce::Component&>(fixture.text()).focusLost(juce::Component::focusChangedByMouseClick);
            else
            {
                fixture.text().keyPressed(juce::KeyPress(juce::KeyPress::tabKey));
                fixture.text().keyPressed(juce::KeyPress(juce::KeyPress::escapeKey));
            }
            requireCard(parameter.getValue() == before && listener.writes == 0 && listener.depth == 0
                && listener.begins == 0 && listener.ends == 0
                && !fixture.processor->history.canUndo(),
                "Unchanged readable text must preserve exact values on Enter, blur and Tab without touches, writes or undo");
        }
    }
    std::cout << "PASS friendly card edit text and lossless no-op Enter/blur/Tab\n";
}

void testCardSelectionDragAndButtons()
{
    CardFixture fixture;
    fixture.add(3000.0f, -3.0f);
    fixture.select(0, juce::ModifierKeys::commandModifier);
    fixture.open("Info frequency");
    fixture.enter("2k");
    requireCard(std::abs(fixture.value("freq", 0) - 2000.0f) < 0.01f
        && std::abs(fixture.value("freq", 1) - 6000.0f) < 0.03f, "Info frequency must reuse the panel's relative mixed-selection edit");
    requireCard(fixture.processor->history.undo() && std::abs(fixture.value("freq", 0) - 1000.0f) < 0.01f
        && std::abs(fixture.value("freq", 1) - 3000.0f) < 0.02f, "One undo must restore every band in a grouped info edit");
    auto& gain = fixture.field("Info gain");
    const auto start = gain.getLocalBounds().toFloat().getCentre();
    const auto finish = start + juce::Point<float>(0, -20);
    const auto gainBefore = fixture.value("gain", 0);
    const auto secondBefore = fixture.value("gain", 1);
    CardGestureListener firstListener(fixture.parameter("gain", 0));
    CardGestureListener secondListener(fixture.parameter("gain", 1));
    gain.mouseDown(cardMouseEvent(gain, start, start));
    gain.mouseDrag(cardMouseEvent(gain, finish, start, 0, true));
    gain.mouseUp(cardMouseEvent(gain, finish, start, 0, true));
    requireCard(fixture.value("gain", 0) != gainBefore
        && std::abs((fixture.value("gain", 0) - gainBefore) - (fixture.value("gain", 1) - secondBefore)) < 0.001f,
        "Card gain drag must reuse the panel's additive selected-band gesture");
    requireCard(firstListener.begins == 1 && firstListener.ends == 1 && secondListener.begins == 1 && secondListener.ends == 1,
        "Card drag must emit balanced gestures for each selected band");
    requireCard(fixture.processor->history.undo() && std::abs(fixture.value("gain", 0) - gainBefore) < 0.001f,
        "One undo must restore a complete card field drag");
    auto& power = fixture.button("Info power");
    requireCard(static_cast<bool>(power.onClick), "Card power must expose its action");
    power.onClick();
    requireCard(fixture.value("filter_status", 0) == 1.0f && fixture.value("filter_status", 1) == 1.0f,
        "Card power must bypass the selected bands");
    requireCard(fixture.processor->history.undo() && fixture.value("filter_status", 0) == 2.0f,
        "Card power must use the same grouped undo path as the panel");
    static_cast<void>(fixture.button("Info shape"));
    static_cast<void>(fixture.button("Info band menu"));
    auto& remove = fixture.button("Info delete");
    requireCard(static_cast<bool>(remove.onClick), "Card delete must expose its action");
    remove.onClick();
    requireCard(fixture.value("filter_status", 0) == 0.0f && fixture.value("filter_status", 1) == 0.0f,
        "Card delete must remove selected bands");
    requireCard(fixture.processor->history.undo() && fixture.value("filter_status", 0) == 2.0f
        && fixture.value("filter_status", 1) == 2.0f, "Grouped card delete must restore both bands in one undo");
    std::cout << "PASS info card grouped text/drag, power/delete undo and menu affordances\n";
}

void testCardInvalidFocusLoss()
{
    CardFixture fixture;
    CardGestureListener frequencyListener(fixture.parameter("freq"));
    CardGestureListener gainListener(fixture.parameter("gain"));
    const auto before = fixture.value("freq");
    fixture.open("Info frequency");
    fixture.enter("garbage");
    requireCard(fixture.text().isVisible() && frequencyListener.depth == 0
        && frequencyListener.begins == 0 && frequencyListener.ends == 0 && fixture.value("freq") == before,
        "Invalid Enter must keep correction text available without touching host parameters");
    auto& gain = fixture.field("Info gain");
    const auto gainStart = gain.getLocalBounds().toFloat().getCentre();
    const auto gainEnd = gainStart + juce::Point<float>(0, -15);
    gain.mouseDown(cardMouseEvent(gain, gainStart, gainStart));
    gain.mouseDrag(cardMouseEvent(gain, gainEnd, gainStart, 0, true));
    gain.mouseUp(cardMouseEvent(gain, gainEnd, gainStart, 0, true));
    requireCard(gainListener.begins == 0 && gainListener.ends == 0 && frequencyListener.depth == 0,
        "A field mouse-down must not create any host touch while invalid text refuses to commit");
    auto& solo = fixture.button("Info solo");
    const auto soloPoint = solo.getLocalBounds().toFloat().getCentre();
    static_cast<juce::Component&>(solo).mouseDown(cardMouseEvent(solo, soloPoint, soloPoint));
    requireCard(!fixture.processor->getController().isSoloActive() && frequencyListener.depth == 0,
        "A rejected invalid edit must not start an overlapping audition gesture");
    juce::Component::SafePointer<juce::TextEditor> invalidEditor(&fixture.text());
    static_cast<juce::Component&>(*invalidEditor).focusLost(juce::Component::focusChangedByMouseClick);
    requireCard((invalidEditor == nullptr || !invalidEditor->isVisible()) && fixture.value("freq") == before
        && frequencyListener.depth == 0 && frequencyListener.begins == 0 && frequencyListener.ends == 0,
        "Invalid focus loss must discard text and close its host gesture without changing the frequency");
    fixture.open("Info frequency");
    fixture.enter("F#1");
    requireCard(std::abs(fixture.value("freq") - 46.24930284) < 0.0001
        && frequencyListener.begins == 1 && frequencyListener.ends == 1,
        "A valid card edit must work normally after invalid focus loss");
    auto* panelGain = findCardComponent<juce::Slider>(*fixture.editor, [](const auto& component) { return component.getTitle() == "Gain"; });
    requireCard(panelGain != nullptr, "The band panel gain slider must remain available");
    panelGain->setValue(5.25, juce::sendNotificationSync);
    requireCard(std::abs(fixture.value("gain") - 5.25f) < 0.001f
        && gainListener.begins == 1 && gainListener.ends == 1,
        "The next panel gesture must remain balanced after discarding invalid card input");
    const auto node = fixture.point(fixture.value("freq"), fixture.value("gain"));
    const auto destination = node + juce::Point<float>(20, -8);
    fixture.graph->mouseDown(cardMouseEvent(*fixture.graph, node, node));
    fixture.graph->mouseDrag(cardMouseEvent(*fixture.graph, destination, node, 0, true));
    fixture.graph->mouseUp(cardMouseEvent(*fixture.graph, destination, node, 0, true));
    requireCard(frequencyListener.depth == 0 && gainListener.depth == 0
        && frequencyListener.begins == 2 && frequencyListener.ends == 2
        && gainListener.begins == 2 && gainListener.ends == 2,
        "The next graph drag must not overlap or inherit the discarded card gesture");
    requireCard(fixture.processor->history.undo() && std::abs(fixture.value("gain") - 5.25f) < 0.001f,
        "The next graph drag must remain independently undoable");
    std::cout << "PASS invalid card Enter closes touches immediately; correction text, blur and later gestures remain safe\n";
}

void testCardRejectedEntryCorrection()
{
    const std::array<const char*, 3> fields { "Info frequency", "Info gain", "Info Q" };
    const std::array<const char*, 3> bases { "freq", "gain", "q" };
    const std::array<const char*, 3> validText { "F#1", "-4 dB", "2.5" };
    const std::array<double, 3> validValues { 46.24930284, -4.0, 2.5 };
    for (size_t field = 0; field < fields.size(); ++field)
    {
        CardFixture fixture;
        auto& parameter = fixture.parameter(bases[field]);
        CardGestureListener listener(parameter);
        for (const auto* invalid : { "abc", "xyz", "1junk", "nan", "", "--1" })
        {
            fixture.processor->history.clear();
            const auto before = parameter.getValue();
            const auto begins = listener.begins;
            const auto writes = listener.writes;
            fixture.open(fields[field]);
            fixture.enter(invalid);
            requireCard(fixture.text().isVisible() && parameter.getValue() == before && listener.writes == writes
                && listener.depth == 0 && listener.begins == begins && listener.ends == listener.begins
                && !fixture.processor->history.canUndo(),
                "Every rejected card field must avoid host touches, value writes and undo");
            drainCardCallbacks();
            fixture.text().keyPressed(juce::KeyPress(juce::KeyPress::returnKey));
            requireCard(listener.depth == 0 && listener.begins == begins && listener.ends == listener.begins,
                "Idle callbacks and repeated invalid Enter must not reopen a host touch");
            fixture.enter(validText[field]);
            requireCard(std::abs(fixture.value(bases[field]) - validValues[field]) < 0.0001
                && listener.depth == 0 && listener.begins == begins + 1 && listener.ends == listener.begins
                && listener.writes == writes + 1,
                "Correcting retained invalid text must use one new balanced gesture and one value write");
            requireCard(fixture.processor->history.undo() && parameter.getValue() == before
                && !fixture.processor->history.canUndo(),
                "One undo must restore a corrected card edit with no extra invalid-entry undo step");
        }
    }
    CardFixture fixture;
    fixture.add(3000.0f, -3.0f);
    fixture.select(0, juce::ModifierKeys::commandModifier);
    fixture.processor->history.clear();
    CardGestureListener first(fixture.parameter("freq", 0));
    CardGestureListener second(fixture.parameter("freq", 1));
    fixture.open("Info frequency");
    fixture.enter("abc");
    requireCard(first.depth == 0 && second.depth == 0 && first.begins == first.ends && second.begins == second.ends,
        "Rejected multi-band text must release the host touch for every selected parameter");
    fixture.enter("2k");
    requireCard(std::abs(fixture.value("freq", 0) - 2000.0f) < 0.01f
        && std::abs(fixture.value("freq", 1) - 6000.0f) < 0.03f
        && first.depth == 0 && second.depth == 0,
        "Corrected multi-band text must retain the normal relative-edit semantics with balanced touches");
    requireCard(fixture.processor->history.undo() && !fixture.processor->history.canUndo(),
        "A corrected multi-band entry must be one undo transaction");
    std::cout << "PASS all-field invalid Enter balance, repeat/idle, correction and multi-band undo\n";
}

void testCardRejectedEntryRestoreAndClose()
{
    for (const auto* field : { "Info frequency", "Info gain", "Info Q" })
    {
        CardFixture fixture;
        const auto base = juce::String(field).endsWith("frequency") ? "freq"
            : juce::String(field).endsWith("gain") ? "gain" : "q";
        auto& parameter = fixture.parameter(base);
        const auto before = parameter.getValue();
        CardGestureListener listener(parameter);
        juce::MemoryBlock state;
        fixture.processor->getStateInformation(state);
        fixture.open(field);
        fixture.enter("abc");
        juce::Component::SafePointer<juce::TextEditor> pending(&fixture.text());
        pending->setText("4", false);
        fixture.processor->setStateInformation(state.getData(), static_cast<int>(state.getSize()));
        const auto writesAfterRestore = listener.writes;
        if (pending != nullptr) pending->keyPressed(juce::KeyPress(juce::KeyPress::returnKey));
        requireCard(parameter.getValue() == before && listener.writes == writesAfterRestore
            && listener.depth == 0 && !fixture.processor->history.canUndo()
            && (pending == nullptr || !pending->isVisible()),
            "Restore must invalidate corrected text retained after rejection before a delayed Enter can write");
        fixture.select(0);
        fixture.open(field);
        fixture.enter("abc");
        const auto begins = listener.begins;
        const auto ends = listener.ends;
        fixture.editor.reset();
        requireCard(parameter.getValue() == before && listener.depth == 0
            && listener.begins == begins && listener.ends == ends,
            "Closing after rejected text must not reopen or double-end an already released host touch");
    }
    std::cout << "PASS rejected-card text restore guards and editor-close touch balance\n";
}

void testCardClosedEntryReturnRouting()
{
    enum class Closure { escape, commit, rejectEscape, rejectRestore, blur, rejectBlur, tabEscape };
    const std::array<Closure, 7> closures { Closure::escape, Closure::commit, Closure::rejectEscape,
        Closure::rejectRestore, Closure::blur, Closure::rejectBlur, Closure::tabEscape };
    const std::array<const char*, 3> fields { "Info frequency", "Info gain", "Info Q" };
    const std::array<const char*, 3> values { "1200 Hz", "4.5 dB", "2.5" };
    for (size_t field = 0; field < fields.size(); ++field)
    {
        for (const auto closure : closures)
        {
            CardFixture fixture;
            requireCard(fixture.editor->getPeer() == nullptr,
                "Card keyboard routing checks must remain self-contained without a native peer");
            auto* card = findCardComponent<juce::Component>(*fixture.editor,
                [](const auto& component) { return component.getName() == "Band info card"; });
            requireCard(card != nullptr && card->getWantsKeyboardFocus(),
                "The info card must provide a neutral parent focus destination when its text editor closes");
            for (const auto* title : { "Info power", "Info solo", "Info delete", "Info shape", "Info band menu", "Info slope" })
            {
                const auto& button = fixture.button(title);
                requireCard(!button.getWantsKeyboardFocus() && !button.getMouseClickGrabsKeyboardFocus(),
                    "Info-card action buttons must not inherit Return focus from a dismissed text editor");
            }
            std::vector<std::unique_ptr<CardGestureListener>> listeners;
            for (auto* parameter : fixture.processor->getParameters())
            {
                auto* ranged = dynamic_cast<juce::RangedAudioParameter*>(parameter);
                requireCard(ranged != nullptr, "Card routing test requires ranged processor parameters");
                listeners.push_back(std::make_unique<CardGestureListener>(*ranged));
            }
            juce::MemoryBlock state;
            fixture.processor->getStateInformation(state);
            fixture.open(fields[field]);
            auto* entry = &fixture.text();
            if (closure == Closure::commit) fixture.enter(values[field]);
            else if (closure == Closure::blur)
                static_cast<juce::Component&>(*entry).focusLost(juce::Component::focusChangedByMouseClick);
            else if (closure == Closure::tabEscape)
            {
                entry->keyPressed(juce::KeyPress(juce::KeyPress::tabKey));
                fixture.text().keyPressed(juce::KeyPress(juce::KeyPress::escapeKey));
            }
            else
            {
                if (closure != Closure::escape) fixture.enter("abc");
                if (closure == Closure::rejectRestore)
                {
                    fixture.processor->setStateInformation(state.getData(), static_cast<int>(state.getSize()));
                    entry->keyPressed(juce::KeyPress(juce::KeyPress::returnKey));
                }
                else if (closure == Closure::rejectBlur)
                    static_cast<juce::Component&>(*entry).focusLost(juce::Component::focusChangedByMouseClick);
                else entry->keyPressed(juce::KeyPress(juce::KeyPress::escapeKey));
            }
            requireCard(!entry->isVisible(), "The requested closure must dismiss the card text editor");
            struct Snapshot { float value; int begins; int ends; int writes; };
            std::vector<Snapshot> beforeReturn;
            for (const auto& listener : listeners)
                beforeReturn.push_back({ listener->parameter.getValue(), listener->begins, listener->ends, listener->writes });
            for (int press = 0; press < 2; ++press)
                requireCard(card->keyPressed(juce::KeyPress(juce::KeyPress::returnKey)),
                    "Return on the neutral card focus target must be consumed rather than activating a child button");
            drainCardCallbacks();
            for (size_t parameter = 0; parameter < listeners.size(); ++parameter)
            {
                const auto& listener = *listeners[parameter];
                const auto& before = beforeReturn[parameter];
                requireCard(listener.parameter.getValue() == before.value && listener.begins == before.begins
                    && listener.ends == before.ends && listener.writes == before.writes && listener.depth == 0,
                    "Two Returns after card closure must not toggle bypass, touch parameters or send stray values");
            }
            requireCard(fixture.value("filter_status") == 2.0f, "Dismissed-editor Return must leave the selected band active");
            fixture.select(0);
            requireCard(fixture.field(fields[field]).keyPressed(juce::KeyPress(juce::KeyPress::returnKey))
                && fixture.text().isVisible(),
                "Return deliberately delivered to a numeric field must still open its editor");
            fixture.text().keyPressed(juce::KeyPress(juce::KeyPress::escapeKey));
        }
    }
    std::cout << "PASS peerless card focus policy and Return x2 after every field's Esc/commit/reject/restore/blur/Tab closure\n";
}

void testCardRestoreAndTeardown()
{
    CardFixture fixture;
    juce::MemoryBlock state;
    fixture.processor->getStateInformation(state);
    const auto before = fixture.value("freq");
    fixture.open("Info frequency");
    fixture.text().setText("8kHz", false);
    juce::Component::SafePointer<juce::TextEditor> pending(&fixture.text());
    fixture.processor->setStateInformation(state.getData(), static_cast<int>(state.getSize()));
    if (pending != nullptr) pending->keyPressed(juce::KeyPress(juce::KeyPress::returnKey));
    requireCard(fixture.value("freq") == before && !fixture.processor->history.canUndo(),
        "Restoring host state must invalidate uncommitted card text before a delayed Enter");
    fixture.select(0);
    auto& solo = fixture.button("Info solo");
    const auto position = solo.getLocalBounds().toFloat().getCentre();
    static_cast<juce::Component&>(solo).mouseDown(cardMouseEvent(solo, position, position));
    requireCard(fixture.processor->getController().isSoloActive(), "Holding the card headphones control must audition the band");
    requireCard(solo.getToggleState(), "Held audition must immediately expose an active visual icon state");
    static_cast<juce::Component&>(solo).mouseUp(cardMouseEvent(solo, position, position));
    requireCard(!fixture.processor->getController().isSoloActive(), "Releasing card headphones must end audition");
    requireCard(!solo.getToggleState(), "Released audition must immediately clear its active visual icon state");
    static_cast<juce::Component&>(solo).mouseDown(cardMouseEvent(solo, position, position));
    fixture.editor.reset();
    requireCard(!fixture.processor->getController().isSoloActive(), "Editor teardown while card audition is held must release solo");
    std::cout << "PASS info card state-restore cancellation and solo release/teardown\n";
}

void testCardAvoidsGainContour()
{
    for (const auto size : { juce::Point<int>(900, 600), juce::Point<int>(1100, 700), juce::Point<int>(1600, 1000) })
    {
        CardFixture fixture;
        fixture.editor->setSize(size.x, size.y);
        auto* card = findCardComponent<juce::Component>(*fixture.editor,
            [](const auto& component) { return component.getName() == "Band info card"; });
        requireCard(card != nullptr, "The editable readout must expose its named component");
        const auto plot = fixture.graph->getLocalBounds().toFloat().reduced(30, 14).withTrimmedBottom(26)
            .withTop(42.0f - static_cast<float>(fixture.graph->getY()));
        for (const float frequency : { 20.0f, 44.185f, 44.87f, 46.992f, 207.63f, 1000.0f, 30000.0f })
            for (const float gain : { 1.4f, 5.75f, 6.0f, -2.71f, -5.01f })
            {
                auto& frequencyParameter = fixture.parameter("freq");
                auto& gainParameter = fixture.parameter("gain");
                frequencyParameter.setValueNotifyingHost(frequencyParameter.convertTo0to1(frequency));
                gainParameter.setValueNotifyingHost(gainParameter.convertTo0to1(gain));
                const auto anchor = fixture.point(fixture.value("freq"), fixture.value("gain"));
                fixture.graph->mouseMove(cardMouseEvent(*fixture.graph, anchor, anchor));
                requireCard(card->isVisible(), "Hovering the current node must keep its editable readout visible");
                const auto bounds = fixture.graph->getLocalArea(card, card->getLocalBounds()).toFloat();
                requireCard(plot.expanded(1.0f).contains(bounds),
                    "Readout placement must use the real graph bounds and remain visible at both frequency edges");
                const float available = gain < 0.0f ? plot.getBottom() - anchor.y - 14.0f : anchor.y - 14.0f - plot.getY();
                requireCard(bounds.getHeight() <= 76.0f,
                    "Four-row info cards must fit within 95 physical pixels at 125 percent scale");
                if (available >= 76.0f)
                    requireCard(gain < 0.0f ? bounds.getY() >= anchor.y + 13.0f : bounds.getBottom() <= anchor.y - 13.0f,
                        "Boost readouts must stay above the bell and cut readouts below the dip when compact contents fit");
                for (const auto* field : { "Info frequency", "Info gain", "Info Q" })
                {
                    auto& content = fixture.field(field);
                    requireCard(card->getLocalBounds().contains(card->getLocalArea(&content, content.getLocalBounds())),
                        "Compacted info fields must remain editable inside the card rather than clipping off its bottom");
                }
            }
    }
    std::cout << "PASS compact info card placement outside boost/cut contours at minimum, normal and large editor sizes\n";
}

void testCardHoverAndWheelRetention()
{
    CardFixture fixture;
    fixture.editor->keyPressed(juce::KeyPress(juce::KeyPress::escapeKey));
    const auto anchor = fixture.point(fixture.value("freq"), fixture.value("gain"));
    fixture.graph->mouseMove(cardMouseEvent(*fixture.graph, anchor, anchor));
    auto* card = findCardComponent<juce::Component>(*fixture.editor,
        [](const auto& component) { return component.getName() == "Band info card"; });
    requireCard(card != nullptr && card->isVisible(), "An unselected node must expose its hover card");
    const auto cardBounds = fixture.graph->getLocalArea(card, card->getLocalBounds()).toFloat();
    const auto gap = juce::Point<float>(anchor.x, (anchor.y + cardBounds.getBottom()) * 0.5f);
    requireCard(adiq::nodeReadoutBridgeContains(cardBounds, anchor, gap),
        "The node-to-card corridor must cover the pointer crossing between components");
    fixture.graph->mouseMove(cardMouseEvent(*fixture.graph, gap, gap));
    requireCard(card->isVisible(), "Crossing the gap must not hide the hover card");
    fixture.graph->mouseExit(cardMouseEvent(*fixture.graph, gap, gap));
    auto& frequency = fixture.field("Info frequency");
    const auto inside = frequency.getLocalBounds().toFloat().getCentre();
    card->mouseEnter(cardMouseEvent(frequency, inside, inside));
    fixture.graph->mouseMove(cardMouseEvent(*fixture.graph, { 0, 0 }, { 0, 0 }));
    requireCard(card->isVisible(), "Card-child entry must keep the unselected hover card alive");
    fixture.open("Info frequency");
    fixture.enter("F#1");
    requireCard(std::abs(fixture.value("freq") - 46.24930284) < 0.0001,
        "The card reached directly from hover must remain editable");
    requireCard(fixture.value("filter_status", 1) == 0.0f,
        "Editing a hover card must not create a second band");
    std::cout << "PASS info card node/gap/child hover retention and direct editing\n";
}

void testCardFieldSensitivityAndWheelIsolation()
{
    for (int field = 0; field < 3; ++field)
        for (const bool fine : { false, true })
        {
            CardFixture fixture;
            fixture.editor->setVisible(true);
            requireCard(fixture.editor->getPeer() == nullptr,
                "Card field hit tests must remain offscreen without a native peer");
            fixture.parameter("gain").setValueNotifyingHost(fixture.parameter("gain").convertTo0to1(6.0f));
            fixture.select(0);
            const std::array<const char*, 3> names { "Info frequency", "Info gain", "Info Q" };
            const std::array<const char*, 3> bases { "freq", "gain", "q" };
            const std::array<float, 3> initial { fixture.value("freq"), fixture.value("gain"), fixture.value("q") };
            fixture.processor->history.clear();
            CardGestureListener listener(fixture.parameter(bases[static_cast<size_t>(field)]));
            auto& component = fixture.field(names[static_cast<size_t>(field)]);
            const auto localPosition = component.getLocalBounds().toFloat().getCentre();
            const auto editorPosition = fixture.editor->getLocalPoint(&component, localPosition);
            const auto cardBounds = component.getParentComponent()->getBounds();
            juce::MouseWheelDetails wheel {};
            wheel.deltaY = 120.0f / 512.0f;
            for (int detent = 0; detent < 3; ++detent)
            {
                requireCard(fixture.editor->getComponentAt(editorPosition.roundToInt()) == &component,
                    "A stationary wheel pointer must remain over its original field throughout the series");
                component.mouseWheelMove(cardMouseEvent(component, localPosition, localPosition,
                    fine ? juce::ModifierKeys::shiftModifier : 0), wheel);
                requireCard(component.getParentComponent()->getBounds() == cardBounds,
                    "Card wheel edits must pin card geometry rather than retargeting another field or the graph");
            }
            const double expected = adiq::cardFieldWheelValue(field, initial[static_cast<size_t>(field)], 3.0f, fine);
            requireCard(std::abs(fixture.value(bases[static_cast<size_t>(field)]) - expected) < (field == 0 ? 0.01 : 0.001),
                "Card wheel must follow its calibrated additive or logarithmic field response");
            for (int other = 0; other < 3; ++other)
                if (other != field)
                    requireCard(fixture.value(bases[static_cast<size_t>(other)]) == initial[static_cast<size_t>(other)],
                        "A card field wheel must not change any other parameter");
            auto* card = component.getParentComponent();
            card->mouseWheelMove(cardMouseEvent(*card, { 1, 1 }, { 1, 1 }), wheel);
            requireCard(std::abs(fixture.value(bases[static_cast<size_t>(field)]) - expected) < (field == 0 ? 0.01 : 0.001),
                "Wheel input on card chrome must be consumed without editing the graph");
            requireCard(listener.begins == 1 && listener.ends == 0 && listener.depth == 1,
                "A same-field wheel burst must keep a single host gesture open");
            requireCard(fixture.processor->history.undo()
                && fixture.value(bases[static_cast<size_t>(field)]) == initial[static_cast<size_t>(field)]
                && !fixture.processor->history.canUndo() && listener.depth == 0,
                "One undo during a pending card wheel burst must restore its complete starting value");
            requireCard(fixture.processor->history.redo()
                && std::abs(fixture.value(bases[static_cast<size_t>(field)]) - expected) < (field == 0 ? 0.01 : 0.001),
                "One redo must restore the complete card wheel burst");
        }
    for (const bool fine : { false, true })
    {
        CardFixture fixture;
        fixture.parameter("gain").setValueNotifyingHost(fixture.parameter("gain").convertTo0to1(6.0f));
        fixture.select(0);
        auto& gain = fixture.field("Info gain");
        const auto start = gain.getLocalBounds().toFloat().getCentre();
        const auto finish = start.translated(0.0f, -32.0f);
        const auto modifiers = fine ? juce::ModifierKeys::shiftModifier : 0;
        gain.mouseDown(cardMouseEvent(gain, start, start, modifiers));
        gain.mouseDrag(cardMouseEvent(gain, finish, start, modifiers, true));
        gain.mouseUp(cardMouseEvent(gain, finish, start, modifiers, true));
        requireCard(std::abs(fixture.value("gain") - (fine ? 6.16f : 7.38f)) < 0.001f,
            "A 32-logical-pixel gain-card drag must produce its calibrated coarse or fine increment");
        requireCard(fixture.processor->history.undo() && std::abs(fixture.value("gain") - 6.0f) < 0.001f,
            "The calibrated card gain drag must remain one undo step");
    }
    std::cout << "PASS calibrated card field wheel/drag sensitivity, stationary target isolation and undo\n";
}

void testCardWheelBoundaries()
{
    CardFixture fixture;
    fixture.processor->history.clear();
    auto wheelField = [&](const char* name, int count)
    {
        auto& field = fixture.field(name);
        const auto point = field.getLocalBounds().toFloat().getCentre();
        juce::MouseWheelDetails wheel {};
        wheel.deltaY = 120.0f / 512.0f;
        for (int detent = 0; detent < count; ++detent)
            field.mouseWheelMove(cardMouseEvent(field, point, point), wheel);
    };
    CardGestureListener gainListener(fixture.parameter("gain"));
    CardGestureListener qualityListener(fixture.parameter("q"));
    const auto initialGain = fixture.value("gain");
    const auto initialQuality = fixture.value("q");
    wheelField("Info gain", 3);
    const auto gainAfter = fixture.value("gain");
    wheelField("Info Q", 3);
    requireCard(gainListener.depth == 0 && qualityListener.depth == 1,
        "Switching card fields must close the old wheel gesture before beginning the next");
    requireCard(fixture.processor->history.undo() && fixture.value("q") == initialQuality && fixture.value("gain") == gainAfter,
        "Different card fields must have independent wheel-burst undo steps");
    requireCard(fixture.processor->history.undo() && fixture.value("gain") == initialGain,
        "Second undo must restore the earlier field burst");
    fixture.select(0);
    wheelField("Info gain", 3);
    const auto idleDeadline = juce::Time::getMillisecondCounterHiRes() + 1500.0;
    while (gainListener.depth != 0 && juce::Time::getMillisecondCounterHiRes() < idleDeadline)
    {
        drainCardCallbacks();
        juce::Timer::callPendingTimersSynchronously();
        juce::Thread::sleep(5);
    }
    requireCard(gainListener.depth == 0, "A card wheel burst must close after 500 ms idle without another input");
    wheelField("Info gain", 3);
    requireCard(fixture.processor->history.undo() && std::abs(fixture.value("gain") - gainAfter) < 0.001f,
        "Wheel bursts separated by idle must remain separate undo steps");
    fixture.select(0);
    wheelField("Info gain", 3);
    const auto beforeNode = fixture.value("gain");
    const auto node = fixture.point(fixture.value("freq"), beforeNode);
    const auto destination = node.translated(0, -10);
    fixture.graph->mouseDown(cardMouseEvent(*fixture.graph, node, node));
    requireCard(gainListener.depth == 0, "A node press must flush a pending card wheel gesture");
    fixture.graph->mouseDrag(cardMouseEvent(*fixture.graph, destination, node, 0, true));
    fixture.graph->mouseUp(cardMouseEvent(*fixture.graph, destination, node, 0, true));
    requireCard(fixture.processor->history.undo() && std::abs(fixture.value("gain") - beforeNode) < 0.001f,
        "A following node drag must undo independently of the card burst");
    fixture.select(0);
    juce::MemoryBlock state;
    fixture.processor->getStateInformation(state);
    const auto restoredGain = fixture.value("gain");
    wheelField("Info gain", 3);
    fixture.processor->setStateInformation(state.getData(), static_cast<int>(state.getSize()));
    requireCard(gainListener.depth == 0 && !fixture.processor->history.canUndo(),
        "State restore must invalidate a pending field wheel gesture immediately");
    wheelField("Info gain", 1);
    requireCard(std::abs(fixture.value("gain") - restoredGain - 0.15f) < 0.001f,
        "The first wheel after state restore must start at the restored parameter, not a stale slider");
    fixture.editor.reset();
    requireCard(gainListener.depth == 0 && qualityListener.depth == 0,
        "Editor close must finish every pending field wheel gesture exactly once");
    requireCard(fixture.processor->history.undo() && fixture.value("gain") == restoredGain,
        "Closing the editor must retain the completed burst as one undo step");
    std::cout << "PASS card wheel field/idle/node/restore/close boundaries\n";
}

void testCardWheelNoOpAndGroupedSelection()
{
    CardFixture fixture;
    fixture.add(3000.0f, -3.0f);
    fixture.select(0, juce::ModifierKeys::commandModifier);
    fixture.processor->history.clear();
    CardGestureListener first(fixture.parameter("gain", 0));
    CardGestureListener second(fixture.parameter("gain", 1));
    auto& field = fixture.field("Info gain");
    const auto point = field.getLocalBounds().toFloat().getCentre();
    juce::MouseWheelDetails wheel {};
    field.mouseWheelMove(cardMouseEvent(field, point, point), wheel);
    requireCard(first.begins == 0 && second.begins == 0 && !fixture.processor->history.canUndo(),
        "Zero-delta card wheel events must not open gestures or create undo");
    const auto beforeFirst = fixture.value("gain", 0), beforeSecond = fixture.value("gain", 1);
    wheel.deltaY = 120.0f / 512.0f;
    for (int detent = 0; detent < 3; ++detent) field.mouseWheelMove(cardMouseEvent(field, point, point), wheel);
    requireCard(std::abs(fixture.value("gain", 0) - beforeFirst - 0.45f) < 0.001f
        && std::abs(fixture.value("gain", 1) - beforeSecond - 0.45f) < 0.001f
        && first.depth == 1 && second.depth == 1,
        "A grouped card wheel burst must keep one additive gesture for every selected band");
    requireCard(fixture.processor->history.undo() && fixture.value("gain", 0) == beforeFirst
        && fixture.value("gain", 1) == beforeSecond && !fixture.processor->history.canUndo(),
        "One grouped wheel undo must restore both selected bands");
    fixture.select(0);
    fixture.parameter("gain").setValueNotifyingHost(fixture.parameter("gain").convertTo0to1(30.0f));
    fixture.open("Info gain");
    fixture.text().keyPressed(juce::KeyPress(juce::KeyPress::escapeKey));
    fixture.processor->history.clear();
    const auto atLimit = fixture.value("gain");
    field.mouseWheelMove(cardMouseEvent(field, point, point), wheel);
    fixture.processor->history.flushPendingGesture();
    requireCard(fixture.value("gain") == atLimit && first.depth == 0 && !fixture.processor->history.canUndo(),
        "A clamped wheel burst must close cleanly without an empty undo transaction");
    std::cout << "PASS card wheel zero/clamped no-ops and grouped selection undo\n";
}
}

namespace
{
void testCardFourRowLayout()
{
    CardFixture fixture;
    auto* card = findCardComponent<juce::Component>(*fixture.editor,
        [](const auto& component) { return component.getName() == "Band info card"; });
    auto* note = findCardComponent<juce::Label>(*fixture.editor,
        [](const auto& component) { return component.getName() == "Info note"; });
    auto* gain = findCardComponent<juce::Component>(*fixture.editor,
        [](const auto& component) { return component.getName() == "Info gain"; });
    requireCard(card && note && gain, "Card layout must provide separate pitch and gain components");
    for (const int shape : { 0, 2, 4, 5, 6, 9, 1, 3 })
    {
        auto& parameter = fixture.parameter("filter_type");
        parameter.setValueNotifyingHost(parameter.convertTo0to1(static_cast<float>(shape)));
        drainCardCallbacks();
        const auto anchor = fixture.point(fixture.value("freq"),
            adiq::nodeDisplayGain(shape, fixture.value("gain"), fixture.value("q"), 12.0f));
        fixture.graph->mouseMove(cardMouseEvent(*fixture.graph, anchor, anchor));
        const bool gainShape = shape == 0 || shape == 1 || shape == 3;
        requireCard(gain->isVisible() == gainShape, "Gainless shapes must not show a disabled gain readout");
        auto& frequency = fixture.field("Info frequency");
        auto& quality = fixture.field("Info Q");
        auto& slope = fixture.button("Info slope");
        requireCard(note->getText() == adiq::pitchText(fixture.value("freq")), "Pitch must occupy its own exact note/cents row");
        requireCard(frequency.getBottom() <= note->getY() && note->getBottom() <= quality.getY(),
            "Frequency, note and Q must occupy distinct compact rows");
        requireCard(frequency.getRight() <= fixture.button("Info solo").getX(), "Frequency entry must not overlap header buttons");
        requireCard(card->getWidth() == 174 && card->getHeight() == 76, "Readout must retain its compact four-row footprint");
        if (shape == 2 || shape == 4)
        {
            requireCard(slope.isVisible() && quality.getBottom() <= slope.getY(), "Cut card must order frequency, note, Q, slope");
            requireCard(slope.getButtonText() == "12 dB/oct", "Whole-number slopes must not add unnecessary decimal text");
        }
        else requireCard(!slope.isVisible(), "Slope shortcut belongs only to cut cards");
    }
    std::cout << "PASS four-row card, separate notes, compact controls and no irrelevant gain row\n";
}

void testCardExtendedHoldAndFade()
{
    requireCard(adiq::nodeReadoutHoldMilliseconds == 3220.0, "Card hold must add exactly three seconds to the previous 220 ms");
    requireCard(adiq::nodeReadoutOpacity(3220.0, 3220.0) == 1.0f
        && std::abs(adiq::nodeReadoutOpacity(3310.0, 3220.0) - 0.5f) < 0.0001f
        && adiq::nodeReadoutOpacity(3400.0, 3220.0) == 0.0f,
        "Card fade must begin only after the hold and complete in 180 ms");
    requireCard(adiq::cardWheelIdleMilliseconds == 500, "Card wheel coalescing must use its own 500 ms timeout");
    CardFixture fixture;
    auto* card = findCardComponent<juce::Component>(*fixture.editor,
        [](const auto& component) { return component.getName() == "Band info card"; });
    requireCard(card && card->isVisible() && fixture.editor->getPeer() == nullptr, "Hold fixture must be visible without a native peer");
    // The card reads the same wall clock as this test. Every check is placed by timestamps taken around each
    // pump of the message loop, never by a fixed number of turns, so a slow or busy machine only delays a check.
    const auto nowMs = [] { return juce::Time::getMillisecondCounterHiRes(); };
    const auto pump = [] { drainCardCallbacks(); juce::Timer::callPendingTimersSynchronously(); };
    constexpr double lateInHold = 3000.0, timerPeriod = 1000.0 / 30.0;
    double armedTo = 0.0;
    bool checkedHold = false;
    for (int attempt = 0; attempt < 5 && !checkedHold; ++attempt)
    {
        const auto armedFrom = nowMs();
        card->mouseExit(cardMouseEvent(*card, { -50, -50 }, { -50, -50 }));
        fixture.graph->mouseMove(cardMouseEvent(*fixture.graph, { 0, 0 }, { 0, 0 }));
        armedTo = nowMs();
        requireCard(card->isVisible() && card->getAlpha() == 1.0f, "Leaving the node must keep the readout fully visible");
        // The hold began between armedFrom and armedTo, so it cannot end before armedFrom + hold.
        const auto holdEndsNoEarlierThan = armedFrom + adiq::nodeReadoutHoldMilliseconds;
        // Idle pumps stop one timer period before the late sample point, so the editor timer is due there; each
        // pump that ends inside the hold must still show the card fully opaque.
        double longestPump = 0.0;
        for (;;)
        {
            const auto before = nowMs();
            if (before + longestPump + timerPeriod + 5.0 >= armedTo + lateInHold) break;
            pump();
            const auto after = nowMs();
            longestPump = std::max(longestPump, after - before);
            if (after < holdEndsNoEarlierThan)
                requireCard(card->isVisible() && card->getAlpha() == 1.0f, "Readout must remain fully visible for the extra three seconds");
            juce::Thread::sleep(5);
        }
        // The late sample runs only the due timer, which updates the card at once, not the bounded dispatch loop.
        while (nowMs() < armedTo + lateInHold) juce::Thread::sleep(1);
        juce::Timer::callPendingTimersSynchronously();
        // A stall that pushed the late sample past the hold leaves it unproven; arm the card again and retry.
        if (nowMs() < holdEndsNoEarlierThan)
        {
            requireCard(card->isVisible() && card->getAlpha() == 1.0f, "Readout must remain fully visible for the extra three seconds");
            checkedHold = true;
        }
    }
    requireCard(checkedHold, "Readout hold could not be sampled late in the hold within five attempts");
    // The fade ends by armedTo + hold + fade. The editor timer may run late on a busy machine, so the card is given
    // a generous bound to disappear; once hidden it must stay hidden for ten more timer periods while idle.
    const auto hiddenBy = armedTo + adiq::nodeReadoutHoldMilliseconds + adiq::nodeReadoutFadeMilliseconds + 2000.0;
    while (card->isVisible() && nowMs() < hiddenBy) { pump(); juce::Thread::sleep(5); }
    requireCard(!card->isVisible(), "Idle selected card must fade out without repeatedly reopening");
    const auto watchUntil = nowMs() + 10.0 * timerPeriod;
    for (int hiddenPumps = 0; hiddenPumps < 3 || nowMs() < watchUntil; ++hiddenPumps)
    {
        pump();
        requireCard(!card->isVisible(), "Idle selected card must fade out without repeatedly reopening");
        juce::Thread::sleep(5);
    }
    const auto anchor = fixture.point(fixture.value("freq"), fixture.value("gain"));
    fixture.graph->mouseMove(cardMouseEvent(*fixture.graph, anchor, anchor));
    requireCard(card->isVisible() && card->getAlpha() == 1.0f, "Reentering the node must restore full card opacity immediately");
    std::cout << "PASS extra three-second readout hold, bounded fade and reentry without a native peer\n";
}

void testCardWheelThenPanelSelection()
{
    CardFixture fixture;
    fixture.add(2000.0f, 5.0f);
    fixture.select(0);
    auto& gain = fixture.field("Info gain");
    const auto point = gain.getLocalBounds().toFloat().getCentre();
    juce::MouseWheelDetails wheel {};
    wheel.deltaY = 120.0f / 512.0f;
    gain.mouseWheelMove(cardMouseEvent(gain, point, point), wheel);
    fixture.graph->mouseExit(cardMouseEvent(*fixture.graph, { 0, 0 }, { 0, 0 }));
    auto* next = findCardComponent<juce::TextButton>(*fixture.editor,
        [](const auto& component) { return component.getButtonText() == ">"; });
    requireCard(next && next->onClick, "Band panel must provide its next-band control");
    next->onClick();
    const auto previousGain = fixture.value("gain", 0);
    fixture.open("Info gain");
    fixture.enter("7 dB");
    requireCard(fixture.value("gain", 0) == previousGain && std::abs(fixture.value("gain", 1) - 7.0f) < 0.0001f,
        "Panel selection must replace an old wheel-pinned card rather than silently editing the old band");
    std::cout << "PASS card wheel followed immediately by panel selection edits the newly selected band\n";
}
}

void runADIQInfoCardTests()
{
    testCardKeyboardFocusIndication();
    testCardHistoryDuringUnchangedInteractions();
    testCardPreferredSideClearance();
    testCardDraftHistoryCommands();
    testHeaderMouseFocusPolicy();
    testMovedCardFrequencyAndQualityEntry();
    testCardTextEditing();
    testCardFriendlyEntryPrecision();
    testCardSelectionDragAndButtons();
    testCardInvalidFocusLoss();
    testCardRejectedEntryCorrection();
    testCardRejectedEntryRestoreAndClose();
    testCardClosedEntryReturnRouting();
    testCardRestoreAndTeardown();
    testCardAvoidsGainContour();
    testCardHoverAndWheelRetention();
    testCardFieldSensitivityAndWheelIsolation();
    testCardWheelBoundaries();
    testCardWheelNoOpAndGroupedSelection();
    testCardFourRowLayout();
    testCardExtendedHoldAndFade();
    testCardWheelThenPanelSelection();
}
