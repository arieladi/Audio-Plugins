#include "PluginEditor.h"
#include "BandUi.h"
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
void requireLayout(bool condition, const char* message)
{
    if (!condition) throw std::runtime_error(message);
}

void drainLayoutCallbacks()
{
    auto completed = std::make_shared<std::atomic<bool>>(false);
    requireLayout(juce::MessageManager::callAsync([completed] { completed->store(true); }),
        "Layout callback marker must post successfully");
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
    requireLayout(completed->load(), "Layout callback queue did not drain within the bounded test deadline");
}

template <typename Type, typename Predicate>
Type* findLayoutComponent(juce::Component& component, Predicate predicate)
{
    if (auto* result = dynamic_cast<Type*>(&component); result != nullptr && predicate(*result)) return result;
    for (auto* child : component.getChildren())
        if (auto* result = findLayoutComponent<Type>(*child, predicate)) return result;
    return nullptr;
}

juce::MouseEvent layoutMouseEvent(juce::Component& component, juce::Point<float> position,
                                 juce::Point<float> start, bool dragged = false, int clicks = 1)
{
    const auto now = juce::Time::getCurrentTime();
    return { juce::Desktop::getInstance().getMainMouseSource(), position,
        juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier), 1, 0, 0, 0, 0,
        &component, &component, now, start, now, clicks, dragged };
}

struct LayoutGestureListener final : juce::AudioProcessorParameter::Listener
{
    explicit LayoutGestureListener(juce::RangedAudioParameter& target) : parameter(target) { parameter.addListener(this); }
    ~LayoutGestureListener() override { parameter.removeListener(this); }
    void parameterValueChanged(int, float) override {}
    void parameterGestureChanged(int, bool starting) override
    {
        if (starting) { ++begins; ++depth; }
        else { ++ends; --depth; }
        requireLayout(depth >= 0 && depth <= 1, "Auto-ranging must not nest or double-end parameter gestures");
    }
    juce::RangedAudioParameter& parameter;
    int begins = 0, ends = 0, depth = 0;
};

struct LayoutFixture
{
    std::unique_ptr<ADIQAudioProcessor> processor = std::make_unique<ADIQAudioProcessor>();
    std::unique_ptr<ADIQAudioProcessorEditor> editor = std::make_unique<ADIQAudioProcessorEditor>(*processor);
    juce::Component* graph = nullptr;
    juce::Component* rack = nullptr;

    LayoutFixture(int width, int height)
    {
        editor->setSize(width, height);
        graph = findLayoutComponent<juce::Component>(*editor, [](const auto& component) { return component.getName() == "EQ graph"; });
        rack = findLayoutComponent<juce::Component>(*editor, [](const auto& component) { return component.getName() == "Band controls"; });
        requireLayout(graph != nullptr && rack != nullptr, "Graph layout test requires named graph and rack controls");
        requireLayout(findLayoutComponent<juce::ComboBox>(*editor,
            [](const auto& component) { return component.getTitle() == "Display range"; }) == nullptr,
            "Reactive scaling must remove the manual display-range selector");
        requireLayout(editor->getPeer() == nullptr, "Graph layout tests must remain offscreen without a desktop window");
    }

    juce::RangedAudioParameter& parameter(const char* base)
    {
        auto* result = processor->parameters.getParameter(juce::String(base) + "0");
        requireLayout(result != nullptr, "Graph layout fixture parameter is missing");
        return *result;
    }

    float value(const char* base)
    {
        auto& result = parameter(base);
        return result.convertFrom0to1(result.getValue());
    }

    float displayRange() const
    {
        return editor->getDisplayRange();
    }

    juce::Rectangle<float> plot() const
    {
        return graph->getLocalBounds().toFloat().reduced(30, 14).withTrimmedBottom(26);
    }

    float halfHeight() const { return std::floor(plot().getHeight() * 0.4f); }

