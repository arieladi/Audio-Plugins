#include "PluginEditor.h"

#include <cmath>
#include <iostream>
#include <map>
#include <stdexcept>
#include <vector>

namespace
{
void requireEditor(bool condition, const char* message)
{
    if (!condition)
        throw std::runtime_error(message);
}

template <typename ComponentType, typename Predicate>
ComponentType* findComponent(juce::Component& parent, Predicate predicate)
{
    if (auto* candidate = dynamic_cast<ComponentType*>(&parent))
        if (predicate(*candidate))
            return candidate;
    for (auto* child : parent.getChildren())
        if (auto* found = findComponent<ComponentType>(*child, predicate))
            return found;
    return nullptr;
}

juce::TextButton& buttonNamed(juce::Component& editor, const juce::String& text)
{
    auto* button = findComponent<juce::TextButton>(editor, [&text](const auto& candidate) { return candidate.getButtonText() == text; });
    requireEditor(button != nullptr, "Expected editor button is missing.");
    return *button;
}

juce::Slider& sliderNamed(juce::Component& editor, const juce::String& title)
{
    auto* slider = findComponent<juce::Slider>(editor, [&title](const auto& candidate) { return candidate.getTitle() == title; });
    requireEditor(slider != nullptr, "Expected editor slider is missing.");
    return *slider;
}

juce::ComboBox& choiceStartingWith(juce::Component& editor, const juce::String& firstItem)
{
    auto* choice = findComponent<juce::ComboBox>(editor, [&firstItem](const auto& candidate)
    {
        return candidate.getNumItems() > 0 && candidate.getItemText(0) == firstItem;
    });
    requireEditor(choice != nullptr, "Expected editor choice is missing.");
    return *choice;
}

float parameterValue(StillAudioProcessor& processor, const juce::String& identifier)
{
    const auto* value = processor.parameters.getRawParameterValue(identifier);
    requireEditor(value != nullptr, "Expected editor parameter is missing.");
    return value->load();
}

void invokeButton(juce::TextButton& button)
{
    if (button.getClickingTogglesState())
        button.setToggleState(!button.getToggleState(), juce::dontSendNotification);
    if (button.onClick)
        button.onClick();
}

juce::Point<float> graphPosition(const StillSpectrum& spectrum, float frequency, float sensitivity)
{
    const auto plot = spectrum.getLocalBounds().toFloat().reduced(24.0f, 12.0f).withTrimmedTop(31.0f).withTrimmedBottom(22.0f);
    return { plot.getX() + plot.getWidth() * std::log10(frequency / 20.0f) / 3.0f,
             plot.getY() + plot.getHeight() * (0.42f - sensitivity * 0.025f) };
}

juce::MouseEvent mouseEvent(juce::Component& component, juce::Point<float> position,
                            juce::Point<float> start, bool dragged = false, int clicks = 1)
{
    const auto time = juce::Time::getCurrentTime();
    return { juce::Desktop::getInstance().getMainMouseSource(), position,
             juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier), 1.0f, 0.0f, 0.0f, 0.0f, 0.0f,
             &component, &component, time, start, time, clicks, dragged };
}

class GestureAudit final : public juce::AudioProcessorParameter::Listener
{
public:
    GestureAudit(StillAudioProcessor& processor, const std::vector<juce::String>& identifiers)
    {
        for (const auto& identifier : identifiers)
        {
            auto* parameter = processor.parameters.getParameter(identifier);
            requireEditor(parameter != nullptr, "Gesture audit parameter is missing.");
            parameters.push_back(parameter);
            parameter->addListener(this);
        }
    }

    ~GestureAudit() override
    {
        for (auto* parameter : parameters)
            parameter->removeListener(this);
    }

    void parameterValueChanged(int, float) override {}

    void parameterGestureChanged(int parameterIndex, bool starting) override
    {
        auto& count = active[parameterIndex];
        invalid = invalid || count != (starting ? 0 : 1);
        count += starting ? 1 : -1;
        if (starting)
            ++begins;
    }

    bool balanced() const
    {
        if (invalid)
            return false;
        for (const auto& entry : active)
            if (entry.second != 0)
                return false;
        return true;
    }

    int begins = 0;

private:
    std::vector<juce::AudioProcessorParameter*> parameters;
    std::map<int, int> active;
    bool invalid = false;
};

