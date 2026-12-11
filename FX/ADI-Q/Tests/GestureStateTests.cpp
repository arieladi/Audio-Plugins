#include "PluginEditor.h"
#include "GraphInteraction.h"

#include <array>
#include <cmath>
#include <functional>
#include <iomanip>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <vector>

namespace
{
void require(bool condition, const char* message)
{
    if (!condition) throw std::runtime_error(message);
}

juce::Component* findGraph(juce::Component& component)
{
    if (component.getName() == "EQ graph") return &component;
    for (auto* child : component.getChildren())
        if (auto* graph = findGraph(*child)) return graph;
    return nullptr;
}

juce::MouseEvent mouseEvent(juce::Component& component, juce::Point<float> position,
                           juce::Point<float> start, int modifiers = 0, bool dragged = false, juce::int64 timestamp = 0)
{
    const auto now = timestamp == 0 ? juce::Time::getCurrentTime() : juce::Time(timestamp);
    return { juce::Desktop::getInstance().getMainMouseSource(), position,
        juce::ModifierKeys(modifiers | juce::ModifierKeys::leftButtonModifier), 1, 0, 0, 0, 0,
        &component, &component, now, start, now, 1, dragged };
}

struct BandValues
{
    float frequency = 1000.0f;
    float quality = 1.0f;
    float gain = 4.0f;
    float target = -3.0f;
    bool operator==(const BandValues&) const = default;
};

struct Fixture
{
    std::unique_ptr<ADIQAudioProcessor> processor = std::make_unique<ADIQAudioProcessor>();
    std::unique_ptr<ADIQAudioProcessorEditor> editor;
    juce::Component* graph = nullptr;

    Fixture()
    {
        processor->setRateAndBufferSizeDetails(48000, 256);
        processor->prepareToPlay(48000, 256);
        editor = std::make_unique<ADIQAudioProcessorEditor>(*processor);
        graph = findGraph(*editor);
        require(graph != nullptr, "Gesture state test graph is missing");
        require(editor->getDisplayRange() == 12.0f, "A fresh editor must begin at the nominal 12 dB range");
    }

    ~Fixture()
    {
        editor.reset();
        processor->releaseResources();
    }

    juce::RangedAudioParameter& parameter(const char* base, int index = 0)
    {
        auto* result = processor->parameters.getParameter(juce::String(base) + juce::String(index));
        require(result != nullptr, "Gesture state parameter is missing");
        return *result;
    }

    void set(const char* base, float physical, int index = 0)
    {
        auto& destination = parameter(base, index);
        destination.setValueNotifyingHost(destination.convertTo0to1(physical));
    }

    float get(const char* base, int index = 0)
    {
        auto& source = parameter(base, index);
        return source.convertFrom0to1(source.getValue());
    }

    BandValues values(int index = 0)
    {
        return { get("freq", index), get("q", index), get("gain", index), get("target_gain", index) };
    }

    juce::Point<float> node(int index = 0)
    {
        const auto plot = graph->getLocalBounds().toFloat().reduced(30, 14).withTrimmedBottom(26);
        const float halfHeight = std::floor(plot.getHeight() * 0.4f);
        const auto shape = static_cast<int>(get("filter_type", index));
        float height = get("gain", index);
        if (shape == 1 || shape == 3) height *= 0.5f;
        else if (shape == 2 || shape == 4)
        {
            const auto slope = get("slope", index) >= 0.0f ? get("slope", index)
                : 6.0f * static_cast<float>(zlp::POrder::kOrderArray[static_cast<size_t>(get("order", index))]);
            height = slope > 6.0f && slope <= 96.0f ? 30.0f * std::log(get("q", index)) / std::log(40.0f) : 0.0f;
        }
        else if (shape == 5 || shape == 6 || shape == 9) height = 0.0f;
        return { plot.getX() + std::log(get("freq", index) / 10.0f) / std::log(3000.0f) * plot.getWidth(),
            plot.getY() + halfHeight - height / editor->getDisplayRange() * halfHeight };
    }

    void configure(int shape = 5, BandValues band = {})
    {
        for (int index = 0; index < 24; ++index) set("filter_status", 0, index);
        set("filter_status", 2);
        set("filter_type", static_cast<float>(shape));
        set("freq", band.frequency);
        set("q", band.quality);
        set("gain", band.gain);
        set("target_gain", band.target);
        set("dynamic_on", 0);
        set("spectral_on", 0);
        set("order", 1);
        set("slope", -1);
        const auto position = node();
        graph->mouseDown(mouseEvent(*graph, position, position));
        graph->mouseUp(mouseEvent(*graph, position, position));
        processor->history.clear();
    }

    void down(juce::Point<float> start, int modifiers = 0)
    {
        graph->mouseDown(mouseEvent(*graph, start, start, modifiers));
    }

    void move(juce::Point<float> position, juce::Point<float> start, int modifiers = 0)
    {
        graph->mouseDrag(mouseEvent(*graph, position, start, modifiers, true));
    }

    void up(juce::Point<float> position, juce::Point<float> start, int modifiers = 0)
    {
        graph->mouseUp(mouseEvent(*graph, position, start, modifiers, true));
    }