    juce::Point<float> point(float frequency, float gain) const
    {
        return { plot().getX() + std::log(frequency / 10.0f) / std::log(3000.0f) * plot().getWidth(),
            plot().getY() + halfHeight() - gain / displayRange() * halfHeight() };
    }

    void addBand()
    {
        const auto position = point(1000.0f, 3.0f);
        graph->mouseDoubleClick(layoutMouseEvent(*graph, position, position, false, 2));
        requireLayout(value("filter_status") == 2.0f, "Layout fixture must create its band");
    }

    juce::Component& title(const char* name)
    {
        auto* result = findLayoutComponent<juce::Component>(*editor, [name](const auto& component) { return component.getTitle() == name; });
        requireLayout(result != nullptr, "Named layout control is missing");
        return *result;
    }

    juce::TextButton& button(const char* text)
    {
        auto* result = findLayoutComponent<juce::TextButton>(*editor, [text](const auto& component) { return component.getButtonText() == text; });
        requireLayout(result != nullptr, "Named layout button is missing");
        return *result;
    }

    juce::Rectangle<int> bounds(juce::Component& component) const
    {
        return editor->getLocalArea(&component, component.getLocalBounds());
    }
};

void verifyRackDescendants(LayoutFixture& fixture, juce::Component& component)
{
    if (!component.isVisible()) return;
    if (!component.getLocalBounds().isEmpty())
        requireLayout(fixture.editor->getLocalBounds().contains(fixture.bounds(component)),
            "A visible floating control must stay inside the editor");
    for (auto* child : component.getChildren()) verifyRackDescendants(fixture, *child);
}

void testFloatingPanelGeometry()
{
    for (const auto size : std::array<juce::Point<int>, 3> { juce::Point<int>(900, 600), { 1100, 700 }, { 1600, 1000 } })
    {
        LayoutFixture fixture(size.x, size.y);
        const auto graphBefore = fixture.graph->getBounds();
        const auto rackBefore = fixture.rack->getBounds();
        requireLayout(!graphBefore.isEmpty() && !rackBefore.isEmpty()
            && fixture.editor->getLocalBounds().contains(graphBefore) && fixture.editor->getLocalBounds().contains(rackBefore),
            "Graph and floating panel must remain inside the editor at every supported test size");
        requireLayout(graphBefore.intersects(rackBefore) && !fixture.rack->isVisible(),
            "The unselected graph must use the former dock area without an empty visible panel");
        requireLayout(graphBefore.getHeight() >= size.y - 140, "The floating panel must return the former dock height to the graph");
        std::vector<std::pair<juce::Component*, juce::Rectangle<int>>> footer;
        for (const auto* name : { "Processing mode", "Output" })
        {
            auto& control = fixture.title(name);
            footer.emplace_back(&control, fixture.bounds(control));
        }
        for (const auto* name : { "Off", "In", "Out", "In + Out", "Bypass: Off", "Settings", "Polarity", "Auto" })
        {
            auto& control = fixture.button(name);
            footer.emplace_back(&control, fixture.bounds(control));
        }
        for (const auto& [control, bounds] : footer)
        {
            static_cast<void>(control);
            requireLayout(!graphBefore.intersects(bounds) && !rackBefore.intersects(bounds),
                "Neither graph nor band rack may overlap footer controls");
        }
        fixture.addBand();
        requireLayout(fixture.graph->getBounds() == graphBefore && fixture.rack->isVisible(),
            "Creating the first band must show its floating controls without moving or rescaling the graph");
        requireLayout(fixture.rack->getWidth() <= 660 && fixture.rack->getHeight() <= 116,
            "Ordinary band controls must use the compact floating footprint");
        std::vector<std::pair<juce::Component*, juce::Rectangle<int>>> fixedControls;
        for (const auto* name : { "Frequency", "Gain", "Q", "Dynamic range", "Band shape", "Band slope", "Band routing" })
        {
            auto& control = fixture.title(name);
            fixedControls.emplace_back(&control, control.getBounds());
        }
        for (const auto* name : { "Active", "Listen", "Dynamic", "Spectral", "More", "Delete", "<", ">" })
        {
            auto& control = fixture.button(name);
            fixedControls.emplace_back(&control, control.getBounds());
        }
        const auto verifyFixed = [&]
        {
            requireLayout(fixture.graph->getBounds() == graphBefore,
                "Changing band modes must not alter the expanded graph bounds");
            verifyRackDescendants(fixture, *fixture.rack);
            for (const auto& [control, expected] : fixedControls)
                requireLayout(control->getBounds() == expected, "Shape/dynamics changes must keep every core control fixed within the floating panel");
            for (const auto& [control, expected] : footer)
                requireLayout(fixture.bounds(*control) == expected, "Band mode changes must leave footer controls in place");
        };
        auto* shape = dynamic_cast<juce::ComboBox*>(&fixture.title("Band shape"));
        requireLayout(shape != nullptr, "Band shape must expose its choices");
        for (int shapeId = 1; shapeId <= shape->getNumItems(); ++shapeId)
        {
            shape->setSelectedId(shapeId, juce::sendNotificationSync);
            verifyFixed();
            fixture.button("Dynamic").onClick();
            verifyFixed();
            fixture.button("Dynamic").onClick();
            verifyFixed();
        }
        shape->setSelectedId(1, juce::sendNotificationSync);
        fixture.button("Spectral").onClick(); verifyFixed();
        fixture.button("Dynamic").onClick(); verifyFixed();
        fixture.button("Spectral").onClick(); verifyFixed();
        fixture.button("Dynamic").onClick(); verifyFixed();
    }
    std::cout << "PASS compact floating panel and expanded fixed graph/footer geometry at 900x600, 1100x700 and 1600x1000\n";
}

