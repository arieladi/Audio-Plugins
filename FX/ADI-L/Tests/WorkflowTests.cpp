#include "PluginProcessor.h"
#include "PluginEditor.h"
#include "ControlInteraction.h"
#include "ExportTests.h"
#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>

void runChannelGroupsTests();
void runDspEngineTests();
void runDspEngineBenchmark();
void runDisplayTelemetryTests();
void runParameterPrecisionTests();
bool runUiHistoryTests();

namespace engineAllocationAudit
{
extern thread_local bool enabled;
extern thread_local std::size_t allocations, deletions;
}

namespace
{
void require(bool condition, const char* message)
{
    if (!condition) throw std::runtime_error(message);
}

void close(float actual, float expected, const char* message)
{
    require(std::abs(actual - expected) < 0.002f, message);
}

struct Listener final : juce::AudioProcessorParameter::Listener
{
    void parameterValueChanged(int, float) override { ++changes; }
    void parameterGestureChanged(int, bool beginning) override { beginning ? ++starts : ++ends; }
    int changes = 0, starts = 0, ends = 0;
};

juce::MouseEvent mouseEvent(juce::Component& component, juce::Point<float> position,
                           juce::Point<float> start, int modifiers, bool dragged)
{
    const auto time = juce::Time::getCurrentTime();
    return {juce::Desktop::getInstance().getMainMouseSource(), position,
        juce::ModifierKeys(modifiers | juce::ModifierKeys::leftButtonModifier), 1, 0, 0, 0, 0,
        &component, &component, time, start, time, 1, dragged};
}

void testHistory()
{
    auto processor = std::make_unique<ADILAudioProcessor>();
    auto& gain = processor->parameter(adil::gain);
    Listener listener;
    gain.addListener(&listener);
    {
        auto gesture = processor->history.begin("Gain", {&gain});
        gesture->setValue(gain, 0.0f);
        require(listener.starts == 0, "Unchanged gesture must not touch host");
        gesture->setValue(gain, 3.0f);
        gesture->setValue(gain, 6.0f);
        require(listener.starts == 1 && listener.ends == 0, "One live host gesture");
    }
    require(listener.ends == 1 && processor->history.canUndo(), "Gesture commits one history action");
    processor->history.undo();
    close(processor->value(adil::gain), 0.0f, "Undo restores input gain");
    processor->history.redo();
    close(processor->value(adil::gain), 6.0f, "Redo restores input gain");
    gain.removeListener(&listener);
    std::cout << "PASS lazy host touch and undo/redo\n";
}

void testSettings()
{
    auto processor = std::make_unique<ADILAudioProcessor>();
    auto snapshot = processor->capture();
    snapshot[adil::gain] = 8.0f;
    snapshot[adil::output] = -1.0f;
    snapshot[adil::style] = 7.0f;
    snapshot[adil::transientLink] = 150.0f;
    snapshot[adil::releaseLink] = 50.0f;
    snapshot[adil::oversampling] = 5.0f;
    snapshot[adil::dither] = 4.0f;
    snapshot[adil::truePeak] = 1.0f;
    require(processor->applySnapshot(snapshot, "Controls", false), "Valid settings apply");
    const auto settings = processor->settings();
    require(settings.styleIndex == 7 && settings.oversampling == 32 && settings.ditherBits == 22 && settings.truePeak,
            "Discrete controls map to the engine contract");
    close(settings.inputGainDb, 8.0f, "Gain mapping");
    close(settings.outputGainDb, -1.0f, "Output mapping");
    close(settings.transientLink, 0.75f, "Transient link retains surround domain");
    close(settings.releaseLink, 0.25f, "Release link mapping");
    snapshot[adil::style] = 2.5f;
    require(!processor->applySnapshot(snapshot, "Invalid"), "Fractional discrete parameter rejected");
    snapshot = processor->capture();
    snapshot[adil::gain] = std::numeric_limits<float>::quiet_NaN();
    require(!processor->applySnapshot(snapshot, "Invalid"), "Nonfinite parameter rejected");
    std::cout << "PASS complete settings mapping and snapshot validation\n";
}

void testPresetsAndComparisons()
{
    auto processor = std::make_unique<ADILAudioProcessor>();
    const auto directory = juce::File::getSpecialLocation(juce::File::tempDirectory).getNonexistentChildFile("ADI-L-tests", {}, false);
    require(directory.createDirectory().wasOk(), "Temporary directory created");
    const auto preset = directory.getChildFile("Independent.adi-l");
    processor->history.setValue(processor->parameter(adil::gain), 5.0f);
    processor->history.setValue(processor->parameter(adil::output), -3.0f);
    processor->history.setValue(processor->parameter(adil::attack), 500.0f);
    require(processor->savePreset(preset, "Independent").wasOk(), "Own preset saves");
    processor->history.setValue(processor->parameter(adil::gain), 1.0f);
    processor->history.setValue(processor->parameter(adil::output), -1.0f);
    processor->history.setValue(processor->parameter(adil::attack), 250.0f);
    processor->history.setValue(processor->parameter(adil::truePeak), 0.0f);
    processor->history.setValue(processor->parameter(adil::dcRemoval), 1.0f);
    processor->history.setValue(processor->parameter(adil::unity), 1.0f);
    processor->history.setValue(processor->parameter(adil::outputLock), 1.0f);
    require(processor->loadPreset(preset).wasOk(), "Own preset loads");
    close(processor->value(adil::gain), 1.0f, "Output lock preserves input gain");
    close(processor->value(adil::attack), 500.0f, "Output lock permits envelope recall");
    close(processor->value(adil::truePeak), 0.0f, "Output lock preserves peak mode");
    close(processor->value(adil::dcRemoval), 1.0f, "Output lock preserves DC filter");
    close(processor->value(adil::unity), 1.0f, "Output lock preserves compensation");
    close(processor->value(adil::output), -1.0f, "Output lock preserves output");
    close(processor->value(adil::outputLock), 1.0f, "Output lock survives preset");
    processor->history.undo();
    close(processor->value(adil::gain), 1.0f, "Preset load is one undo action");
    close(processor->value(adil::attack), 250.0f, "Preset undo restores envelope");
    processor->history.setValue(processor->parameter(adil::outputLock), 0.0f);
    processor->copyComparison();
    processor->history.setValue(processor->parameter(adil::gain), 7.0f);
    processor->selectComparison(true);
    close(processor->value(adil::gain), 1.0f, "Copied comparison recalled");
    processor->selectComparison(false);
    close(processor->value(adil::gain), 7.0f, "Previous comparison retained");
    auto invalid = juce::JSON::parse(preset.loadFileAsString());
    invalid["parameters"].getDynamicObject()->setProperty("inputGain", 80.0);
    const auto bad = directory.getChildFile("Invalid.adi-l");
    require(bad.replaceWithText(juce::JSON::toString(invalid)), "Invalid fixture created");
    const auto before = processor->capture();
    require(processor->loadPreset(bad).failed() && before == processor->capture(), "Invalid preset is transactional");
    require(preset.deleteFile() && bad.deleteFile() && directory.deleteFile(), "Temporary files removed");
    std::cout << "PASS own presets, output lock, A/B and transactional rejection\n";
}

void testDisplayStateMigration()
{
    ADILAudioProcessor processor;
    const auto initial = processor.capture();
    require(initial[adil::displayMode] == 0 && initial[adil::visualizationScale] == 2
            && initial[adil::loudnessTime] == 1 && initial[adil::loudnessHeadroom] == 0
            && initial[adil::loudnessRelative] == 0 && initial[adil::loudnessRecording] == 1, "Clean display defaults");
    require(processor.parameter(adil::meterScale).getNormalisableRange().end == 3
            && processor.parameter(adil::meterView).getNormalisableRange().end == 2
            && processor.parameter(adil::displaySpeed).getNormalisableRange().end == 2,
            "Legacy display automation domains are preserved");
    juce::MemoryBlock saved;
    processor.getStateInformation(saved);
    const auto document = juce::JSON::parse(juce::String::fromUTF8(
        static_cast<const char*>(saved.getData()), static_cast<int>(saved.getSize())));
    const auto load = [&](const juce::var& state)
    {
        const auto text = juce::JSON::toString(state);
        processor.setStateInformation(text.toRawUTF8(), static_cast<int>(text.getNumBytesAsUTF8()));
    };
    constexpr std::array<float, 4> expectedScales {2, 1, 0, 2};
    constexpr std::array<float, 3> expectedModes {1, 0, 2};
    for (const auto storedCount : {adil::exportOversampling, adil::displayMode})
        for (int scale = 0; scale < 4; ++scale)
            for (int view = 0; view < 3; ++view)
                for (int speed = 0; speed < 3; ++speed)
                {
                    auto legacy = document.clone();
                    for (auto name : {"parameters", "comparisonA", "comparisonB"})
                    {
                        auto* fields = legacy[name].getDynamicObject();
                        for (int index = storedCount; index < adil::parameterCount; ++index)
                            fields->removeProperty(adil::parameterIds[static_cast<size_t>(index)]);
                        fields->setProperty("meterScale", scale);
                        fields->setProperty("meterView", view);
                        fields->setProperty("displaySpeed", speed);
                        fields->setProperty("inputGain", 7.0);
                        if (storedCount > adil::exportOversampling) fields->setProperty("exportOversampling", 1.0);
                    }
                    load(legacy);
                    const auto current = processor.capture();
                    require(current[adil::visualizationScale] == (view == 2 ? 6 : expectedScales[static_cast<size_t>(scale)])
                            && current[adil::displayMode] == expectedModes[static_cast<size_t>(speed)],
                            "Older display settings migrate to supported scales and modes");
                    require(current[adil::meterScale] == scale && current[adil::meterView] == view
                            && current[adil::displaySpeed] == speed,
                            "Migration preserves old display values");
                    require(current[adil::gain] == 7 && current[adil::exportOversampling]
                            == (storedCount > adil::exportOversampling ? 1 : 0),
                            "Migration preserves audio and export preference");
                    processor.selectComparison(true);
                    require(processor.capture() == current, "Both comparison states migrate consistently");
                }
    auto modern = document.clone();
    for (auto name : {"parameters", "comparisonA", "comparisonB"})
    {
        auto* fields = modern[name].getDynamicObject();
        fields->setProperty("displayMode", 3.0);
        fields->setProperty("visualizationScale", 6.0);
        fields->setProperty("loudnessTime", 2.0);
        fields->setProperty("loudnessHeadroom", 1.0);
        fields->setProperty("loudnessRelative", 1.0);
        fields->setProperty("loudnessRecording", 0.0);
    }
    load(modern);
    const auto expected = processor.capture();
    processor.getStateInformation(saved);
    ADILAudioProcessor restored;
    restored.setStateInformation(saved.getData(), static_cast<int>(saved.getSize()));
    require(restored.capture() == expected, "All appended display preferences round-trip");
    auto malformed = modern.clone();
    malformed["parameters"].getDynamicObject()->removeProperty("loudnessRelative");
    load(malformed);
    require(processor.capture() == expected, "Incomplete current display schema rejected transactionally");
    malformed = modern.clone();
    malformed["comparisonB"].getDynamicObject()->setProperty("visualizationScale", 6.5);
    load(malformed);
    require(processor.capture() == expected, "Invalid comparison display choice rejected transactionally");
    std::cout << "PASS appended display settings, both old schemas, A/B migration, malformed-state rejection\n";
}

void testStateAndMidi()
{
    auto processor = std::make_unique<ADILAudioProcessor>();
    require(processor->armMidiLearn(adil::gain), "MIDI learn armed");
    processor->prepareToPlay(48000.0, 128);
    juce::AudioBuffer<float> audio(2, 128);
    audio.clear();
    juce::MidiBuffer midi;
    midi.addEvent(juce::MidiMessage::controllerEvent(1, 23, 64), 13);
    processor->processBlock(audio, midi);
    require(processor->midiMapping(23) == adil::gain && processor->midiLearnParameter() == -1, "MIDI CC learns and completes");
    close(processor->value(adil::gain), 30.0f * 64.0f / 127.0f, "MIDI CC applies normalized physical value");
    require(midi.isEmpty(), "Effect does not emit MIDI");
    for (int block = 0; block < 100; ++block)
    {
        audio.clear();
        for (int channel = 0; channel < audio.getNumChannels(); ++channel)
            for (int sample = 0; sample < audio.getNumSamples(); ++sample) audio.setSample(channel, sample, 2.0f);
        processor->processBlock(audio, midi);
    }
    processor->reset();
    audio.clear();
    processor->processBlock(audio, midi);
    require(audio.getMagnitude(0, audio.getNumSamples()) == 0.0f, "Host processor reset must clear queued audible history immediately");
    std::array<juce::uint8, 4096> payload{};
    midi.addEvent(juce::MidiMessage::createSysExMessage(payload.data(), static_cast<int>(payload.size())), 0);
    midi.addEvent(juce::MidiMessage::controllerEvent(1, 23, 64), 33);
    engineAllocationAudit::allocations = engineAllocationAudit::deletions = 0;
    engineAllocationAudit::enabled = true;
    processor->processBlock(audio, midi);
    engineAllocationAudit::enabled = false;
    require(engineAllocationAudit::allocations == 0 && engineAllocationAudit::deletions == 0,
            "Processor MIDI filtering must not allocate or free for ignored SysEx");
    processor->editorSize = {1280, 800};
    juce::MemoryBlock state;
    processor->getStateInformation(state);
    auto restored = std::make_unique<ADILAudioProcessor>();
    restored->history.setValue(restored->parameter(adil::gain), 3.0f);
    restored->setStateInformation(state.getData(), static_cast<int>(state.getSize()));
    require(restored->capture() == processor->capture(), "Host state restores all parameters");
    require(restored->midiMapping(23) == adil::gain && restored->editorSize == juce::Point<int>(1280, 800), "State restores mapping and editor size");
    require(!restored->history.canUndo(), "State restore clears stale history");
    const auto before = restored->capture();
    const juce::String invalid{"{\"format\":\"ADI-L-State\",\"version\":1}"};
    restored->setStateInformation(invalid.toRawUTF8(), static_cast<int>(invalid.getNumBytesAsUTF8()));
    require(before == restored->capture(), "Invalid host state leaves all parameters unchanged");
    processor->releaseResources();
    auto layout = processor->getBusesLayout();
    layout.inputBuses.getReference(1) = juce::AudioChannelSet::stereo();
    require(processor->setBusesLayout(layout), "Matching external trigger layout accepted");
    processor->history.setValue(processor->parameter(adil::sidechain), 1.0f);
    processor->prepareToPlay(48000.0, 128);
    juce::AudioBuffer<float> combined(4, 128);
    combined.clear();
    for (int sample = 0; sample < combined.getNumSamples(); ++sample)
    {
        combined.setSample(0, sample, 0.1f);
        combined.setSample(1, sample, -0.1f);
        combined.setSample(2, sample, 0.8f);
        combined.setSample(3, sample, 0.8f);
    }
    processor->processBlock(combined, midi);
    require(std::isfinite(combined.getSample(0, 127)) && combined.getSample(2, 127) == 0.8f,
            "Separate trigger input is consumed without overwriting its bus");
    processor->releaseResources();
    std::cout << "PASS MIDI learn, host state and invalid state rejection\n";
}

void testEditorComponents()
{
    auto processor = std::make_unique<ADILAudioProcessor>();
    processor->editorSize = {1280, 800};
    {
        auto editor = std::make_unique<ADILAudioProcessorEditor>(*processor);
        require(editor->getWidth() == 1280 && editor->getHeight() == 800, "Editor restores saved size");
        require(editor->isResizable(), "Editor supports resizing");
        editor->setSize(850, 540);
        require(processor->editorSize == juce::Point<int>(850, 540), "Resize updates saved size");
        for (const auto* child : editor->getChildren())
            if (child->isVisible()) require(editor->getLocalBounds().contains(child->getBounds()), "Visible controls remain within the editor");
        processor->history.setValue(processor->parameter(adil::gain), 6.0f);
        require(editor->keyPressed(juce::KeyPress('z', juce::ModifierKeys::commandModifier, 0)), "Undo shortcut handled");
        close(processor->value(adil::gain), 0.0f, "Undo shortcut restores gain");
        auto* control = editor->findChildWithID("inputGain");
        require(control != nullptr, "Gain component is discoverable");
        juce::Slider* slider = nullptr;
        for (auto* child : control->getChildren())
            if (auto* candidate = dynamic_cast<juce::Slider*>(child)) slider = candidate;
        require(slider != nullptr, "Gain slider is present");
        processor->history.setValue(processor->parameter(adil::gain), 12.0f);
        slider->setValue(0.4, juce::dontSendNotification);
        const juce::Point<float> start{45.0f, 40.0f}, end{45.0f, 22.0f};
        slider->mouseDown(mouseEvent(*slider, start, start, 0, false));
        slider->mouseDrag(mouseEvent(*slider, end, start, 0, true));
        slider->mouseUp(mouseEvent(*slider, end, start, 0, true));
        close(processor->value(adil::gain), 12.0f + 540.0f / 464.0f, "Normal input drag follows its fader extent");
        processor->history.undo();
        close(processor->value(adil::gain), 12.0f, "One drag is one undo action");
        slider->setValue(0.4, juce::dontSendNotification);
        slider->mouseDown(mouseEvent(*slider, start, start, juce::ModifierKeys::shiftModifier, false));
        slider->mouseDrag(mouseEvent(*slider, end, start, juce::ModifierKeys::shiftModifier, true));
        slider->mouseUp(mouseEvent(*slider, end, start, juce::ModifierKeys::shiftModifier, true));
        const auto fineGain = 12.0f + 540.0f / 46400.0f;
        close(processor->value(adil::gain), fineGain, "Shift input drag is one hundred times finer");
        for (const auto* invalid : {"abc", "nan", "inf", "", "1.2.3", "6 fish", "1e99"})
            close(static_cast<float>(slider->getValueFromText(invalid)), processor->parameter(adil::gain).getValue(), "Malformed text preserves the current value");
        close(static_cast<float>(slider->getValueFromText("+6 dB")), 0.2f, "Typed gain with units parses");
        slider->mouseDown(mouseEvent(*slider, start, start, juce::ModifierKeys::commandModifier, false));
        slider->mouseUp(mouseEvent(*slider, start, start, juce::ModifierKeys::commandModifier, false));
        close(processor->value(adil::gain), 0.0f, "Ctrl-click resets input gain");
        processor->history.undo();
        close(processor->value(adil::gain), fineGain, "Reset is one undo action");
        slider->setValue(processor->parameter(adil::gain).getValue(), juce::dontSendNotification);
        slider->mouseDown(mouseEvent(*slider, start, start, juce::ModifierKeys::altModifier, false));
        slider->mouseDrag(mouseEvent(*slider, end, start, juce::ModifierKeys::altModifier, true));
        slider->mouseUp(mouseEvent(*slider, end, start, juce::ModifierKeys::altModifier, true));
        close(processor->value(adil::gain), fineGain + 540.0f / 464.0f, "Alt-drag changes input gain");
        close(processor->value(adil::output), -540.0f / 464.0f, "Alt-drag compensates output inversely");
        processor->history.undo();
        close(processor->value(adil::gain), fineGain, "Alt-drag undo restores gain");
        close(processor->value(adil::output), 0.0f, "Alt-drag undo restores output");
        slider->mouseDoubleClick(mouseEvent(*slider, start, start, 0, false));
        bool editing = false;
        for (auto* child : slider->getChildren())
            if (auto* field = dynamic_cast<juce::Label*>(child)) editing = editing || field->isBeingEdited();
        require(editing, "Double-click opens numeric entry without resetting the value");
        slider->hideTextBox(true);
        Listener wheelListener;
        processor->parameter(adil::gain).addListener(&wheelListener);
        const auto beforeWheel = processor->value(adil::gain);
        juce::MouseWheelDetails wheel{};
        wheel.deltaY = 120.0f / 512.0f;
        for (int notch = 0; notch < 5; ++notch)
            slider->mouseWheelMove(mouseEvent(*slider, start, start, 0, false), wheel);
        require(wheelListener.starts == 1 && wheelListener.ends == 0, "Wheel burst owns one open host gesture");
        processor->history.flushPendingGesture();
        require(wheelListener.ends == 1, "Wheel flush balances the host gesture");
        processor->history.undo();
        close(processor->value(adil::gain), beforeWheel, "Wheel burst is one undo action");
        processor->parameter(adil::gain).removeListener(&wheelListener);
    }
    auto reopened = std::make_unique<ADILAudioProcessorEditor>(*processor);
    require(reopened->getWidth() == 850 && reopened->getHeight() == 540, "Reopened editor retains new size");
    std::cout << "PASS peerless editor construction, resize, reopen and keyboard history\n";
}

void testWheelRestore()
{
    auto processor = std::make_unique<ADILAudioProcessor>();
    auto& gain = processor->parameter(adil::gain);
    processor->history.setValue(gain, 6.0f);
    juce::MemoryBlock restoredState;
    processor->getStateInformation(restoredState);
    processor->history.setValue(gain, 12.0f);
    auto editor = std::make_unique<ADILAudioProcessorEditor>(*processor);
    auto* control = editor->findChildWithID("inputGain");
    require(control != nullptr, "Restore test gain component exists");
    juce::Slider* slider = nullptr;
    for (auto* child : control->getChildren())
        if (auto* candidate = dynamic_cast<juce::Slider*>(child)) slider = candidate;
    require(slider != nullptr, "Restore test slider exists");
    Listener listener;
    gain.addListener(&listener);
    juce::MouseWheelDetails wheel{};
    wheel.deltaY = 120.0f / 512.0f;
    const juce::Point<float> point{40.0f, 40.0f};
    slider->mouseWheelMove(mouseEvent(*slider, point, point, 0, false), wheel);
    close(processor->value(adil::gain), 12.06f, "Initial wheel applies its isolated step");
    require(listener.starts == 1 && listener.ends == 0, "Wheel before restore has one host touch");
    processor->setStateInformation(restoredState.getData(), static_cast<int>(restoredState.getSize()));
    close(processor->value(adil::gain), 6.0f, "Host restore immediately restores its parameter");
    require(listener.starts == 1 && listener.ends == 0, "Restore defers the preceding host end until outside setState");
    slider->mouseWheelMove(mouseEvent(*slider, point, point, 0, false), wheel);
    close(processor->value(adil::gain), 6.06f, "Wheel after restore rebases and begins a fresh isolated step");
    require(listener.starts == 2 && listener.ends == 1, "Fresh wheel owns a new balanced scope");
    processor->history.flushPendingGesture();
    require(listener.starts == 2 && listener.ends == 2, "Fresh wheel flush ends only its own touch");
    require(processor->history.undo(), "Post-restore wheel is undoable");
    close(processor->value(adil::gain), 6.0f, "Post-restore undo restores the host-restored value");
    require(!processor->history.canUndo(), "Pre-restore wheel cannot leak into restored history");
    require(processor->history.redo(), "Post-restore wheel is redoable");
    close(processor->value(adil::gain), 6.06f, "Post-restore redo restores the fresh wheel result");
    require(listener.starts == listener.ends, "Restore, new wheel, undo and redo preserve host gesture balance");
    gain.removeListener(&listener);
    std::cout << "PASS immediate wheel reuse after host restore, rebasing and balanced host gestures\n";
}

void testWheelAxes()
{
    auto processor = std::make_unique<ADILAudioProcessor>();
    auto editor = std::make_unique<ADILAudioProcessorEditor>(*processor);
    auto* control = editor->findChildWithID("inputGain");
    require(control != nullptr, "Wheel-axis gain component exists");
    juce::Slider* slider = nullptr;
    for (auto* child : control->getChildren())
        if (auto* candidate = dynamic_cast<juce::Slider*>(child)) slider = candidate;
    require(slider != nullptr, "Wheel-axis slider exists");
    const juce::Point<float> point{40.0f, 40.0f};
    for (const auto horizontal : {false, true})
        for (const auto reversed : {false, true})
        {
            auto& gain = processor->parameter(adil::gain);
            processor->history.setValue(gain, 12.0f);
            Listener listener;
            gain.addListener(&listener);
            juce::MouseWheelDetails wheel{};
            (horizontal ? wheel.deltaX : wheel.deltaY) = 120.0f / 512.0f;
            wheel.isReversed = reversed;
            slider->mouseWheelMove(mouseEvent(*slider, point, point, 0, false), wheel);
            const auto direction = (horizontal ? -1.0f : 1.0f) * (reversed ? -1.0f : 1.0f);
            close(processor->value(adil::gain), 12.0f + direction * 0.06f, "Wheel axes and reversal follow physical slider direction");
            processor->history.flushPendingGesture();
            require(listener.starts == 1 && listener.ends == 1, "Each isolated axis event balances one host touch");
            gain.removeListener(&listener);
        }
    std::cout << "PASS horizontal and vertical wheel directions, reversed axes and balanced host gestures\n";
}

void testPresentation()
{
    auto processor = std::make_unique<ADILAudioProcessor>();
    close(processor->value(adil::lookahead), 0.18f, "Startup lookahead");
    close(processor->value(adil::attack), 275.0f, "Startup attack");
    close(processor->value(adil::release), 400.0f, "Startup release");
    close(processor->value(adil::transientLink), 75.0f, "Startup transient link");
    require(processor->value(adil::truePeak) == 0.0f && processor->value(adil::outputLock) == 1.0f,
        "Startup true peak off and output lock enabled");
    auto& attack = processor->parameter(adil::attack);
    close(attack.convertFrom0to1(attack.getDefaultValue()), 250.0f, "Control reset remains separate from startup program");
    require(attack.getText(attack.convertTo0to1(250.0f), 64) == "250.0", "Attack host text has stable precision");
    auto& link = processor->parameter(adil::transientLink);
    require(link.getText(0.75f, 64) == "100.0" && link.getText(1.0f, 64) == "100.0", "Stereo link host text reflects the effective value");
    auto editor = std::make_unique<ADILAudioProcessorEditor>(*processor);
    for (const auto* identifier : {"inputGain", "transientLink", "attack"})
    {
        auto* control = editor->findChildWithID(identifier);
        require(control != nullptr, "Numeric component exists");
        for (auto* child : control->getChildren())
            if (auto* slider = dynamic_cast<juce::Slider*>(child))
            {
                if (juce::String(identifier) == "inputGain")
                    for (const auto* fieldComponent : slider->getChildren())
                        if (const auto* field = dynamic_cast<const juce::Label*>(fieldComponent))
                            require(field->getText() == "0.00 dB", "Fresh input readout is formatted");
                if (juce::String(identifier) == "transientLink")
                {
                    require(slider->getMaximum() == 0.5, "Stereo link control stops at the effective maximum");
                    require(slider->getValueFromText("200 %") == 0.5, "Stereo typed link clamps without changing automation domain");
                }
                if (juce::String(identifier) == "attack")
                {
                    require(slider->getTextFromValue(attack.convertTo0to1(1150.0f)) == "1.150 sec", "Long timing display uses seconds");
                    close(static_cast<float>(slider->getValueFromText("1.150 sec")), attack.convertTo0to1(1150.0f), "Displayed seconds roundtrip");
                }
            }
    }
    require(std::abs(adil::wheelChange(1.0, 500.0, false) - 0.002) < 1.0e-12, "Isolated wheel resolution");
    require(std::abs(adil::wheelChange(1.0, 500.0, false) + 4.0 * adil::wheelChange(1.0, 80.0, false) - 0.052) < 1.0e-12,
        "Wheel acceleration preserves measured burst travel");
    require(adil::wheelChange(-1.0, 80.0, false) == -adil::wheelChange(1.0, 80.0, false), "Wheel direction is symmetric");
    std::cout << "PASS startup settings, compact formatting, effective link range and wheel resolution\n";
}
}

int main(int argumentCount, char* arguments[])
{
    juce::ScopedJuceInitialiser_GUI initialization;
    try
    {
        if (argumentCount == 2 && juce::String(arguments[1]) == "--export")
        {
            exportTests::run();
            return 0;
        }
        if (argumentCount == 2 && juce::String(arguments[1]) == "--ui-history")
            return runUiHistoryTests() ? 0 : 1;
        if (argumentCount == 2 && juce::String(arguments[1]) == "--engine-benchmark")
        {
            runDspEngineBenchmark();
            return 0;
        }
        if (argumentCount == 2 && juce::String(arguments[1]) == "--display-telemetry") { runDisplayTelemetryTests(); return 0; }
        runDisplayTelemetryTests();
        testHistory();
        exportTests::run();
        testSettings();
        testPresetsAndComparisons();
        testStateAndMidi();
        testDisplayStateMigration();
        testEditorComponents();
        testWheelRestore();
        testWheelAxes();
        testPresentation();
        require(runUiHistoryTests(), "UI and history invariants");
        runParameterPrecisionTests();
        runChannelGroupsTests();
        runDspEngineTests();
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << "FAIL " << error.what() << '\n';
        return 1;
    }
}
