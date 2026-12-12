#include "PluginProcessor.h"
#include "PluginEditor.h"
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <typeinfo>

#if JUCE_WINDOWS && !JUCE_MODAL_LOOPS_PERMITTED
 #ifndef NOMINMAX
  #define NOMINMAX
 #endif
 #ifndef WIN32_LEAN_AND_MEAN
  #define WIN32_LEAN_AND_MEAN
 #endif
 #include <windows.h>
#endif

namespace
{
struct AsyncDispatchUnavailable {};

void check(bool condition, const char* message)
{
    if (!condition) throw std::runtime_error(message);
}

#if JUCE_WINDOWS || JUCE_MODAL_LOOPS_PERMITTED
bool dispatchUntil(const std::function<bool()>& complete)
{
    const auto deadline = juce::Time::getMillisecondCounterHiRes() + 2000.0;
    while (!complete() && juce::Time::getMillisecondCounterHiRes() < deadline)
    {
       #if JUCE_MODAL_LOOPS_PERMITTED
        if (!juce::MessageManager::getInstance()->runDispatchLoopUntil(1)) return false;
       #else
        // Dispatch the headless process's messages without stopping JUCE's global queue.
        MSG message{};
        if (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE))
        {
            if (message.message == WM_QUIT)
            {
                PostQuitMessage(static_cast<int>(message.wParam));
                return false;
            }
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        else juce::Thread::sleep(1);
       #endif
    }
    return complete();
}
#endif

juce::Slider& sliderFor(juce::Component& editor, const char* identifier)
{
    auto* control = editor.findChildWithID(identifier);
    check(control != nullptr, "Numeric control exists");
    for (auto* child : control->getChildren())
        if (auto* slider = dynamic_cast<juce::Slider*>(child)) return *slider;
    throw std::runtime_error("Numeric slider exists");
}

juce::Label& fieldFor(juce::Slider& slider)
{
    for (auto* child : slider.getChildren())
        if (auto* field = dynamic_cast<juce::Label*>(child)) return *field;
    throw std::runtime_error("Numeric field exists");
}

juce::MouseEvent pointerEvent(juce::Component& component, int clicks = 1)
{
    const auto now = juce::Time::getCurrentTime();
    const juce::Point<float> point{12.0f, 10.0f};
    return {juce::Desktop::getInstance().getMainMouseSource(), point, {}, 1, 0, 0, 0, 0,
        &component, &component, now, point, now, clicks, false};
}

void detent(juce::Slider& slider)
{
    juce::MouseWheelDetails wheel{};
    wheel.deltaY = 120.0f / 512.0f;
    slider.mouseWheelMove(pointerEvent(slider), wheel);
}

struct HostGestureLog final : juce::AudioProcessorParameter::Listener
{
    explicit HostGestureLog(juce::RangedAudioParameter& value) : parameter(value) { parameter.addListener(this); }
    ~HostGestureLog() override { parameter.removeListener(this); }
    void parameterValueChanged(int, float) override {}
    void parameterGestureChanged(int, bool starts) override
    {
        if (inSetState) { ++suppressed; return; }
        events += starts ? "B" : "E";
    }
    juce::RangedAudioParameter& parameter;
    juce::String events;
    bool inSetState = false;
    int suppressed = 0;
};

juce::String stateOf(ADILAudioProcessor& processor)
{
    juce::MemoryBlock state;
    processor.getStateInformation(state);
    return juce::String::fromUTF8(static_cast<const char*>(state.getData()), static_cast<int>(state.getSize()));
}

void numericFieldConstruction()
{
    auto owner = std::make_unique<ADILAudioProcessor>();
    auto& processor = *owner;
    ADILAudioProcessorEditor editor(processor);
    auto& slider = sliderFor(editor, "attack");
    std::unique_ptr<juce::Label> expected(editor.getLookAndFeel().createSliderTextBox(slider));
    const auto& expectedField = *expected;
    auto& field = fieldFor(slider);
    check(typeid(field) == typeid(expectedField), "Constructed numeric field must use the editor's custom label type");
    HostGestureLog host(processor.parameter(adil::attack));
    detent(slider);
    field.showEditor();
    check(host.events == "BE", "Opening the rebuilt numeric field must finish its wheel gesture");
    auto* text = field.getCurrentTextEditor();
    check(text != nullptr, "Numeric field creates an editor");
    text->setText("437.5 ms");
    text->setHighlightedRegion({4, 5});
    text->mouseDoubleClick(pointerEvent(*text, 2));
    check(text->getHighlightedRegion() == juce::Range<int>(0, text->getTotalNumChars()),
          "Double-click in the actual numeric editor selects number and unit");
    field.hideEditor(true);
    editor.sendLookAndFeelChange();
    detent(slider);
    fieldFor(slider).showEditor();
    check(host.events == "BEBE", "Replacing a numeric field must retain its gesture-close hook");
    fieldFor(slider).hideEditor(true);
}

void segmentedChoices()
{
    auto processor = std::make_unique<ADILAudioProcessor>();
    ADILAudioProcessorEditor editor(*processor);
    auto* panel = editor.findChildWithID("outputPanel");
    auto* opener = dynamic_cast<juce::Button*>(editor.findChildWithID("outputOptions"));
    check(panel && opener && !panel->isVisible(), "Output options start folded");
    opener->onClick();
    check(panel->isVisible(), "Output options open from the footer");
    for (const auto index : {adil::oversampling, adil::dither, adil::noiseShape})
    {
        auto& parameter = dynamic_cast<juce::AudioParameterChoice&>(processor->parameter(index));
        auto& parent = index == adil::oversampling ? static_cast<juce::Component&>(editor) : *panel;
        auto* field = parent.findChildWithID(adil::parameterIds[static_cast<size_t>(index)]);
        check(field, "Segmented parameter exists at its control surface");
        std::vector<juce::TextButton*> buttons;
        for (auto* child : field->getChildren())
            if (auto* button = dynamic_cast<juce::TextButton*>(child)) buttons.push_back(button);
        const auto count = static_cast<int>(buttons.size());
        check(count == parameter.choices.size(), "All values of the host parameter have a segment");
        const auto initial = parameter.getIndex();
        HostGestureLog host(parameter);
        for (int offset = 1; offset <= count; ++offset)
        {
            const auto position = (initial + offset) % count;
            auto& button = *buttons[static_cast<size_t>(position)];
            const auto previous = parameter.getIndex();
            check(button.getTitle().contains(parameter.choices[position]), "Segment accessibility retains the full choice label");
            check(field->getLocalBounds().contains(button.getBounds()) && button.getWidth() > 0, "Each choice fits its row");
            host.events.clear();
            button.onClick();
            check(parameter.getIndex() == position && host.events == "BE", "Choosing a segment commits exactly one host gesture");
            for (int j = 0; j < count; ++j)
                check(buttons[static_cast<size_t>(j)]->getToggleState() == (j == position), "Exactly the selected segment is lit");
            button.onClick();
            check(host.events == "BE", "Re-selecting the active segment adds no host gesture");
            check(processor->history.undo() && parameter.getIndex() == previous, "One Undo restores the previous segment");
            check(processor->history.redo() && parameter.getIndex() == position, "One Redo restores the selected segment");
        }
    }
    opener->onClick();
    check(!panel->isVisible(), "Footer folds its open panel");
}

void effectivePlaybackCaption()
{
    auto processor = std::make_unique<ADILAudioProcessor>();
    auto checkCaption = [&](const juce::String& text)
    {
        ADILAudioProcessorEditor editor(*processor);
        auto* selector = editor.findChildWithID("oversampling");
        check(selector != nullptr, "Oversampling selector exists");
        for (auto* child : selector->getChildren())
            if (const auto* caption = dynamic_cast<juce::Label*>(child))
            {
                check(caption->getText() == text, "Oversampling caption describes the applied engine");
                return;
            }
        throw std::runtime_error("Oversampling caption is missing");
    };
    processor->parameter(adil::oversampling).setValueNotifyingHost(1.f);
    checkCaption("OVERSAMPLING");
    processor->setPlaybackBudgetEnabled(true);
    checkCaption("OVERSAMPLING / AUTO");
    processor->prepareToPlay(96000.0, 256);
    checkCaption("OVERSAMPLING / AUTO 8x");
    processor->parameter(adil::exportOversampling).setValueNotifyingHost(1.f);
    processor->setNonRealtime(true);
    checkCaption("OVERSAMPLING / EXPORT 32x");
    processor->setNonRealtime(false);
    checkCaption("OVERSAMPLING / AUTO 8x");
    processor->releaseResources();
    checkCaption("OVERSAMPLING / AUTO");
}
void responsiveDisplayControls()
{
    auto processor = std::make_unique<ADILAudioProcessor>();
    ADILAudioProcessorEditor editor(*processor);
    auto* display = editor.findChildWithID("historyDisplay");
    check(display, "History is present in the main view");
    auto* target = display->findChildWithID("loudnessTarget");
    auto* range = display->findChildWithID("loudnessRange");
    auto* time = display->findChildWithID("loudnessTime");
    check(target && range && time && !target->isVisible() && !time->isVisible() && !range->isVisible(),
          "The default level scale leaves the loudness panel hidden");
    for (bool advanced : {true, false})
    {
        processor->history.setValue(processor->parameter(adil::advanced), advanced ? 1.f : 0.f);
        for (const auto size : {juce::Point<int>{1100,720}, {1800,1100}, {850,540}})
        {
            editor.setSize(size.x, size.y);
            editor.resized();
            auto& slider = sliderFor(editor, "inputGain");
            auto& valueBox = fieldFor(slider);
            auto layout = editor.getLookAndFeel().getSliderLayout(slider);
            check(layout.textBoxBounds == valueBox.getBounds(), "Numeric gain editor tracks its rendered value");
            if (size.y >= 720 || !advanced)
                check(layout.sliderBounds.contains(valueBox.getBounds()), "Full-size gain ring encloses its typed value");
            else
                check(layout.sliderBounds.getBottom() <= valueBox.getY(), "Compact gain preserves an editable readout below the ring");
            for (int scale = 0; scale < 7; ++scale)
            {
                processor->history.setValue(processor->parameter(adil::visualizationScale), static_cast<float>(scale));
                display->resized();
                const bool loudness = scale == 6;
                check(range->isVisible() == loudness && target->isVisible() == loudness && time->isVisible() == loudness,
                      "Only the loudness scale exposes its three settings");
                if (!loudness) continue;
                for (auto* child : display->getChildren())
                    check(display->getLocalBounds().contains(child->getBounds()), "Loudness controls fit the available display");
                check(range->getBottom() < target->getY() && target->getBottom() < time->getY(),
                      "Target and time menus remain separate at every supported size");
            }
        }
    }
}

void popupMenuRows()
{
    auto processor = std::make_unique<ADILAudioProcessor>();
    ADILAudioProcessorEditor editor(*processor);
    auto& theme = editor.getLookAndFeel();
    int rowWidth = 0, rowHeight = 0;
    theme.getIdealPopupMenuItemSize("32x oversampling on offline export", false, 0, rowWidth, rowHeight);
    check(rowHeight == 23 && rowWidth > 150, "The export option fits its menu row");
    for (bool selected : {false, true})
    {
        // Exercise the menu painter directly. No popup peer or host window is required.
        juce::Image row(juce::Image::RGB, rowWidth, rowHeight, true, juce::SoftwareImageType());
        {
            juce::Graphics graphics(row);
            theme.drawPopupMenuBackground(graphics, rowWidth, rowHeight);
            theme.drawPopupMenuItem(graphics, row.getBounds(), false, true, false, selected, false,
                                    "32x oversampling on offline export", {}, nullptr, nullptr);
        }
        int litPixels = 0;
        for (int y = 0; y < rowHeight; ++y)
            for (int x = 0; x < 18; ++x)
            {
                const auto colour = row.getPixelAt(x, y);
                if (colour.getRed() > 190 && colour.getGreen() > 95 && colour.getBlue() < 92) ++litPixels;
            }
        check(selected ? litPixels >= 5 : litPixels == 0, "Only a selected menu choice draws the orange check");
    }
}

void comparisonTransactions()
{
    for (const auto locked : {false, true})
    {
        auto owner = std::make_unique<ADILAudioProcessor>();
        auto& processor = *owner;
        processor.history.setValue(processor.parameter(adil::outputLock), locked ? 1.0f : 0.0f);
        processor.history.setValue(processor.parameter(adil::attack), 310.0f);
        processor.history.setValue(processor.parameter(adil::gain), 4.0f);
        processor.copyComparison();
        processor.history.setValue(processor.parameter(adil::attack), 520.0f);
        processor.history.setValue(processor.parameter(adil::gain), 9.0f);
        const auto before = stateOf(processor);
        processor.selectComparison(true);
        const auto after = stateOf(processor);
        check(processor.secondComparisonSelected(), "Comparison selection changes bank");
        check(processor.history.undo(), "Comparison selection is undoable");
        check(stateOf(processor) == before, "Comparison Undo restores values, both snapshots, and bank selection");
        check(processor.history.redo() && stateOf(processor) == after,
              "Comparison Redo restores values, both snapshots, and bank selection");
        check(processor.history.undo(), "Comparison can be undone again");
        processor.selectComparison(true);
        check(stateOf(processor) == after, "Switch after Undo must not overwrite the destination bank");
        processor.selectComparison(false);
        check(std::abs(processor.value(adil::attack) - 520.0f) < 0.002f, "Leaving bank retains its current settings");
        check(std::abs(processor.value(adil::gain) - 9.0f) < 0.002f, "Output lock scope survives comparison history");
    }
    auto identicalOwner = std::make_unique<ADILAudioProcessor>();
    auto& identical = *identicalOwner;
    identical.selectComparison(true);
    check(identical.history.undo() && !identical.secondComparisonSelected(), "An identical-value bank switch still has transactional history");
}

void restoreGestureBoundary()
{
    auto owner = std::make_unique<ADILAudioProcessor>();
    auto& processor = *owner;
    auto& parameter = processor.parameter(adil::gain);
    processor.history.setValue(parameter, 4.0f);
    juce::MemoryBlock state;
    processor.getStateInformation(state);
    processor.history.setValue(parameter, 9.0f);
    ADILAudioProcessorEditor editor(processor);
    auto& slider = sliderFor(editor, "inputGain");
    HostGestureLog host(parameter);
    detent(slider);
    check(host.events == "B", "Wheel starts a live host edit");
    host.inSetState = true;
    processor.setStateInformation(state.getData(), static_cast<int>(state.getSize()));
    host.inSetState = false;
    check(host.suppressed == 0 && host.events == "B", "Restore defers host end until the wrapper leaves setState");
    check(!processor.history.canUndo(), "Restore invalidates old wheel history immediately");
    detent(slider);
    check(host.events == "BEB", "Queued host end precedes the next host begin");
    check(std::abs(processor.value(adil::gain) - 4.06f) < 0.002f, "First wheel after restore starts at the restored value without acceleration");
    processor.history.flushPendingGesture();
    check(host.events == "BEBE", "Each post-restore gesture closes exactly once");
    check(processor.history.undo(), "New post-restore wheel is undoable");
    check(std::abs(processor.value(adil::gain) - 4.0f) < 0.002f && !processor.history.canUndo(),
          "Post-restore Undo returns only to the restored value");
}

void automationRebasesWheel()
{
    auto owner = std::make_unique<ADILAudioProcessor>();
    auto& processor = *owner;
    auto& parameter = processor.parameter(adil::gain);
    processor.history.setValue(parameter, 9.0f);
    ADILAudioProcessorEditor editor(processor);
    auto& slider = sliderFor(editor, "inputGain");
    HostGestureLog host(parameter);
    detent(slider);
    parameter.setValueNotifyingHost(parameter.convertTo0to1(4.0f));
    detent(slider);
    check(std::abs(processor.value(adil::gain) - 4.06f) < 0.002f, "External write rebases the next wheel detent and resets acceleration");
    check(host.events == "BEB", "External write splits wheel gestures");
    processor.history.flushPendingGesture();
    check(host.events == "BEBE", "Split wheel gestures remain balanced");
    check(processor.history.undo(), "Post-automation wheel is undoable");
    check(std::abs(processor.value(adil::gain) - 4.0f) < 0.002f, "Undo preserves the external automation value");
}

void displayZeroNormalization()
{
    for (const auto decimals : {1, 2, 3})
    {
        const auto step = std::pow(10.0, -decimals);
        for (const auto input : {-0.0, -0.49 * step, 0.49 * step})
        {
            const auto rounded = adil::roundedDisplayValue(input, decimals);
            check(rounded == 0.0 && !std::signbit(rounded), "Readout rounding clears the sign of displayed zero");
            check(!juce::String(rounded, decimals).startsWithChar('-'), "Zero text never has a minus sign");
        }
        check(juce::String(adil::roundedDisplayValue(-0.51 * step, decimals), decimals).startsWithChar('-'),
              "Readout rounding retains a visible negative value");
    }
    auto owner = std::make_unique<ADILAudioProcessor>();
    check(owner->parameter(adil::gain).getText(0.0f, 32) == "0.00", "Gain zero retains its decimal precision");
    check(owner->parameter(adil::output).getText(1.0f, 32) == "0.00", "Output zero retains its decimal precision");
}

void deferredRestoreLifetime()
{
   #if !JUCE_WINDOWS && !JUCE_MODAL_LOOPS_PERMITTED
    throw AsyncDispatchUnavailable{};
   #else
    auto owner = std::make_unique<ADILAudioProcessor>();
    auto& processor = *owner;
    auto& parameter = processor.parameter(adil::gain);
    juce::MemoryBlock state;
    processor.getStateInformation(state);
    HostGestureLog host(parameter);
    auto gesture = processor.history.begin("Gain", {&parameter});
    gesture->setValue(parameter, 3.25f);
    host.inSetState = true;
    processor.setStateInformation(state.getData(), static_cast<int>(state.getSize()));
    processor.setStateInformation(state.getData(), static_cast<int>(state.getSize()));
    host.inSetState = false;
    check(!gesture->isValid() && !gesture->setValue(parameter, 8.0f), "Restore immediately rejects stale gesture writes");
    gesture.reset();
    check(host.suppressed == 0 && host.events == "B", "Repeated restore queues exactly one deferred end");
    {
        auto transient = std::make_unique<ADILAudioProcessor>();
        struct TeardownObserver final : juce::AudioProcessorParameter::Listener
        {
            explicit TeardownObserver(ADILAudioProcessor& value) : owner(value) {}
            void parameterValueChanged(int, float) override {}
            void parameterGestureChanged(int, bool starting) override
            {
                if (starting) return;
                juce::MemoryBlock saved;
                owner.getStateInformation(saved);
                readable = saved.getSize() > 0;
                owner.parameter(adil::gain).removeListener(this);
            }
            ADILAudioProcessor& owner;
            bool readable = false;
        } teardown(*transient);
        transient->parameter(adil::gain).addListener(&teardown);
        auto edit = transient->history.begin("Gain", {&transient->parameter(adil::gain)});
        edit->setValue(transient->parameter(adil::gain), 2.25f);
        transient->setStateInformation(state.getData(), static_cast<int>(state.getSize()));
        edit.reset();
        transient.reset();
        check(teardown.readable, "Teardown closes host gestures while processor state and locks still exist");
    }
    const auto completed = std::make_shared<bool>(false);
    check(juce::MessageManager::callAsync([completed] { *completed = true; }),
          "Headless message queue accepts the completion probe");
    check(dispatchUntil([completed] { return *completed; }), "Deferred completion probe must dispatch before timeout");
    check(host.events == "BE", "Deferred end arrives without another control input and survives other owner destruction");
    const auto subsequent = std::make_shared<bool>(false);
    check(!juce::MessageManager::getInstance()->hasStopMessageBeenSent()
          && juce::MessageManager::callAsync([subsequent] { *subsequent = true; }),
          "The asynchronous test must leave the global queue open for later tests");
    check(dispatchUntil([subsequent] { return *subsequent; }), "Subsequent asynchronous posts must still dispatch");
   #endif
}
}

bool runUiHistoryTests()
{
    bool passed = true;
    for (const auto& [name, test] : std::initializer_list<std::pair<const char*, void(*)()>>{
        {"numeric field construction", numericFieldConstruction}, {"segmented choices", segmentedChoices},
        {"effective playback caption", effectivePlaybackCaption}, {"responsive display controls", responsiveDisplayControls}, {"popup menu rows", popupMenuRows},
        {"comparison transactions", comparisonTransactions},
        {"restore gesture boundary", restoreGestureBoundary}, {"automation wheel rebasing", automationRebasesWheel},
        {"readout zero normalization", displayZeroNormalization}, {"deferred restore lifetime", deferredRestoreLifetime}})
    {
        try { test(); std::cout << "PASS " << name << '\n'; }
        catch (const AsyncDispatchUnavailable&) { std::cout << "SKIP " << name << ": no bounded message pump on this platform\n"; }
        catch (const std::exception& error) { passed = false; std::cerr << "FAIL " << name << ": " << error.what() << '\n'; }
    }
    return passed;
}