void testSpectralSlopeSelections()
{
    LayoutFixture fixture(1100, 700);
    fixture.addBand();
    auto& shape = dynamic_cast<juce::ComboBox&>(fixture.title("Band shape"));
    auto& slope = dynamic_cast<juce::ComboBox&>(fixture.title("Band slope"));
    for (const int shapeId : { 1, 2, 4 })
    {
        shape.setSelectedId(shapeId, juce::sendNotificationSync);
        requireLayout(!slope.isItemEnabled(4) && !slope.isItemEnabled(6), "Ordinary bands retain their existing slope menu");
        fixture.button("Spectral").onClick();
        requireLayout(slope.isItemEnabled(4) && slope.isItemEnabled(6), "The two intermediate spectral slopes must be selectable");
        slope.setSelectedId(4, juce::sendNotificationSync);
        requireLayout(fixture.value("spectral_slope") == 1.0f && fixture.value("order") == 1.0f,
                      "Selecting 18 must preserve the existing host order value");
        slope.setSelectedId(6, juce::sendNotificationSync);
        requireLayout(fixture.value("spectral_slope") == 2.0f && slope.getText().startsWith("30"),
                      "The 30 dB/oct selector must agree with the processor");
        slope.setSelectedId(5, juce::sendNotificationSync);
        requireLayout(fixture.value("spectral_slope") == 0.0f && fixture.value("order") == 2.0f,
                      "Selecting 24 must restore host order control");
        requireLayout(fixture.processor->history.undo() && fixture.value("spectral_slope") == 2.0f && fixture.value("order") == 1.0f,
                      "One Undo must restore both the previous slope and host order");
        fixture.button("Spectral").onClick();
    }
}