    void drag(juce::Point<float> difference, int modifiers = 0)
    {
        const auto start = node();
        down(start, modifiers);
        move(start + difference, start, modifiers);
        up(start + difference, start, modifiers);
    }
};

void requireNearValues(const BandValues& actual, const BandValues& expected, const char* message)
{
    const bool matches = std::abs(actual.frequency - expected.frequency) < 0.02f
        && std::abs(actual.quality - expected.quality) < 0.002f
        && std::abs(actual.gain - expected.gain) < 0.02f
        && std::abs(actual.target - expected.target) < 0.02f;
    if (!matches)
        std::cerr << std::setprecision(9) << message << "\nActual: frequency=" << actual.frequency
            << " Q=" << actual.quality << " gain=" << actual.gain << " target=" << actual.target
            << "\nExpected: frequency=" << expected.frequency << " Q=" << expected.quality
            << " gain=" << expected.gain << " target=" << expected.target << '\n';
    require(matches, message);
}

void testReturnToOrigin(Fixture& fixture)
{
    for (const auto shape : { 0, 5 })
    {
        fixture.configure(shape);
        const auto before = fixture.values();
        const auto start = fixture.node();
        fixture.down(start);
        fixture.move(start + juce::Point<float>(80, -40), start);
        require(fixture.values() != before, "Node must move before return-to-origin test");
        fixture.move(start, start);
        fixture.up(start, start);
        require(fixture.values() == before, "Returning an active drag to its origin must restore both axes");
        require(!fixture.processor->history.canUndo(), "A drag returning exactly to its origin must not leave an undo action");
    }
}

void testModifierTransition(Fixture& fixture, Fixture& control, int initialModifiers, int finalModifiers)
{
    fixture.configure();
    const auto before = fixture.values();
    const auto start = fixture.node();
    const auto transitionPoint = start + juce::Point<float>(80, -40);
    fixture.down(start, initialModifiers);
    fixture.move(transitionPoint, start, initialModifiers);
    const auto atTransition = fixture.values();
    fixture.move(transitionPoint, start, finalModifiers);
    require(fixture.values() == atTransition, "Changing a held drag modifier without moving must not jump parameters");
    const juce::Point<float> continuedMovement { 32, -24 };
    fixture.move(transitionPoint + continuedMovement, start, finalModifiers);
    fixture.up(transitionPoint + continuedMovement, start, finalModifiers);
    const auto continued = fixture.values();

    const bool shiftChanged = ((initialModifiers ^ finalModifiers) & juce::ModifierKeys::shiftModifier) != 0;
    control.configure(5, shiftChanged ? atTransition : before);
    control.drag(shiftChanged ? continuedMovement : transitionPoint + continuedMovement - start, finalModifiers);
    const auto context = juce::String("After a modifier change, movement must continue from the current values (shape=5, initial=")
        + juce::String(initialModifiers) + ", final=" + juce::String(finalModifiers) + ")";
    requireNearValues(continued, control.values(), context.toRawUTF8());
    require(fixture.processor->history.undo() && fixture.values() == before,
        "A drag with modifier transitions must undo to its original values in one transaction");
    require(!fixture.processor->history.canUndo(), "Modifier changes must not split a drag into separate undo actions");
    require(fixture.processor->history.redo() && fixture.values() == continued,
        "Redo must restore the final values of a modifier-changing drag");
}

void testMovingModifierTransition(Fixture& fixture, Fixture& control, int initialModifiers, int finalModifiers)
{
    fixture.configure(0);
    const auto before = fixture.values();
    const auto start = fixture.node();
    const auto firstPosition = start + juce::Point<float>(60, -20);
    const auto transitionPosition = firstPosition + juce::Point<float>(30, -18);
    const juce::Point<float> continuedMovement { 20, -12 };
    const auto plot = fixture.graph->getLocalBounds().toFloat().reduced(30, 14).withTrimmedBottom(26);
    const auto frequencyAt = [&](float horizontalPixels)
    {
        return fixture.parameter("freq").getNormalisableRange().snapToLegalValue(
            before.frequency * std::exp(horizontalPixels / plot.getWidth() * std::log(3000.0f)));
    };
    const bool shiftChanged = ((initialModifiers ^ finalModifiers) & juce::ModifierKeys::shiftModifier) != 0;
    const float finalScale = (finalModifiers & juce::ModifierKeys::shiftModifier) != 0 ? 0.1f : 1.0f;
    fixture.down(start, initialModifiers);
    fixture.move(firstPosition, start, initialModifiers);
    const auto beforeTransition = fixture.values();
    fixture.move(transitionPosition, start, finalModifiers);
    const auto atTransition = fixture.values();
    auto expectedTransition = beforeTransition;
    if (!shiftChanged) expectedTransition.frequency = frequencyAt(90.0f * finalScale);
    requireNearValues(atTransition, expectedTransition,
        "A moving modifier transition must consume its vertical movement and only retain frequency movement for a mode-only change");

    fixture.move(transitionPosition + continuedMovement, start, finalModifiers);
    fixture.up(transitionPosition + continuedMovement, start, finalModifiers);
    const auto continued = fixture.values();
    control.configure(0, atTransition);
    control.drag(continuedMovement, finalModifiers);
    auto expectedContinued = control.values();
    if (!shiftChanged) expectedContinued.frequency = frequencyAt(110.0f * finalScale);
    requireNearValues(continued, expectedContinued,
        "Movement after a modifier-changing event must start from the consumed event's anchor");
    require(fixture.processor->history.undo() && fixture.values() == before
        && !fixture.processor->history.canUndo(), "Moving modifier transitions must remain one complete undoable drag");
    require(fixture.processor->history.redo() && fixture.values() == continued,
        "Redo must restore the completed moving-modifier gesture");
}

void testAccumulatedAxisLock(Fixture& fixture, Fixture& control)
{
    fixture.configure();
    const auto before = fixture.values();
    const auto start = fixture.node();
    const int modifiers = juce::ModifierKeys::altModifier;
    fixture.down(start, modifiers);
    fixture.move(start + juce::Point<float>(100, 20), start, modifiers);
    require(fixture.get("freq") > before.frequency && fixture.get("q") == before.quality,
        "The first horizontal-dominant Alt movement must lock the Q axis");
    fixture.move(start + juce::Point<float>(200, 200), start);
    fixture.move(start + juce::Point<float>(10, 90), start, modifiers);
    control.configure(5, before);
    control.drag({ 10, 0 });
    requireNearValues(fixture.values(), control.values(),
        "Alt locking must retain its accumulated maximum and ignore intervening movement while Alt is released");
    fixture.move(start + juce::Point<float>(10, 110), start, modifiers);
    control.configure(5, before);
    control.drag({ 0, 110 });
    requireNearValues(fixture.values(), control.values(),
        "Alt locking must change axes only after the other accumulated displacement becomes dominant");
    fixture.move(start + juce::Point<float>(10, 110), start);
    fixture.up(start + juce::Point<float>(10, 110), start);
    control.configure(5, before);
    control.drag({ 10, 110 });
    requireNearValues(fixture.values(), control.values(),
        "Releasing Alt must restore the unlocked displacement relative to the original drag anchor");
    require(fixture.processor->history.undo() && fixture.values() == before
        && !fixture.processor->history.canUndo(), "Changing Alt locks must remain one coherent undo transaction");
}

void testMeasuredWheelPaths()
{
    for (const float slope : { 6.0f, 12.0f, 35.9f, 36.0f, 40.0f, 48.0f, 72.0f, 96.0f })
        require(std::abs(adiq::slopeFromWheelPosition(adiq::wheelPositionFromSlope(slope)) - slope) < 0.0001f,
            "Piecewise slope wheel coordinates must round-trip through segment boundaries");
    require(std::abs(adiq::slopeFromWheelPosition(adiq::wheelPositionFromSlope(12.0f) + 0.001f) - 12.06f) < 0.0001f,
        "Fine cut slope at 200 ms must advance by 0.06 dB/oct below 36");
    require(std::abs(adiq::slopeFromWheelPosition(adiq::wheelPositionFromSlope(48.0f) + 0.001f) - 48.24f) < 0.0001f,
        "Fine cut slope above 48 must use its wider normalized segment");
    Fixture fixture;
    fixture.configure(0, { 1000, 1, 6, 6 });
    juce::MouseWheelDetails wheel {};
    wheel.deltaY = 120.0f / 512.0f;
    const auto send = [&](int modifiers, juce::int64 time)
    {
        const auto position = fixture.node();
        fixture.graph->mouseWheelMove(mouseEvent(*fixture.graph, position, position, modifiers, false, time), wheel);
    };
    send(0, 1000);
    require(std::abs(fixture.get("q") - std::pow(40.0f, -0.008f)) < 0.0001f,
        "First bell wheel notch must reduce Q to approximately 0.971");
    fixture.set("q", 1);
    send(juce::ModifierKeys::commandModifier, 1500);
    require(std::abs(fixture.get("gain") - 6.024f) < 0.002f, "First gain wheel notch must add 0.024 dB");
    send(juce::ModifierKeys::commandModifier, 1700);
    require(std::abs(fixture.get("gain") - 6.084f) < 0.002f, "Gain wheel at 200 ms must add 0.06 dB");
    send(juce::ModifierKeys::altModifier, 1900);
    require(std::abs(fixture.get("target_gain") - 6.06f) < 0.002f && fixture.get("dynamic_on") == 0,
        "Range wheel must add 0.06 dB without enabling dynamics");
    send(juce::ModifierKeys::commandModifier | juce::ModifierKeys::shiftModifier, 2400);
    require(std::abs(fixture.get("gain") - 6.084f) < 0.0001f,
        "Shift plus Ctrl wheel must leave gain unchanged");
    const auto before = fixture.values();
    fixture.graph->mouseWheelMove(mouseEvent(*fixture.graph, { 40, 30 }, { 40, 30 }, 0, false, 2100), wheel);
    require(fixture.values() == before, "Empty graph wheel must not edit selected bands");
    fixture.configure(2, { 1000, 1, 0, 0 });
    struct SlopeWrites final : juce::AudioProcessorParameter::Listener
    {
        juce::RangedAudioParameter& parameter;
        std::vector<float> values;
        explicit SlopeWrites(juce::RangedAudioParameter& source) : parameter(source) { parameter.addListener(this); }
        ~SlopeWrites() override { parameter.removeListener(this); }
        void parameterValueChanged(int, float value) override { values.push_back(parameter.convertFrom0to1(value)); }
        void parameterGestureChanged(int, bool) override {}
    } slopeWrites(fixture.parameter("slope"));
    send(0, 3000);
    require(std::abs(fixture.get("slope") - 18.0f) < 0.01f, "Cut wheel up must step from 12 to 18");
    wheel.deltaY = -wheel.deltaY;
    send(0, 3500);
    send(0, 4000);
    send(0, 4500);
    const auto finalSlope = fixture.get("slope") >= 0 ? fixture.get("slope")
        : 6.0f * static_cast<float>(zlp::POrder::kOrderArray[static_cast<size_t>(fixture.get("order"))]);
    require(std::abs(finalSlope - 6.0f) < 0.01f, "Cut wheel down must stop at 6");
    require(slopeWrites.values.size() == 3 && std::abs(slopeWrites.values[0] - 18.0f) < 0.01f
        && std::abs(slopeWrites.values[1] - 12.0f) < 0.01f && std::abs(slopeWrites.values[2] - 6.0f) < 0.01f,
        "Discrete cut wheel must publish only the final physical slope for each step");
    fixture.configure(0, { 1000, 1, -11, -11 });
    fixture.editor->setVisible(true);
    const auto lowNode = fixture.node();
    const auto editorPoint = fixture.editor->getLocalPoint(fixture.graph, lowNode.roundToInt());
    require(fixture.editor->getComponentAt(editorPoint) != nullptr
        && fixture.editor->getComponentAt(editorPoint)->getName() == "EQ node overlay",
        "Selected low node must not be covered by the band controls");
    fixture.configure(0, { 1000, 1, 6, 6 });
    fixture.set("filter_status", 2, 1);
    fixture.set("filter_type", 0, 1);
    fixture.set("freq", 200, 1);
    fixture.set("q", 1, 1);
    fixture.set("gain", -11, 1);
    fixture.set("target_gain", -11, 1);
    // Host writes update the model synchronously; floating geometry updates on
    // the next UI pass. Run that component pass without creating a native peer.
    fixture.editor->resized();
    const auto unselectedNode = fixture.node(1);
    const auto unselectedPoint = fixture.editor->getLocalPoint(fixture.graph, unselectedNode.roundToInt());
    auto* overlay = fixture.editor->getComponentAt(unselectedPoint);
    require(overlay != nullptr && overlay->getName() == "EQ node overlay",
        "Unselected low nodes must remain directly selectable beside floating controls");
    const auto selectedPoint = fixture.editor->getLocalPoint(fixture.graph, fixture.node().roundToInt());
    require(fixture.editor->getComponentAt(selectedPoint) != nullptr
        && fixture.editor->getComponentAt(selectedPoint)->getName() == "EQ node overlay",
        "Avoiding a low unselected node must keep the selected node directly accessible too");
    std::function<juce::Component*(juce::Component&)> findFrequency = [&](juce::Component& component) -> juce::Component*
    {
        if (component.getTitle() == "Frequency") return &component;
        for (auto* child : component.getChildren()) if (auto* result = findFrequency(*child)) return result;
        return nullptr;
    };
    auto* frequencyControl = findFrequency(*fixture.editor);
    require(frequencyControl != nullptr, "The floating Frequency control must be available");
    const auto knobPoint = fixture.editor->getLocalPoint(frequencyControl, frequencyControl->getLocalBounds().getCentre());
    auto* knobTarget = fixture.editor->getComponentAt(knobPoint);
    require(knobTarget != nullptr && (knobTarget == frequencyControl || frequencyControl->isParentOf(knobTarget)),
        "The node overlay must not steal initial clicks on floating knob controls");
    overlay->mouseDown(mouseEvent(*overlay, unselectedNode, unselectedNode, juce::ModifierKeys::commandModifier));
    overlay->mouseUp(mouseEvent(*overlay, unselectedNode, unselectedNode, juce::ModifierKeys::commandModifier));
    overlay->mouseDown(mouseEvent(*overlay, unselectedNode, unselectedNode));
    const auto destination = unselectedNode + juce::Point<float>(0, -30);
    overlay->mouseDrag(mouseEvent(*overlay, destination, unselectedNode, 0, true));
    overlay->mouseUp(mouseEvent(*overlay, destination, unselectedNode, 0, true));
    require(fixture.get("gain", 1) > -11 && fixture.get("gain") < 6,
        "Dragging a low selected band must move both gains toward zero");
    require(std::abs(fixture.get("gain", 1) / -11.0f - fixture.get("gain") / 6.0f) < 0.0001f,
        "Mixed-sign selected gains must share one proportional factor");
}

void testNodeReadoutPlacement()
{
    for (const auto plot : { juce::Rectangle<float>(30, 14, 840, 450),
                             juce::Rectangle<float>(30, 14, 1040, 590) })
    {
        const auto centre = plot.getCentre();
        const auto positive = adiq::nodeReadoutPlacement(centre, plot, false);
        const auto negative = adiq::nodeReadoutPlacement(centre, plot, true);
        require(!positive.below && positive.bounds.getBottom() == centre.y - 14.0f
            && negative.below && negative.bounds.getY() == centre.y + 14.0f,
            "Node readout must appear above positive nodes and below negative nodes with a clear pointer gap");
        require(positive.bounds.getWidth() == 124.0f && positive.bounds.getHeight() == 72.0f
            && negative.bounds.getWidth() == positive.bounds.getWidth()
            && negative.bounds.getHeight() == positive.bounds.getHeight(),
            "Node readout must use one compact four-line card for either gain sign");
        require(positive.pointerTip == centre.translated(0.0f, -7.0f)
            && negative.pointerTip == centre.translated(0.0f, 7.0f),
            "Readout pointers must touch the node rim in either direction");
        for (const auto horizontal : { plot.getX(), centre.x, plot.getRight() })
            for (const bool preferBelow : { false, true })
            {
                const auto upper = adiq::nodeReadoutPlacement({ horizontal, plot.getY() + 10.0f }, plot, preferBelow);
                const auto lower = adiq::nodeReadoutPlacement({ horizontal, plot.getBottom() - 10.0f }, plot, preferBelow);
                require(upper.below && !lower.below && plot.contains(upper.bounds) && plot.contains(lower.bounds),
                    "Readout must flip away from vertical edges and remain inside both horizontal plot edges");
                require(upper.pointerTip.x == horizontal && lower.pointerTip.x == horizontal,
                    "Clamped cards must keep their pointer attached to the node at horizontal edges");
            }
        const float halfHeight = std::floor(plot.getHeight() * 0.4f);
        const auto gainBounds = plot.withBottom(plot.getY() + 2.0f * halfHeight);
        const juce::Point<float> lowNode { centre.x, plot.getY() + halfHeight + 11.5f / 12.0f * halfHeight };
        const auto lowReadout = adiq::nodeReadoutPlacement(lowNode, gainBounds, true);
        require(!lowReadout.below && gainBounds.contains(lowReadout.bounds)
            && lowReadout.bounds.getBottom() < lowNode.y,
            "Readout near the lowest visible gain tick must flip above, not enter the hint strip");
        require(lowReadout.pointerTip == lowNode.translated(0.0f, -7.0f),
            "Flipped readout pointer must remain attached to the low node");
    }
    const juce::Rectangle<float> smallPlot(10, 20, 90, 60);
    const auto constrained = adiq::nodeReadoutPlacement(smallPlot.getCentre(), smallPlot, true);
    require(smallPlot.contains(constrained.bounds), "Readout must remain bounded even when the plot is smaller than the card");
    for (const auto height : { 266.0f, 366.0f, 666.0f })
    {
        const juce::Rectangle<float> plot(30.0f, 14.0f, 1040.0f, height);
        const float halfHeight = std::floor(height * 0.4f);
        for (const float gain : { 5.75f, -5.01f })
            for (const float horizontal : { plot.getX(), plot.getCentreX(), plot.getRight() })
            {
                const juce::Point<float> anchor(horizontal, plot.getY() + halfHeight - gain / 12.0f * halfHeight);
                const auto placement = adiq::nodeReadoutPlacement(anchor, plot, gain < 0.0f, 174.0f, 74.0f, 60.0f);
                const float available = gain < 0.0f ? plot.getBottom() - anchor.y - 14.0f : anchor.y - 14.0f - plot.getY();
                require(plot.contains(placement.bounds), "Compact readouts must fit the full graph at every tested size and frequency edge");
                if (available >= 60.0f)
                {
                    require(placement.below == (gain < 0.0f),
                        "Readouts must remain outside the gain contour whenever their compact height fits the preferred side");
                    require(placement.bounds.getHeight() >= 60.0f && placement.bounds.getHeight() <= 74.0f,
                        "Readout compaction must preserve readable minimum height instead of flipping over the curve");
                }
                require(placement.below ? placement.bounds.getY() >= anchor.y + 14.0f
                    : placement.bounds.getBottom() <= anchor.y - 14.0f,
                    "Compact readouts must retain the node clearance on either side");
            }
    }
    const juce::Rectangle<float> compactPlot(30.0f, 14.0f, 1040.0f, 366.0f);
    const juce::Point<float> constrainedAbove(compactPlot.getCentreX(), compactPlot.getY() + 80.0f);
    const auto preferred = adiq::nodeReadoutPlacement(constrainedAbove, compactPlot, false, 174.0f, 74.0f, 60.0f);
    require(!preferred.below && preferred.bounds.getHeight() == 66.0f,
        "A card with a readable compact fit above the node must not choose the roomier opposite side");
}

void testTimedWheel()
{
    Fixture fixture;
    fixture.configure(5);
    const auto position = fixture.node();
    fixture.down(position);
    fixture.up(position, position);
    juce::MouseWheelDetails wheel {};
    wheel.deltaY = 120.0f / 512.0f;
    const auto normalized = [](float quality) { return 0.5f + std::log(quality) / (2.0f * std::log(40.0f)); };
    auto before = normalized(fixture.get("q"));
    for (const auto& sample : { std::pair<juce::int64, float>{ 1000, 0.004f }, { 1050, 0.04f }, { 1055, 0.2f }, { 2055, 0.004f } })
    {
        fixture.graph->mouseWheelMove(mouseEvent(*fixture.graph, position, position, 0, false, sample.first), wheel);
        const auto after = normalized(fixture.get("q"));
        require(std::abs(after - before - sample.second) < 0.00001f, "Wheel must accelerate with bounded event timing");
        before = after;
    }
    fixture.graph->mouseWheelMove(mouseEvent(*fixture.graph, position, position, juce::ModifierKeys::shiftModifier, false, 2105), wheel);
    require(std::abs(normalized(fixture.get("q")) - before - 0.004f) < 0.00001f,
        "Fine wheel must scale normalized velocity by one tenth");
    before = normalized(fixture.get("q"));
    wheel.isReversed = true;
    fixture.graph->mouseWheelMove(mouseEvent(*fixture.graph, position, position, 0, false, 2605), wheel);
    require(std::abs(normalized(fixture.get("q")) - before + 0.004f) < 0.00001f,
        "Reversed wheel devices must retain their direction compensation");
    before = normalized(fixture.get("q"));
    wheel.isReversed = false;
    wheel.deltaY = -120.0f / 512.0f;
    fixture.graph->mouseWheelMove(mouseEvent(*fixture.graph, position, position, 0, false, 3105), wheel);
    require(std::abs(normalized(fixture.get("q")) - before + 0.004f) < 0.00001f,
        "Opposite wheel input must reverse the equal-duration normalized Q step");
}

struct GestureObserver final : juce::AudioProcessorParameter::Listener
{
    explicit GestureObserver(juce::AudioProcessorParameter& observed) : parameter(observed)
    {
        parameter.addListener(this);
    }