void checkEditorBounds(juce::Component& editor)
{
    requireEditor(editor.getWidth() >= 1120 && editor.getHeight() >= 760, "Editor dimensions are below their usable minimum.");
    std::vector<juce::Component*> visible;
    for (auto* component : editor.getChildren())
    {
        if (!component->isVisible() || dynamic_cast<juce::ResizableCornerComponent*>(component) != nullptr)
            continue;
        requireEditor(!component->getBounds().isEmpty(), "A visible editor control has no bounds.");
        requireEditor(editor.getLocalBounds().contains(component->getBounds()), "A visible editor control lies outside the editor.");
        for (const auto* other : visible)
            if (component->getBounds().intersects(other->getBounds()))
            {
                const auto describe = [](const juce::Component& control)
                {
                    const auto* button = dynamic_cast<const juce::Button*>(&control);
                    const auto name = button != nullptr ? button->getButtonText() : control.getName() + "/" + control.getTitle();
                    return name + " [" + control.getBounds().toString() + "]";
                };
                throw std::runtime_error(("Visible controls overlap at " + editor.getLocalBounds().toString()
                    + ": " + describe(*component) + " and " + describe(*other)).toStdString());
            }
        visible.push_back(component);
    }
    requireEditor(visible.size() >= 26, "Expected editor controls are not visible.");
}