void testShapeAndSelectionPresentation()
{
    LayoutFixture fixture(1100, 700);
    fixture.addBand();
    auto& choice = dynamic_cast<juce::ComboBox&>(fixture.title("Band shape"));
    std::vector<juce::String> glyphs;
    juce::StringArray names;
    for (int index = 0; index < choice.getNumItems(); ++index)
    {
        names.add(choice.getItemText(index));
        choice.setSelectedId(index + 1, juce::sendNotificationSync);
        auto& icon = fixture.title("Info shape");
        requireLayout(static_cast<int>(icon.getProperties()["filterShape"]) == index,
            "Card icon must follow the actual band shape, including cuts and notch");
        const auto path = adiq::filterShapeIcon(index, { 0, 0, 20, 14 });
        requireLayout(!path.isEmpty(), "Every offered filter shape needs a nonempty vector glyph");
        const auto serialised = path.toString();
        requireLayout(std::find(glyphs.begin(), glyphs.end(), serialised) == glyphs.end(),
            "Every distinct filter family must have a distinguishable glyph");
        glyphs.push_back(serialised);
        juce::PopupMenu menu;
        adiq::addChoiceItems(menu, names, 100, index, true, juce::Colours::white);
        int ticks = 0;
        for (juce::PopupMenu::MenuItemIterator iterator(menu); iterator.next();)
        {
            const auto& item = iterator.getItem();
            requireLayout(item.image != nullptr, "Shape choices must carry their own icons");
            if (item.isTicked) { ++ticks; requireLayout(item.itemID == 100 + index, "Only the current shape may be checked"); }
        }
        requireLayout(ticks == 1, "A uniform shape selection needs exactly one checkmark");
    }
    juce::PopupMenu mixed;
    adiq::addChoiceItems(mixed, names, 100, std::nullopt, true, juce::Colours::white);
    bool markedMixed = false;
    for (juce::PopupMenu::MenuItemIterator iterator(mixed); iterator.next();)
    {
        const auto& item = iterator.getItem();
        markedMixed = markedMixed || item.isSectionHeader;
        requireLayout(!item.isTicked, "Mixed selections must not pretend that one choice applies to every band");
    }
    requireLayout(markedMixed, "Mixed selections must be identified explicitly");
    requireLayout(juce::String(adiq::channelBadge(0)).isEmpty() && juce::String(adiq::channelBadge(1)) == "L"
        && juce::String(adiq::channelBadge(2)) == "R" && juce::String(adiq::channelBadge(3)) == "M"
        && juce::String(adiq::channelBadge(4)) == "S", "Every channel placement needs the correct unobtrusive node badge");
    std::cout << "PASS all filter icons, selected/mixed menu state and channel badges (headless)\n";
}

void testPanelAvoidsDrag()
{
    for (const auto size : std::array<juce::Point<int>, 3> { juce::Point<int>(900, 600), { 1100, 700 }, { 1600, 1000 } })
    {
        LayoutFixture fixture(size.x, size.y);
        fixture.addBand();
        const auto graphBefore = fixture.graph->getBounds();
        const auto start = fixture.point(fixture.value("freq"), fixture.value("gain"));
        const auto target = fixture.graph->getLocalPoint(fixture.editor.get(), fixture.rack->getBounds().getCentre()).toFloat();
        fixture.graph->mouseDown(layoutMouseEvent(*fixture.graph, start, start));
        fixture.graph->mouseDrag(layoutMouseEvent(*fixture.graph, target, start, true));
        const auto actual = fixture.point(fixture.value("freq"), fixture.value("gain")).toInt() + fixture.graph->getPosition();
        requireLayout(!fixture.rack->getBounds().expanded(8).contains(actual),
            "The floating controls must move away when a captured node enters their former position");
        const auto after = fixture.rack->getBounds();
        fixture.graph->mouseDrag(layoutMouseEvent(*fixture.graph, target, start, true));
        requireLayout(fixture.rack->getBounds() == after, "A stationary captured pointer must not make the panel chase itself");
        requireLayout(fixture.graph->getBounds() == graphBefore, "Avoidance must move only the controls, never the frequency/gain graph");
        fixture.graph->mouseUp(layoutMouseEvent(*fixture.graph, target, start, true));
    }
    std::cout << "PASS floating panel avoids a captured node without graph movement or stationary jitter\n";
}