    ~GestureObserver() override { parameter.removeListener(this); }
    void parameterValueChanged(int, float) override {}
    void parameterGestureChanged(int, bool starting) override
    {
        if (starting)
        {
            ++depth;
            if (depth > 1) nested = true;
        }
        else
        {
            --depth;
            if (depth < 0) unbalanced = true;
        }
    }

    juce::AudioProcessorParameter& parameter;
    int depth = 0;
    bool nested = false;
    bool unbalanced = false;
};

struct TouchObserver final : juce::AudioProcessorParameter::Listener
{
    explicit TouchObserver(juce::AudioProcessorParameter& source) : parameter(source) { parameter.addListener(this); }
    ~TouchObserver() override { parameter.removeListener(this); }
    void parameterValueChanged(int, float value) override
    {
        events.push_back(0);
        values.push_back(value);
    }
    void parameterGestureChanged(int, bool starting) override
    {
        events.push_back(starting ? 1 : 2);
        depth += starting ? 1 : -1;
        require(depth >= 0 && depth <= 1, "Lazy host touches must remain balanced and unnested per parameter");
        if (onGesture) onGesture(starting);
    }
    juce::AudioProcessorParameter& parameter;
    std::vector<int> events;
    std::vector<float> values;
    std::function<void(bool)> onGesture;
    int depth = 0;
};

void testLazyHostTouches()
{
    juce::AudioParameterFloat first(juce::ParameterID("first", 1), "First", juce::NormalisableRange<float>(0.0f, 1.0f), 0.25f);
    juce::AudioParameterFloat second(juce::ParameterID("second", 1), "Second", juce::NormalisableRange<float>(0.0f, 1.0f), 0.5f);
    juce::AudioParameterFloat untouched(juce::ParameterID("untouched", 1), "Untouched", juce::NormalisableRange<float>(0.0f, 1.0f), 0.75f);
    ParameterHistory history;
    TouchObserver firstObserver(first), secondObserver(second), untouchedObserver(untouched);
    auto gesture = history.begin("Allowed parameters", { &first, &second, &untouched, &first, nullptr });
    require(firstObserver.events.empty() && secondObserver.events.empty() && untouchedObserver.events.empty(),
        "Opening an undo transaction must not begin touches on its allowed parameters");
    require(gesture->setValue(first, 0.25f) && firstObserver.events.empty() && !gesture->hasChanges(),
        "An unchanged edit must not write, touch or mark its transaction changed");
    first.setValueNotifyingHost(0.4f);
    firstObserver.events.clear();
    firstObserver.values.clear();
    require(gesture->setValue(first, 0.4f) && firstObserver.events.empty() && !gesture->hasChanges(),
        "An external change while typing must not become an undo action when the entered value already matches");
    require(gesture->setValue(first, 0.6f) && firstObserver.events == std::vector<int> { 1, 0 },
        "The first actual change must begin its host touch immediately before its value write");
    require(gesture->setValue(first, 0.6f) && firstObserver.events == std::vector<int> { 1, 0 },
        "A repeated unchanged edit must not add values or gesture events");
    require(gesture->setValue(second, 0.7f) && secondObserver.events == std::vector<int> { 1, 0 },
        "Each changed parameter must begin independently when it first changes");
    gesture.reset();
    require(firstObserver.events == std::vector<int> { 1, 0, 2 }
        && secondObserver.events == std::vector<int> { 1, 0, 2 } && untouchedObserver.events.empty(),
        "Finishing a transaction must end only the host touches that actually began");
    require(history.undo() && first.get() == 0.4f && second.get() == 0.5f && !history.canUndo(),
        "Grouped undo must restore first-write snapshots without undoing automation received while typing");
    require(history.redo() && first.get() == 0.6f && second.get() == 0.7f
        && untouchedObserver.events.empty(), "Redo must restore changed parameters without touching allowed-only parameters");
    history.clear();
    firstObserver.events.clear();
    firstObserver.values.clear();
    gesture = history.begin("Return to origin", { &first, &second });
    require(gesture->setValue(first, 0.8f) && gesture->setValue(first, 0.6f),
        "A changed gesture must be able to return to its original value");
    gesture.reset();
    require(firstObserver.events == std::vector<int> { 1, 0, 0, 2 } && !history.canUndo(),
        "Returning to origin must close the real touch but not leave an empty undo action");
    firstObserver.events.clear();
    gesture = history.begin("Touched external return", { &first });
    require(gesture->setValue(first, 0.8f), "The external-return fixture must first touch its parameter");
    first.setValueNotifyingHost(0.6f);
    require(gesture->setValue(first, 0.6f) && !gesture->hasChanges(),
        "An unchanged edit of an already touched parameter must refresh its final undo value");
    gesture.reset();
    require(firstObserver.events == std::vector<int> { 1, 0, 0, 2 } && !history.canUndo(),
        "An external return followed by an unchanged edit must not retain a stale redo endpoint");
    firstObserver.events.clear();
    gesture = history.begin("Unchanged pending editor", { &first, &second });
    int pendingCalls = 0;
    history.setPendingGesture(*gesture, [&] { ++pendingCalls; gesture.reset(); });
    history.clearForRestore([] {});
    require(!gesture->isValid() && !gesture->setValue(first, 0.9f) && firstObserver.events.empty(),
        "Restore must invalidate an unchanged editor without inventing touches or permitting stale writes");
    history.flushPendingGesture();
    gesture.reset();
    require(pendingCalls == 0 && !history.canUndo(), "Restore must discard the stale pending editor callback and empty undo state");
}

void testLazyBeginRestore()
{
    for (const bool nested : { false, true })
    {
        juce::AudioParameterFloat first(juce::ParameterID("first", 1), "First", juce::NormalisableRange<float>(0.0f, 1.0f), 0.25f);
        juce::AudioParameterFloat second(juce::ParameterID("second", 1), "Second", juce::NormalisableRange<float>(0.0f, 1.0f), 0.5f);
        juce::AudioParameterFloat untouched(juce::ParameterID("untouched", 1), "Untouched", juce::NormalisableRange<float>(0.0f, 1.0f), 0.75f);
        ParameterHistory history;
        TouchObserver firstObserver(first), secondObserver(second), untouchedObserver(untouched);
        auto gesture = history.begin("Restore at first begin", { &first, &second, &untouched });
        const auto restore = [&]
        {
            history.clearForRestore([&]
            {
                first.setValueNotifyingHost(0.1f);
                second.setValueNotifyingHost(0.2f);
            });
        };
        secondObserver.onGesture = [&](bool starting) { if (starting) restore(); };
        firstObserver.onGesture = [&](bool starting)
        {
            if (!starting) return;
            if (nested) require(!gesture->setValue(second, 0.8f), "Nested first-begin restore must invalidate the nested write");
            else restore();
        };
        require(!gesture->setValue(first, 0.6f) && !gesture->isValid(),
            "A restore from the first host-begin callback must prevent the interrupted write");
        gesture.reset();
        require(firstObserver.events == std::vector<int> { 1, 0, 2 }
            && secondObserver.events == (nested ? std::vector<int> { 1, 0, 2 } : std::vector<int> { 0 })
            && untouchedObserver.events.empty(),
            "Nested begin callbacks must defer matching ends until all begins unwind without touching allowed-only parameters");
        require(firstObserver.values == std::vector<float> { 0.1f } && secondObserver.values == std::vector<float> { 0.2f }
            && first.get() == 0.1f && second.get() == 0.2f && !history.canUndo(),
            "Only restored values may be published after a first-begin callback invalidates the edit");
    }
}

void testNodeTouchScope(Fixture& fixture)
{
    const std::array<const char*, 7> names { "freq", "gain", "q", "target_gain", "order", "slope", "dynamic_on" };
    for (const auto movement : { juce::Point<float>(0, 0), { 30, 0 }, { 0, -30 } })
    {
        fixture.configure(0, { 1234.567f, 1.0f, 6.0f, -3.0f });
        std::vector<std::unique_ptr<TouchObserver>> observers;
        for (const auto* name : names) observers.push_back(std::make_unique<TouchObserver>(fixture.parameter(name)));
        fixture.drag(movement);
        for (size_t index = 0; index < names.size(); ++index)
        {
            const bool changed = (movement.x != 0 && index == 0) || (movement.y != 0 && (index == 1 || index == 3));
            require(observers[index]->events == (changed ? std::vector<int> { 1, 0, 2 } : std::vector<int> {}),
                "Node edits must touch only changed axes, retaining distinct gain and absolute-target writes");
        }
        require(fixture.processor->history.canUndo() == (movement != juce::Point<float>()),
            "A stationary node click must stay outside undo while a real axis drag remains undoable");
    }
    fixture.configure(0, { 1234.567f, 1.0f, 6.0f, -3.0f });
    auto& frequency = fixture.parameter("freq");
    TouchObserver observer(frequency);
    auto gesture = fixture.processor->history.begin("Physical echo", { &frequency });
    const auto initial = frequency.getValue();
    require(gesture->setValue(frequency, frequency.convertFrom0to1(initial)), "An unchanged physical echo remains a valid edit");
    gesture.reset();
    fixture.processor->history.setValue(frequency, frequency.convertFrom0to1(initial));
    require(observer.events.empty() && frequency.getValue() == initial && !fixture.processor->history.canUndo(),
        "Physical readback must not create a normalized round-trip write or host touch");
}

void testWheelDuringDrag(Fixture& fixture, Fixture& control)
{
    fixture.configure();
    const auto before = fixture.values();
    std::vector<std::unique_ptr<GestureObserver>> observers;
    for (const auto* base : { "freq", "q", "gain", "target_gain", "order", "slope", "dynamic_on" })
        observers.push_back(std::make_unique<GestureObserver>(fixture.parameter(base)));
    const auto start = fixture.node();
    const auto wheelPoint = start + juce::Point<float>(60, -40);
    fixture.down(start);
    fixture.move(wheelPoint, start);
    const auto beforeWheel = fixture.values();
    juce::MouseWheelDetails wheel {};
    wheel.deltaY = 0.1f;
    fixture.graph->mouseWheelMove(mouseEvent(*fixture.graph, wheelPoint, start, 0, true), wheel);
    const auto afterWheel = fixture.values();
    require(afterWheel.quality > beforeWheel.quality && afterWheel.frequency == beforeWheel.frequency,
        "Wheel while a notch is held must change Q without moving its frequency");
    const juce::Point<float> continuedMovement { 24, -20 };
    fixture.move(wheelPoint + continuedMovement, start);
    fixture.up(wheelPoint + continuedMovement, start);
    const auto after = fixture.values();

    control.configure(5, afterWheel);
    control.drag(continuedMovement);
    requireNearValues(after, control.values(), "Continuing a held drag must preserve and build on its wheel adjustment");
    for (const auto& observer : observers)
        require(observer->depth == 0 && !observer->nested && !observer->unbalanced,
            "Wheel during a drag must not nest or unbalance host parameter gestures");
    require(fixture.processor->history.undo() && fixture.values() == before
        && !fixture.processor->history.canUndo(), "One undo must restore the complete drag including wheel edits");
    require(fixture.processor->history.redo() && fixture.values() == after
        && !fixture.processor->history.canRedo(), "One redo must restore the complete drag including wheel edits");
}

void testWheelThenRelease(Fixture& fixture)
{
    fixture.configure();
    const auto before = fixture.values();
    const auto start = fixture.node();
    const auto destination = start + juce::Point<float>(60, -40);
    fixture.down(start);
    fixture.move(destination, start);
    juce::MouseWheelDetails wheel {};
    wheel.deltaY = 0.1f;
    fixture.graph->mouseWheelMove(mouseEvent(*fixture.graph, destination, start, 0, true), wheel);
    const auto afterWheel = fixture.values();
    fixture.up(destination, start);
    require(fixture.values() == afterWheel, "Releasing immediately after a wheel edit must retain that edit");
    require(fixture.processor->history.undo() && fixture.values() == before
        && !fixture.processor->history.canUndo(), "Wheel followed by release must remain one undoable gesture");
    require(fixture.processor->history.redo() && fixture.values() == afterWheel,
        "Redo must not lose the final wheel edit of a drag");
}

void testWheelKeepsDragSelection(Fixture& fixture)
{
    fixture.configure();
    const auto before = fixture.values();
    const auto start = fixture.node();
    const auto destination = start + juce::Point<float>(60, -40);
    fixture.down(start);
    fixture.move(destination, start);
    const auto plot = fixture.graph->getLocalBounds().toFloat().reduced(30, 14).withTrimmedBottom(26);
    fixture.set("filter_type", 0, 1);
    fixture.set("freq", fixture.get("freq"), 1);
    fixture.set("gain", 40.0f / std::floor(plot.getHeight() * 0.4f) * fixture.editor->getDisplayRange(), 1);
    fixture.set("filter_status", 2, 1);
    const auto otherBefore = fixture.values(1);
    const auto beforeWheel = fixture.values();
    juce::MouseWheelDetails wheel {};
    wheel.deltaY = 0.1f;
    fixture.graph->mouseWheelMove(mouseEvent(*fixture.graph, destination, start, 0, true), wheel);
    require(fixture.values(1) == otherBefore && fixture.get("q") > beforeWheel.quality,
        "Wheel during an active drag must not retarget a different node under the cursor");
    fixture.move(destination + juce::Point<float>(20, -20), start);
    fixture.up(destination + juce::Point<float>(20, -20), start);
    require(fixture.values(1) == otherBefore && fixture.get("freq") > beforeWheel.frequency,
        "Continued dragging must retain the original selected band after wheel input");
    require(fixture.processor->history.undo() && fixture.values() == before && fixture.values(1) == otherBefore,
        "Undoing a held-wheel drag must not change an unselected band");
}

void testShortcutClicks(Fixture& fixture)
{
    fixture.configure(0);
    const auto before = fixture.values();
    auto start = fixture.node();
    fixture.down(start, juce::ModifierKeys::altModifier);
    fixture.graph->mouseUp(mouseEvent(*fixture.graph, start, start, juce::ModifierKeys::altModifier));
    require(fixture.get("filter_status") == 1 && fixture.values() == before,
        "An Alt-click must remain a bypass action, not a node drag");
    require(fixture.processor->history.undo() && fixture.get("filter_status") == 2
        && !fixture.processor->history.canUndo(), "Alt-click bypass must be a single undo action");

    fixture.configure(0);
    start = fixture.node();
    const int shapeModifiers = juce::ModifierKeys::commandModifier | juce::ModifierKeys::altModifier;
    fixture.down(start, shapeModifiers);
    fixture.graph->mouseUp(mouseEvent(*fixture.graph, start, start, shapeModifiers));
    require(fixture.get("filter_type") == 1 && fixture.values() == before,
        "Ctrl-Alt-click must retain its shape shortcut without starting a Q drag");
    require(fixture.processor->history.undo() && fixture.get("filter_type") == 0
        && !fixture.processor->history.canUndo(), "Shape shortcut must remain a single undo action");

    fixture.configure(0);
    start = fixture.node();
    const auto previousOrder = fixture.get("order");
    const int slopeModifiers = juce::ModifierKeys::altModifier | juce::ModifierKeys::shiftModifier;
    fixture.down(start, slopeModifiers);
    fixture.graph->mouseUp(mouseEvent(*fixture.graph, start, start, slopeModifiers));
    require(fixture.get("order") != previousOrder && fixture.values() == before,
        "Alt-Shift-click must retain its slope shortcut without starting a fine drag");
    require(fixture.processor->history.undo() && fixture.get("order") == previousOrder
        && !fixture.processor->history.canUndo(), "Slope shortcut must remain a single undo action");
}
}