void checkUndoAndPresets()
{
    auto processor = std::make_unique<StillAudioProcessor>();
    auto editor = std::unique_ptr<juce::AudioProcessorEditor>(processor->createEditor());
    auto& history = processor->history;
    requireEditor(!history.canUndo() && !history.canRedo(), "Editor construction created undo history.");
    requireEditor(!buttonNamed(*editor, "UNDO").isEnabled() && !buttonNamed(*editor, "REDO").isEnabled(),
        "Empty history buttons should be disabled.");
    requireEditor(processor->parameters.getParameter("depth")->getName(100) == "Amount"
        && processor->parameters.getParameter("sharpness")->getName(100) == "Focus"
        && processor->parameters.getParameter("selectivity")->getName(100) == "Bias"
        && processor->parameters.getParameter("delta")->getName(100) == "Solo Removed",
        "Host-visible parameter names differ from the public controls.");
    GestureAudit audit(*processor, { "depth", "sharpness", "mix", "mode", "delta", "band3Freq", "band3Sens", "band3Q" });
    auto& amount = sliderNamed(*editor, "AMOUNT");
    const auto initialAmount = parameterValue(*processor, "depth");
    amount.onDragStart();
    amount.setValue(6.0, juce::sendNotificationAsync);
    amount.setValue(9.0, juce::sendNotificationAsync);
    requireEditor(!history.canUndo(), "Undo must not interrupt an open host gesture.");
    amount.onDragEnd();
    history.dispatchPendingMessages();
    requireEditor(buttonNamed(*editor, "UNDO").isEnabled() && !buttonNamed(*editor, "REDO").isEnabled(),
        "History buttons did not follow a completed control drag.");
    invokeButton(buttonNamed(*editor, "UNDO"));
    requireEditor(parameterValue(*processor, "depth") == initialAmount && !history.canUndo() && history.canRedo(),
        "A multi-update slider drag was not one undoable action.");
    invokeButton(buttonNamed(*editor, "REDO"));
    requireEditor(std::abs(parameterValue(*processor, "depth") - 9.0f) < 0.0001f, "Redo did not restore the last drag value.");
    requireEditor(audit.balanced() && audit.begins == 3, "Slider undo and redo did not send balanced host gestures.");

    history.clear();
    processor->parameters.getParameter("depth")->setValueNotifyingHost(0.75f);
    processor->parameters.getParameter("mix")->setValueNotifyingHost(0.5f);
    requireEditor(!history.canUndo(), "Host automation entered the user undo history.");
    sliderNamed(*editor, "FOCUS").setValue(7.0, juce::sendNotificationSync);
    processor->parameters.getParameter("mix")->setValueNotifyingHost(0.25f);
    requireEditor(history.undo() && std::abs(parameterValue(*processor, "mix") - 25.0f) < 0.0001f,
        "Undo overwrote unrelated host automation.");
    sliderNamed(*editor, "FOCUS").setValue(sliderNamed(*editor, "FOCUS").getValue(), juce::sendNotificationSync);
    requireEditor(history.canRedo(), "A no-op edit cleared redo history.");
    invokeButton(buttonNamed(*editor, "Surgical"));
    requireEditor(!history.canRedo() && parameterValue(*processor, "mode") == 1.0f,
        "A new choice did not invalidate the redo branch.");
    requireEditor(history.undo() && parameterValue(*processor, "mode") == 0.0f, "Choice undo failed.");
    invokeButton(buttonNamed(*editor, "DIFF"));
    requireEditor(parameterValue(*processor, "delta") == 1.0f && history.undo()
        && parameterValue(*processor, "delta") == 0.0f, "Toggle undo failed.");

    history.clear();
    auto* spectrum = findComponent<StillSpectrum>(*editor, [](const auto&) { return true; });
    requireEditor(spectrum != nullptr, "Undo graph is missing.");
    const auto beforeFrequency = parameterValue(*processor, "band3Freq");
    const auto beforeSensitivity = parameterValue(*processor, "band3Sens");
    const auto start = graphPosition(*spectrum, beforeFrequency, beforeSensitivity);
    const auto destination = graphPosition(*spectrum, 6100.0f, 2.0f);
    spectrum->mouseDown(mouseEvent(*spectrum, start, start));
    spectrum->mouseDrag(mouseEvent(*spectrum, destination, start, true));
    spectrum->mouseUp(mouseEvent(*spectrum, destination, start, true));
    requireEditor(history.undo() && !history.canUndo()
        && std::abs(parameterValue(*processor, "band3Freq") - beforeFrequency) < 0.01f
        && parameterValue(*processor, "band3Sens") == beforeSensitivity,
        "Graph XY gesture was not a single undo transaction.");
    requireEditor(history.redo(), "Graph XY redo failed.");
    const auto beforeQ = parameterValue(*processor, "band3Q");
    juce::MouseWheelDetails wheel {};
    wheel.deltaY = 0.1f;
    spectrum->mouseWheelMove(mouseEvent(*spectrum, destination, destination), wheel);
    requireEditor(history.undo() && std::abs(parameterValue(*processor, "band3Q") - beforeQ) < 0.0001f,
        "Graph wheel edit was not undoable.");
    requireEditor(audit.balanced(), "History operations left host gestures open.");

    editor->setSize(1456, 988);
    checkEditorBounds(*editor);
    editor.reset();
    requireEditor(history.canUndo(), "Closing the editor discarded history.");
    editor.reset(processor->createEditor());
    requireEditor(editor->getWidth() == 1456 && editor->getHeight() == 988,
        "Reopening the editor lost its independent window geometry.");
    checkEditorBounds(*editor);

    const auto beforePresetAmount = parameterValue(*processor, "depth");
    history.clear();
    choiceStartingWith(*editor, "Init").setSelectedId(1, juce::sendNotificationSync);
    requireEditor(std::abs(parameterValue(*processor, "depth") - 3.0f) < 0.0001f && history.canUndo(),
        "Factory Init did not apply through user history.");
    requireEditor(history.undo() && !history.canUndo()
        && std::abs(parameterValue(*processor, "depth") - beforePresetAmount) < 0.0001f,
        "Preset loading was not one undo transaction.");
    sliderNamed(*editor, "AMOUNT").setValue(11.0, juce::sendNotificationSync);
    history.clear();
    choiceStartingWith(*editor, "Init").setSelectedId(1, juce::sendNotificationSync);
    requireEditor(std::abs(parameterValue(*processor, "depth") - 3.0f) < 0.0001f && history.canUndo(),
        "Choosing Init a second time after an edit did not reload it.");
    requireEditor(history.undo() && !history.canUndo()
        && std::abs(parameterValue(*processor, "depth") - 11.0f) < 0.0001f,
        "Repeated preset loading did not remain one undo transaction.");

    juce::MemoryBlock state;
    processor->getStateInformation(state);
    sliderNamed(*editor, "AMOUNT").setValue(10.0, juce::sendNotificationSync);
    processor->setStateInformation(state.getData(), static_cast<int>(state.getSize()));
    requireEditor(!history.canUndo() && !history.canRedo(), "Session restore retained obsolete undo history.");
    requireEditor(editor->getWidth() == 1456 && processor->editorSize.x == 1456,
        "DSP session restore changed independent editor geometry.");
    auto& restoredAmount = sliderNamed(*editor, "AMOUNT");
    restoredAmount.onDragStart();
    restoredAmount.setValue(8.0, juce::sendNotificationSync);
    processor->setStateInformation(state.getData(), static_cast<int>(state.getSize()));
    restoredAmount.setValue(7.0, juce::sendNotificationSync);
    requireEditor(std::abs(parameterValue(*processor, "depth") - 11.0f) < 0.0001f
        && std::abs(restoredAmount.getValue() - 11.0) < 0.0001,
        "An invalidated pre-restore gesture modified the restored session.");
    restoredAmount.onDragEnd();
    requireEditor(!history.canUndo() && audit.balanced(), "A pre-restore drag recreated stale history or leaked a gesture.");
    std::cout << "PASS user-only undo/redo, grouped gestures, host notifications, preset Init, resize/reopen and session restore\n";

    const auto screenshot = juce::SystemStats::getEnvironmentVariable("ADI_STILL_UI_SNAPSHOT", {});
    if (screenshot.isNotEmpty())
    {
        const auto writeSnapshot = [&editor](const juce::File& file)
        {
            juce::MemoryOutputStream stream;
            juce::PNGImageFormat format;
            requireEditor(format.writeImageToStream(editor->createComponentSnapshot(editor->getLocalBounds()), stream),
                "Could not encode the requested editor snapshot.");
            requireEditor(file.replaceWithData(stream.getData(), stream.getDataSize()),
                "Could not write the requested editor snapshot.");
        };
        const juce::File file(screenshot);
        writeSnapshot(file.getSiblingFile(file.getFileNameWithoutExtension() + "-resized.png"));
        editor->setSize(1120, 760);
        writeSnapshot(file);
    }
}
}