void testContinuousAutomaticRange()
{
    for (const float targetGain : { 14.0f, 20.0f, 30.0f })
        for (const float sign : { -1.0f, 1.0f })
        {
            LayoutFixture fixture(1100, 700);
            fixture.addBand();
            auto& gain = fixture.parameter("gain");
            gain.setValueNotifyingHost(gain.convertTo0to1(sign * 10.0f));
            fixture.editor->advanceDisplayRange(1.0);
            fixture.processor->history.clear();
            const auto graphBefore = fixture.graph->getBounds();
            const auto initialFrequency = fixture.value("freq");
            const auto initialGain = fixture.value("gain");
            const auto startingRange = fixture.displayRange();
            requireLayout(startingRange == 12.0f, "In-range bands must begin at the nominal 12 dB display range");
            const auto start = fixture.point(initialFrequency, initialGain);
            const auto movement = -(sign * targetGain - initialGain) / startingRange * fixture.halfHeight();
            const auto destination = start + juce::Point<float>(0, movement);
            const auto expectedRange = std::min(30.0f, 12.0f + (targetGain - 12.0f) * 1.08f);
            LayoutGestureListener gainListener(gain);
            fixture.graph->mouseDown(layoutMouseEvent(*fixture.graph, start, start));
            fixture.graph->mouseDrag(layoutMouseEvent(*fixture.graph, destination, start, true));
            const auto expandedGain = fixture.value("gain");
            requireLayout(std::abs(expandedGain - sign * targetGain) < 0.01f,
                "Reactive range changes must not change gain calculated from the original drag scale");
            fixture.editor->advanceDisplayRange(1.0 / 60.0);
            requireLayout(fixture.displayRange() > 12.0f && fixture.displayRange() < expectedRange,
                "The first animation frame must move toward the required range, not jump immediately to 30 dB");
            auto previousRange = fixture.displayRange();
            for (int frame = 0; frame < 120; ++frame)
            {
                fixture.editor->advanceDisplayRange(1.0 / 60.0);
                requireLayout(fixture.displayRange() >= previousRange && fixture.displayRange() <= expectedRange + 0.001f,
                    "Display range expansion must be smooth, monotonic and bounded by the required range");
                previousRange = fixture.displayRange();
            }
            requireLayout(std::abs(fixture.displayRange() - expectedRange) < 0.001f,
                "Display range must settle around the actual gain extent rather than a discrete 30 dB choice");
            fixture.graph->mouseDrag(layoutMouseEvent(*fixture.graph, destination, start, true));
            requireLayout(fixture.value("gain") == expandedGain,
                "A stationary mouse event after range animation must not jump the parameter");
            const auto following = destination + juce::Point<float>(0, -sign);
            fixture.graph->mouseDrag(layoutMouseEvent(*fixture.graph, following, start, true));
            const auto expectedFollowing = fixture.parameter("gain").getNormalisableRange().snapToLegalValue(
                expandedGain + sign * startingRange / fixture.halfHeight());
            requireLayout(std::abs(fixture.value("gain") - expectedFollowing) < 0.01f,
                "Automatic display animation must retain the gesture's original dB per pixel");
            fixture.graph->mouseDrag(layoutMouseEvent(*fixture.graph, start, start, true));
            for (int frame = 0; frame < 180; ++frame) fixture.editor->advanceDisplayRange(1.0 / 60.0);
            requireLayout(std::abs(fixture.value("gain") - initialGain) < 0.01f && fixture.displayRange() == 12.0f,
                "Returning into the nominal range must animate back to 12 dB within the same gesture");
            fixture.graph->mouseDrag(layoutMouseEvent(*fixture.graph, destination, start, true));
            fixture.graph->mouseUp(layoutMouseEvent(*fixture.graph, destination, start, true));
            for (int frame = 0; frame < 180; ++frame) fixture.editor->advanceDisplayRange(1.0 / 60.0);
            requireLayout(std::abs(fixture.displayRange() - expectedRange) < 0.001f
                && std::abs(fixture.value("gain") - expandedGain) < 0.01f,
                "Releasing a drag must retain only the range required by the current parameters");
            requireLayout(fixture.graph->getBounds() == graphBefore && std::abs(fixture.value("freq") - initialFrequency) < 0.001f,
                "Gain range animation must preserve graph geometry and band frequency");
            requireLayout(gainListener.begins == 1 && gainListener.ends == 1 && gainListener.depth == 0,
                "A drag spanning animated range changes must remain one balanced host gesture");
            requireLayout(fixture.processor->history.undo() && std::abs(fixture.value("gain") - initialGain) < 0.001f
                && !fixture.processor->history.canUndo(), "The complete reactive-range drag must undo as a single action");
            fixture.button("Settings").onClick();
            fixture.button("Settings").onClick();
            for (int frame = 0; frame < 180; ++frame) fixture.editor->advanceDisplayRange(1.0 / 60.0);
            requireLayout(fixture.displayRange() == 12.0f,
                "Undo and unrelated control clicks must not latch the previously expanded display range");
        }
    std::cout << "PASS smooth symmetric reactive range, retained drag sensitivity and no post-gesture scale latch\n";
}
void testAdvancedPagesFloatWithinGraph()
{
    LayoutFixture fixture(900, 600);
    fixture.addBand();
    auto& dynamic = fixture.parameter("dynamic_on");
    auto& spectral = fixture.parameter("spectral_on");
    dynamic.setValueNotifyingHost(dynamic.convertTo0to1(1.0f));
    spectral.setValueNotifyingHost(spectral.convertTo0to1(1.0f));
    const auto graphBefore = fixture.graph->getBounds();
    const auto frequencyBefore = fixture.title("Frequency").getBounds();
    const auto outputBefore = fixture.bounds(fixture.title("Output"));
    const auto modeBefore = fixture.bounds(fixture.title("Processing mode"));
    for (const auto* opener : { "More", "Settings" })
    {
        fixture.button(opener).onClick();
        auto* details = findLayoutComponent<juce::Component>(*fixture.editor,
            [](const auto& component) { return component.getName() == "Detailed controls"; });
        requireLayout(details != nullptr && details->isVisible(), "Advanced controls must open in their named floating panel");
        const auto labels = juce::String(opener) == "More"
            ? juce::StringArray{ "Dynamics", "Detector / Spectral", "Options" }
            : juce::StringArray{ "Processing", "Interface" };
        std::vector<juce::TextButton*> tabs;
        for (const auto& label : labels)
        {
            auto* tab = findLayoutComponent<juce::TextButton>(*details, [&](const auto& component)
                { return component.getTitle() == "Details page: " + label; });
            requireLayout(tab != nullptr && tab->isVisible() && static_cast<bool>(tab->onClick),
                "Every advanced page must be directly selectable");
            tabs.push_back(tab);
        }
        requireLayout(tabs.front()->getToggleState(), "The opened panel must identify its first page");
        for (auto* chosen : tabs)
        {
            chosen->onClick();
            for (auto* tab : tabs)
                requireLayout(tab->getToggleState() == (tab == chosen), "Only the selected page must be lit");
            requireLayout(details->getHeight() <= 148 && graphBefore.contains(details->getBounds())
                && !details->getBounds().intersects(outputBefore) && !details->getBounds().intersects(modeBefore),
                "Each advanced page must float within the graph without covering footer controls");
            requireLayout(fixture.editor->getLocalBounds().contains(details->getBounds()),
                "Advanced pages must stay inside a 900x600 editor");
            requireLayout(fixture.graph->getBounds() == graphBefore && fixture.title("Frequency").getBounds() == frequencyBefore,
                "Opening or paging advanced controls must preserve graph and local band-control geometry");
            if (juce::String(opener) == "More")
            {
                auto* input = findLayoutComponent<juce::ComboBox>(*details, [](const auto& component)
                    { return component.getComponentID() == "spectral_key"; });
                const bool detectorPage = chosen == tabs[1];
                requireLayout(input != nullptr && input->isVisible() == detectorPage,
                    "The spectral input selector belongs to the detector page");
                if (detectorPage)
                {
                    requireLayout(input->getWidth() > 80 && input->getNumItems() == 3,
                        "The complete per-band routing selector must fit on the detector page");
                    input->setSelectedId(3, juce::sendNotificationSync);
                    requireLayout(fixture.value("spectral_key") == 2.0f && fixture.processor->history.undo()
                        && fixture.value("spectral_key") == 0.0f,
                        "Selecting a spectral key must update the current band and undo in one step");
                }
            }
            verifyRackDescendants(fixture, *details);
            for (auto* child : details->getChildren())
                if (child->isVisible() && !child->getLocalBounds().isEmpty())
                    requireLayout(details->getLocalBounds().contains(child->getBounds()),
                        "Every visible top-level control must fit within its advanced page");
        }
        auto* close = findLayoutComponent<juce::TextButton>(*details,
            [](const auto& component) { return component.getButtonText() == "Close"; });
        requireLayout(close != nullptr && static_cast<bool>(close->onClick), "Each advanced panel must expose its own Close action");
        close->onClick();
        drainLayoutCallbacks();
        requireLayout(findLayoutComponent<juce::Component>(*fixture.editor,
            [](const auto& component) { return component.getName() == "Detailed controls"; }) == nullptr
            && fixture.rack->isVisible(), "The asynchronous Close action must remove Details and restore the band rack");
        requireLayout(fixture.graph->getBounds() == graphBefore && fixture.title("Frequency").getBounds() == frequencyBefore,
            "The actual Close action must leave graph and local control geometry unchanged");
        fixture.button(opener).onClick();
        fixture.button(opener).onClick();
        requireLayout(findLayoutComponent<juce::Component>(*fixture.editor,
            [](const auto& component) { return component.getName() == "Detailed controls"; }) == nullptr,
            "Toggling advanced settings must close the dock without leaving hidden overlays");
        requireLayout(fixture.graph->getBounds() == graphBefore && fixture.title("Frequency").getBounds() == frequencyBefore,
            "Closing advanced settings must keep the graph and local controls fixed");
    }
    std::cout << "PASS all compact band/global advanced pages float within graph and clear the footer at 900x600\n";
}