void runADIQGestureStateTests()
{
    testLazyHostTouches();
    testLazyBeginRestore();
    testNodeReadoutPlacement();
    testMeasuredWheelPaths();
    testTimedWheel();
    Fixture fixture;
    Fixture control;
    testNodeTouchScope(fixture);
    testReturnToOrigin(fixture);
    testModifierTransition(fixture, control, 0, juce::ModifierKeys::shiftModifier);
    testModifierTransition(fixture, control, juce::ModifierKeys::shiftModifier, 0);
    testModifierTransition(fixture, control, 0, juce::ModifierKeys::commandModifier);
    testModifierTransition(fixture, control, juce::ModifierKeys::commandModifier, 0);
    testMovingModifierTransition(fixture, control, 0, juce::ModifierKeys::shiftModifier);
    testMovingModifierTransition(fixture, control, juce::ModifierKeys::shiftModifier, 0);
    testMovingModifierTransition(fixture, control, 0, juce::ModifierKeys::commandModifier);
    testMovingModifierTransition(fixture, control, juce::ModifierKeys::commandModifier, 0);
    testMovingModifierTransition(fixture, control, 0,
        juce::ModifierKeys::commandModifier | juce::ModifierKeys::shiftModifier);
    testMovingModifierTransition(fixture, control,
        juce::ModifierKeys::commandModifier | juce::ModifierKeys::shiftModifier, 0);
    testAccumulatedAxisLock(fixture, control);
    testWheelDuringDrag(fixture, control);
    testWheelThenRelease(fixture);
    testWheelKeepsDragSelection(fixture);
    testShortcutClicks(fixture);
    std::cout << "ADI-Q gesture state tests passed (origin, live modifiers, held wheel, host gestures, undo/redo, shortcuts).\n";
}