void runStillEditorTests()
{
    auto processor = std::make_unique<StillAudioProcessor>();
    requireEditor(processor->getName() == "ADI Still", "Still product name does not match ADI Suite branding.");
    auto editor = std::unique_ptr<juce::AudioProcessorEditor>(processor->createEditor());
    checkEditorBounds(*editor);
    requireEditor(sliderNamed(*editor, "FREQ").getTextFromValue(5000.0009766) == "5000 Hz"
        && sliderNamed(*editor, "Q").getTextFromValue(1.0000001) == "1.00",
        "Selected-band numeric readouts expose floating-point noise.");
    auto* spectrum = findComponent<StillSpectrum>(*editor, [](const auto&) { return true; });
    requireEditor(spectrum != nullptr, "Interactive spectrum component is missing.");
    auto& power = buttonNamed(*editor, "Power");
    auto& bypass = buttonNamed(*editor, "BYPASS");
    GestureAudit bypassAudit(*processor, { "bypass", "resolution", "oversampling" });
    requireEditor(power.getToggleState() && !bypass.getToggleState(), "A fresh plugin must show processing power on.");
    invokeButton(power);
    requireEditor(parameterValue(*processor, "bypass") == 1.0f && bypass.getToggleState() && !power.getToggleState(),
        "The header power handle did not set the shared bypass parameter.");
    requireEditor(processor->history.undo() && !processor->history.canUndo()
        && power.getToggleState() && !bypass.getToggleState(), "One undo must restore both power handles.");
    invokeButton(bypass);
    requireEditor(!power.getToggleState() && processor->history.undo(), "The Bypass handle did not mirror header power.");
    auto& ultra = buttonNamed(*editor, "Ultra");
    requireEditor(ultra.isVisible(), "The resolution selector must expose its highest setting directly.");
    invokeButton(ultra);
    requireEditor(parameterValue(*processor, "resolution") == 3.0f && processor->history.undo(),
        "Resolution segment did not perform a single parameter edit.");
    auto& osChoice = choiceStartingWith(*editor, "1x");
    auto& oversamplingSegment = buttonNamed(*editor, osChoice.getItemText(2));
    requireEditor(oversamplingSegment.isVisible(), "Oversampling must have visible segments.");
    invokeButton(oversamplingSegment);
    requireEditor(parameterValue(*processor, "oversampling") == 2.0f && processor->history.undo()
        && bypassAudit.balanced() && bypassAudit.begins == 8, "Quality and power gestures did not balance.");
    GestureAudit gestures(*processor, { "band3Freq", "band3Sens", "band3Q", "band3Enabled" });

    const auto start = graphPosition(*spectrum, parameterValue(*processor, "band3Freq"), parameterValue(*processor, "band3Sens"));
    const auto destination = graphPosition(*spectrum, 6000.0f, 3.0f);
    spectrum->mouseDown(mouseEvent(*spectrum, start, start));
    spectrum->mouseDrag(mouseEvent(*spectrum, destination, start, true));
    spectrum->mouseUp(mouseEvent(*spectrum, destination, start, true));
    requireEditor(std::abs(parameterValue(*processor, "band3Freq") - 6000.0f) < 2.0f
        && std::abs(parameterValue(*processor, "band3Sens") - 3.0f) < 0.02f, "Node drag did not update frequency and sensitivity.");
    requireEditor(std::abs(sliderNamed(*editor, "FREQ").getValue() - 6000.0) < 2.0,
        "Selected-band frequency control did not follow node drag.");

    const auto oldQ = parameterValue(*processor, "band3Q");
    juce::MouseWheelDetails wheel {};
    wheel.deltaY = 0.2f;
    spectrum->mouseWheelMove(mouseEvent(*spectrum, destination, destination), wheel);
    requireEditor(parameterValue(*processor, "band3Q") > oldQ, "Node wheel did not adjust Q.");
    requireEditor(std::abs(parameterValue(*processor, "band3Freq") - 6000.0f) < 2.0f, "Q adjustment unexpectedly changed frequency.");
    spectrum->mouseDoubleClick(mouseEvent(*spectrum, destination, destination, false, 2));
    requireEditor(parameterValue(*processor, "band3Enabled") == 0.0f, "Node double-click did not disable its band.");
    spectrum->mouseDoubleClick(mouseEvent(*spectrum, destination, destination, false, 2));
    requireEditor(parameterValue(*processor, "band3Enabled") == 1.0f, "Node double-click did not re-enable its band.");
    requireEditor(gestures.balanced() && gestures.begins >= 5, "Node interactions left unbalanced parameter gestures.");
    std::cout << "PASS editor node drag, wheel Q, double-click enable, gesture pairing\n";

    invokeButton(buttonNamed(*editor, "1"));
    sliderNamed(*editor, "FREQ").setValue(1700.0, juce::sendNotificationSync);
    requireEditor(std::abs(parameterValue(*processor, "band1Freq") - 1700.0f) < 2.0f
        && std::abs(parameterValue(*processor, "band3Freq") - 6000.0f) < 2.0f, "Band selection did not rebind the frequency attachment.");
    invokeButton(buttonNamed(*editor, "2"));
    sliderNamed(*editor, "SENS").setValue(-4.0, juce::sendNotificationSync);
    choiceStartingWith(*editor, "Bell").setSelectedId(4, juce::sendNotificationSync);
    requireEditor(std::abs(parameterValue(*processor, "band2Sens") + 4.0f) < 0.02f
        && parameterValue(*processor, "band2Type") == 3.0f
        && std::abs(parameterValue(*processor, "band3Sens") - 3.0f) < 0.02f, "Band controls edited the wrong parameters after rebinding.");
    invokeButton(buttonNamed(*editor, "L"));
    sliderNamed(*editor, "FREQ").setValue(333.0, juce::sendNotificationSync);
    choiceStartingWith(*editor, "6 dB/oct").setSelectedId(4, juce::sendNotificationSync);
    invokeButton(buttonNamed(*editor, "ENABLED"));
    requireEditor(std::abs(parameterValue(*processor, "low") - 333.0f) < 1.0f
        && parameterValue(*processor, "lowSlope") == 3.0f && parameterValue(*processor, "lowEnabled") == 0.0f,
        "Cut selection did not bind frequency, slope and enable correctly.");
    requireEditor(!sliderNamed(*editor, "SENS").getParentComponent()->isVisible(), "Cut selection exposes an unsupported sensitivity control.");
    requireEditor(sliderNamed(*editor, "FREQ").getTextFromValue(333.00001) == "333 Hz"
        && sliderNamed(*editor, "Q").getTextFromValue(0.7000001) == "0.70",
        "Cut numeric readouts lost formatting after rebinding.");
    checkEditorBounds(*editor);
    invokeButton(buttonNamed(*editor, "3"));
    requireEditor(std::abs(sliderNamed(*editor, "FREQ").getValue() - 6000.0) < 2.0,
        "Returning to a band lost its stored frequency.");
    std::cout << "PASS selected-band and cut-control attachment rebinding\n";

    invokeButton(buttonNamed(*editor, "Surgical"));
    requireEditor(parameterValue(*processor, "mode") == 1.0f, "Surgical mode button did not update APVTS.");
    processor->parameters.getParameter("mode")->setValueNotifyingHost(0.0f);
    requireEditor(buttonNamed(*editor, "Smooth").getToggleState() && !buttonNamed(*editor, "Surgical").getToggleState(),
        "Mode buttons did not follow a host parameter change.");
    invokeButton(buttonNamed(*editor, "M/S"));
    sliderNamed(*editor, "LINK").setValue(25.0, juce::sendNotificationSync);
    choiceStartingWith(*editor, "Eco").setSelectedId(4, juce::sendNotificationSync);
    invokeButton(buttonNamed(*editor, "EXTERNAL SIDECHAIN"));
    requireEditor(parameterValue(*processor, "stereoMode") == 1.0f
        && std::abs(parameterValue(*processor, "stereoLink") - 25.0f) < 0.1f
        && parameterValue(*processor, "resolution") == 3.0f && parameterValue(*processor, "sidechain") == 1.0f,
        "Stereo, resolution or sidechain editor controls did not update APVTS.");
    auto& oversampling = choiceStartingWith(*editor, "1x");
    requireEditor(oversampling.getNumItems() == 3 && oversampling.getItemText(1) == "2x"
        && oversampling.getItemText(2) == "4x", "Spectral oversampling choices are incorrect.");
    GestureAudit qualityGestures(*processor, { "oversampling" });
    for (int choice = 2; choice <= 3; ++choice)
    {
        oversampling.setSelectedId(choice, juce::sendNotificationSync);
        requireEditor(parameterValue(*processor, "oversampling") == static_cast<float>(choice - 1),
            "Spectral oversampling selection did not update APVTS.");
    }
    oversampling.setSelectedId(1, juce::sendNotificationSync);
    requireEditor(parameterValue(*processor, "oversampling") == 0.0f && qualityGestures.balanced()
        && qualityGestures.begins == 3, "Spectral oversampling selection left unbalanced gestures.");
    processor->parameters.getParameter("oversampling")->setValueNotifyingHost(0.5f);
    requireEditor(oversampling.getSelectedId() == 2 && parameterValue(*processor, "resolution") == 3.0f,
        "Spectral oversampling automation failed or changed independent time resolution.");
    requireEditor(sliderNamed(*editor, "RELEASE").getTextFromValue(0.0) == "fast"
        && sliderNamed(*editor, "ATTACK").getTextFromValue(10.0) == "slow", "Speed endpoint labels are incorrect.");
    checkEditorBounds(*editor);
    std::cout << "PASS editor mode/stereo/resolution/oversampling/sidechain bindings, automation and fixed bounds\n";

    const auto closingPosition = graphPosition(*spectrum, parameterValue(*processor, "band3Freq"), parameterValue(*processor, "band3Sens"));
    spectrum->mouseDown(mouseEvent(*spectrum, closingPosition, closingPosition));
    requireEditor(!gestures.balanced(), "Closing-during-drag check did not start a gesture.");
    editor.reset();
    requireEditor(gestures.balanced(), "Editor destruction did not finish outstanding node gestures.");
    std::cout << "PASS editor destruction ends active node gestures\n";

    auto monoLayout = processor->getBusesLayout();
    monoLayout.inputBuses.set(0, juce::AudioChannelSet::mono());
    monoLayout.outputBuses.set(0, juce::AudioChannelSet::mono());
    requireEditor(processor->setBusesLayout(monoLayout), "Editor mono test layout was rejected.");
    editor.reset(processor->createEditor());
    spectrum = findComponent<StillSpectrum>(*editor, [](const auto&) { return true; });
    requireEditor(spectrum != nullptr, "Mono spectrum component is missing.");
    const auto centredCurve = spectrum->createComponentSnapshot(spectrum->getLocalBounds());
    processor->parameters.getParameter("band3Balance")->setValueNotifyingHost(1.0f);
    const auto balancedCurve = spectrum->createComponentSnapshot(spectrum->getLocalBounds());
    for (int row = 0; row < centredCurve.getHeight(); ++row)
        for (int column = 0; column < centredCurve.getWidth(); ++column)
            requireEditor(centredCurve.getPixelAt(column, row) == balancedCurve.getPixelAt(column, row),
                "Mono sensitivity curve incorrectly responds to a disabled channel balance.");
    std::cout << "PASS mono sensitivity rendering ignores inapplicable channel balance\n";
    checkUndoAndPresets();
}