void testReactiveRangeFollowsAllBands()
{
    LayoutFixture fixture(900, 600);
    fixture.addBand();
    auto& gain = fixture.parameter("gain");
    gain.setValueNotifyingHost(gain.convertTo0to1(18.0f));
    fixture.editor->advanceDisplayRange(3.0);
    requireLayout(std::abs(fixture.displayRange() - 18.48f) < 0.001f,
        "Host-driven band gain changes must expand the range without a mouse gesture");
    gain.setValueNotifyingHost(gain.convertTo0to1(3.0f));
    fixture.button("Settings").onClick();
    auto* details = findLayoutComponent<juce::Component>(*fixture.editor,
        [](const auto& component) { return component.getName() == "Detailed controls"; });
    requireLayout(details != nullptr, "Global Details must remain available without a manual scale preference");
    requireLayout(findLayoutComponent<juce::TextButton>(*details,
        [](const auto& component) { return component.getButtonText() == "Auto range"; }) == nullptr,
        "The obsolete automatic/manual scale toggle must not remain in settings");
    fixture.button("Settings").onClick();
    fixture.editor->advanceDisplayRange(3.0);
    requireLayout(fixture.displayRange() == 12.0f,
        "Lowering gain after release and clicking another control must return to 12 dB automatically");
    const auto setOther = [&](const char* base, float value)
    {
        auto* parameter = fixture.processor->parameters.getParameter(juce::String(base) + "1");
        requireLayout(parameter != nullptr, "Unselected-band parameter must exist");
        parameter->setValueNotifyingHost(parameter->convertTo0to1(value));
    };
    setOther("filter_type", 0.0f);
    setOther("gain", -20.0f);
    setOther("filter_status", 2.0f);
    fixture.editor->advanceDisplayRange(3.0);
    requireLayout(std::abs(fixture.displayRange() - 20.64f) < 0.001f,
        "Enabled unselected bands must contribute to the reactive scale");
    const auto selectedPoint = fixture.point(fixture.value("freq"), fixture.value("gain"));
    fixture.graph->mouseDown(layoutMouseEvent(*fixture.graph, selectedPoint, selectedPoint));
    fixture.graph->mouseUp(layoutMouseEvent(*fixture.graph, selectedPoint, selectedPoint));
    fixture.editor->advanceDisplayRange(3.0);
    requireLayout(std::abs(fixture.displayRange() - 20.64f) < 0.001f,
        "Selecting an in-range band must not hide another enabled band's out-of-range gain");
    setOther("filter_status", 0.0f);
    fixture.editor->advanceDisplayRange(3.0);
    requireLayout(fixture.displayRange() == 12.0f,
        "Removing the last out-of-range band must restore the nominal scale without a manual selector");
    std::cout << "PASS reactive range follows host changes and enabled unselected bands without manual controls\n";
}

void testCutRangeIgnoresHiddenGain()
{
    LayoutFixture fixture(1100, 700);
    for (size_t index = 0; index < zlp::kBandNum; ++index)
    {
        auto* status = fixture.processor->parameters.getParameter("filter_status" + juce::String(index));
        requireLayout(status != nullptr, "Every band must expose its status for the cut-range fixture");
        status->setValueNotifyingHost(status->convertTo0to1(0.0f));
    }
    const auto set = [&](const char* base, float value)
    {
        auto& parameter = fixture.parameter(base);
        parameter.setValueNotifyingHost(parameter.convertTo0to1(value));
    };
    set("freq", 1000.0f);
    set("filter_status", 2.0f);
    for (const float shape : { 2.0f, 4.0f })
    {
        set("filter_type", shape);
        set("q", 1.0f);
        for (const float slope : { 6.0f, 12.0f, 96.0f })
            for (const float hiddenGain : { -30.0f, 30.0f })
                for (const float hiddenTarget : { -30.0f, 30.0f })
                    for (const float dynamic : { 0.0f, 1.0f })
                        for (const float spectral : { 0.0f, 1.0f })
                        {
                            set("slope", slope);
                            set("gain", hiddenGain);
                            set("target_gain", hiddenTarget);
                            set("dynamic_on", dynamic);
                            set("spectral_on", spectral);
                            fixture.editor->advanceDisplayRange(2.0);
                            requireLayout(std::abs(fixture.displayRange() - 12.0f) < 0.001f,
                                "Q1 cut nodes must retain the nominal range despite hidden gain, target and mode flags");
                            requireLayout(std::abs(fixture.value("gain") - hiddenGain) < 0.001f
                                && std::abs(fixture.value("target_gain") - hiddenTarget) < 0.001f,
                                "Ignoring hidden cut gain must not overwrite stored gain or target parameters");
                        }
        set("slope", 12.0f);
        set("q", 40.0f);
        fixture.editor->advanceDisplayRange(2.0);
        requireLayout(std::abs(fixture.displayRange() - 30.0f) < 0.001f,
            "The visible Q40 cut node must expand the display range even though cut gain is hidden");
        set("q", 1.0f);
        fixture.editor->advanceDisplayRange(2.0);
        requireLayout(std::abs(fixture.displayRange() - 12.0f) < 0.001f,
            "Returning a cut to Q1 must contract the display despite retained hidden gain and enabled modes");
    }
    std::cout << "PASS cut auto-range ignores hidden gain/target and follows visible Q nodes (source regression)\n";
}
}

void runADIQGraphLayoutTests()
{
    testFloatingPanelGeometry();
    testShapeAndSelectionPresentation();
    testSpectralSlopeSelections();
    testPanelAvoidsDrag();
    testContinuousAutomaticRange();
    testAdvancedPagesFloatWithinGraph();
    testReactiveRangeFollowsAllBands();
    testCutRangeIgnoresHiddenGain();
}
