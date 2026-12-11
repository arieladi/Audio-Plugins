#include "PluginEditor.h"
#include "PresetStore.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <memory>
#include <stdexcept>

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
                           juce::Point<float> start, int modifiers = 0, bool dragged = false)
{
    const auto now = juce::Time::getCurrentTime();
    return { juce::Desktop::getInstance().getMainMouseSource(), position,
        juce::ModifierKeys(modifiers | juce::ModifierKeys::leftButtonModifier), 1, 0, 0, 0, 0,
        &component, &component, now, start, now, 1, dragged };
}

juce::Point<float> graphPoint(juce::Component& graph, float frequency, float gain, float displayRange)
{
    const auto plot = graph.getLocalBounds().toFloat().reduced(30, 14).withTrimmedBottom(26);
    const float halfHeight = std::floor(plot.getHeight() * 0.4f);
    return { plot.getX() + std::log(frequency / 10.0f) / std::log(3000.0f) * plot.getWidth(),
        plot.getY() + halfHeight - gain / displayRange * halfHeight };
}

float expectedQuality(float initial, float normalisedDelta)
{
    return juce::jlimit(0.025f, 40.0f, std::exp(std::log(initial) + 2.0f * std::log(40.0f) * normalisedDelta));
}

void requireQuality(float actual, float expected, const char* message)
{
    require(std::abs(actual - expected) <= std::max(0.000002f, expected * 0.000004f), message);
}

struct BandValues
{
    float frequency;
    float quality;
    float gain;
    float target;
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
        require(graph != nullptr, "Node drag test graph is missing");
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
        require(result != nullptr, "Node drag test parameter is missing");
        return *result;
    }

    void set(const char* base, float value, int index = 0)
    {
        auto& destination = parameter(base, index);
        destination.setValueNotifyingHost(destination.convertTo0to1(value));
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
        const int shape = static_cast<int>(get("filter_type", index));
        float height = get("gain", index);
        if (shape == 1 || shape == 3) height *= 0.5f;
        else if (shape == 2 || shape == 4)
        {
            const auto slope = get("slope", index) >= 0.0f ? get("slope", index)
                : 6.0f * static_cast<float>(zlp::POrder::kOrderArray[static_cast<size_t>(get("order", index))]);
            height = slope > 6.0f && slope <= 96.0f ? 30.0f * std::log(get("q", index)) / std::log(40.0f) : 0.0f;
        }
        else if (shape == 5 || shape == 6 || shape == 9) height = 0.0f;
        return graphPoint(*graph, get("freq", index), height, editor->getDisplayRange());
    }

    void configure(int shape, int index = 0, float frequency = 1000.0f, float gain = 7.0f)
    {
        if (index == 0)
            for (int other = 0; other < 24; ++other) set("filter_status", 0, other);
        set("filter_status", 2, index);
        set("filter_type", static_cast<float>(shape), index);
        set("freq", frequency, index);
        set("gain", gain, index);
        set("target_gain", -3, index);
        set("q", 1, index);
        set("order", 1, index);
        set("slope", -1, index);
        set("dynamic_on", 0, index);
        set("spectral_on", 0, index);
        processor->history.clear();
    }

    void drag(juce::Point<float> start, juce::Point<float> difference, int modifiers = 0)
    {
        graph->mouseDown(mouseEvent(*graph, start, start, modifiers));
        graph->mouseDrag(mouseEvent(*graph, start + difference * 0.5f, start, modifiers, true));
        graph->mouseDrag(mouseEvent(*graph, start + difference, start, modifiers, true));
        graph->mouseUp(mouseEvent(*graph, start + difference, start, modifiers, true));
    }

    void click(juce::Point<float> position, int modifiers = 0)
    {
        graph->mouseDown(mouseEvent(*graph, position, position, modifiers));
        graph->mouseUp(mouseEvent(*graph, position, position, modifiers));
    }
};

void unchangedGain(const BandValues& before, const BandValues& after)
{
    require(before.gain == after.gain && before.target == after.target,
        "Nongain node drags must not change unused gain or dynamic target parameters");
}

void testNongainShape(Fixture& fixture, int shape)
{
    fixture.configure(shape);
    const auto start = fixture.node();
    const auto before = fixture.values();
    const auto plot = fixture.graph->getLocalBounds().toFloat().reduced(30, 14).withTrimmedBottom(26);
    const float qualityDirection = shape == 6 ? -1.0f : 1.0f;
    const float qualityDistance = 2.0f * std::floor(plot.getHeight() * 0.4f);
    fixture.drag(start, { 80, -40 });
    const auto diagonal = fixture.values();
    require(diagonal.frequency > before.frequency && diagonal.quality != before.quality,
        "Diagonal cut, notch, and bandpass drags must change frequency and Q together");
    const auto expectedFrequency = fixture.parameter("freq").getNormalisableRange().snapToLegalValue(
        before.frequency * std::exp(80.0f / plot.getWidth() * std::log(3000.0f)));
    require(std::abs(diagonal.frequency - expectedFrequency) < 0.01f,
        "Horizontal node movement must follow the logarithmic frequency axis at the current editor size");
    requireQuality(diagonal.quality, expectedQuality(before.quality, qualityDirection * 40.0f / qualityDistance),
        "Ordinary nongain Q movement must use the plot's integer half-height and the logarithmic Q range");
    unchangedGain(before, diagonal);
    require(fixture.processor->history.canUndo() && fixture.processor->history.undo(), "Node drag must be undoable");
    require(fixture.values() == before && !fixture.processor->history.canUndo(),
        "One undo must restore both node axes as a single transaction");
    require(fixture.processor->history.redo() && fixture.values() == diagonal && !fixture.processor->history.canRedo(),
        "One redo must restore the complete node drag");

    fixture.configure(shape);
    fixture.drag(start, { 80, 0 });
    const auto horizontal = fixture.values();
    require(horizontal.frequency > before.frequency && horizontal.quality == before.quality,
        "Horizontal nongain drags must change only frequency");
    unchangedGain(before, horizontal);

    fixture.configure(shape);
    fixture.drag(start, { 0, -60 });
    const auto vertical = fixture.values();
    require(vertical.frequency == before.frequency, "Vertical nongain drags must preserve frequency");
    requireQuality(vertical.quality, expectedQuality(before.quality, qualityDirection * 60.0f / qualityDistance),
        "Upward nongain drags must use the shape's Q direction");
    unchangedGain(before, vertical);

    fixture.configure(shape);
    fixture.drag(start, { 0, 60 });
    const auto downward = fixture.values();
    require(downward.frequency == before.frequency, "Downward nongain drags must preserve frequency");
    requireQuality(downward.quality, expectedQuality(before.quality, -qualityDirection * 60.0f / qualityDistance),
        "Downward nongain drags must reverse the shape's Q direction");
    unchangedGain(before, downward);

    fixture.configure(shape);
    fixture.drag(start, { 80, -40 }, juce::ModifierKeys::shiftModifier);
    const auto fine = fixture.values();
    require(fine.frequency > before.frequency && fine.frequency < diagonal.frequency
        && std::abs(std::log(fine.quality / before.quality)) < std::abs(std::log(diagonal.quality / before.quality)),
        "Shift must fine-tune both frequency and Q without reversing either direction");
    requireQuality(fine.quality, expectedQuality(before.quality, qualityDirection * 4.0f / qualityDistance),
        "Shift must reduce the normalised Q drag displacement to one tenth");
    unchangedGain(before, fine);

    fixture.configure(shape);
    fixture.drag(start, { 80, -20 }, juce::ModifierKeys::altModifier);
    const auto horizontalLock = fixture.values();
    require(horizontalLock.frequency > before.frequency && horizontalLock.quality == before.quality,
        "Alt horizontal-dominant node drags must lock Q");
    require(fixture.get("filter_status") == 2, "Alt drag must not also toggle band bypass");
    unchangedGain(before, horizontalLock);

    fixture.configure(shape);
    fixture.drag(start, { 20, -80 }, juce::ModifierKeys::altModifier);
    const auto verticalLock = fixture.values();
    require(verticalLock.frequency == before.frequency && verticalLock.quality != before.quality,
        "Alt vertical-dominant node drags must lock frequency");
    requireQuality(verticalLock.quality, expectedQuality(before.quality, qualityDirection * 80.0f / qualityDistance),
        "Axis locking must not alter the shape-specific vertical Q calibration");
    unchangedGain(before, verticalLock);

    fixture.configure(shape);
    fixture.drag(start, { 10000, -10000 * qualityDirection });
    const auto upper = fixture.values();
    require(std::abs(upper.frequency - 30000) < 0.01f && std::abs(upper.quality - 40) < 0.001f,
        "Nongain node drags must clamp frequency and Q at their upper parameter limits");
    unchangedGain(before, upper);

    fixture.configure(shape);
    fixture.drag(start, { -10000, 10000 * qualityDirection });
    const auto lower = fixture.values();
    require(std::abs(lower.frequency - 10) < 0.001f && std::abs(lower.quality - 0.025f) < 0.00001f,
        "Nongain node drags must clamp frequency and Q at their lower parameter limits");
    unchangedGain(before, lower);
}

void testMixedSelection(Fixture& fixture)
{
    fixture.configure(2);
    fixture.configure(0, 1, 400, 4);
    const auto cutBefore = fixture.values();
    const auto bellBefore = fixture.values(1);
    const auto cutPoint = fixture.node();
    fixture.click(fixture.node(1));
    fixture.click(cutPoint, juce::ModifierKeys::commandModifier);
    const auto startingRange = fixture.editor->getDisplayRange();
    fixture.drag(cutPoint, { 80, -40 });
    const auto cutAfter = fixture.values();
    const auto bellAfter = fixture.values(1);
    require(cutAfter.frequency > cutBefore.frequency && bellAfter.frequency > bellBefore.frequency,
        "Mixed selected bands must share horizontal frequency movement");
    require(cutAfter.quality == cutBefore.quality && bellAfter.quality == bellBefore.quality,
        "Ordinary mixed selection must preserve Q while moving gain-capable bands vertically");
    require(bellAfter.gain > bellBefore.gain && bellAfter.target > bellBefore.target,
        "Mixed selection must retain ordinary bell gain and target movement");
    const auto plot = fixture.graph->getLocalBounds().toFloat().reduced(30, 14).withTrimmedBottom(26);
    const auto expectedBellGain = fixture.parameter("gain", 1).getNormalisableRange().snapToLegalValue(
        bellBefore.gain + 40.0f / std::floor(plot.getHeight() * 0.4f) * startingRange);
    require(std::abs(bellAfter.gain - expectedBellGain) < 0.001f,
        "Mixed selection gain movement must not depend on the cut band's unused stored gain");
    unchangedGain(cutBefore, cutAfter);
    require(fixture.processor->history.undo() && fixture.values() == cutBefore && fixture.values(1) == bellBefore
        && !fixture.processor->history.canUndo(), "Mixed frequency, gain, and Q edits must undo in one transaction");
    require(fixture.processor->history.redo() && fixture.values() == cutAfter && fixture.values(1) == bellAfter,
        "Mixed frequency, gain, and Q edits must redo in one transaction");
    const auto slopeBefore = fixture.get("slope");
    const auto orderBefore = fixture.get("order");
    juce::MouseWheelDetails wheel {};
    wheel.deltaY = 120.0f / 512.0f;
    const auto wheelPosition = fixture.node();
    fixture.graph->mouseWheelMove(mouseEvent(*fixture.graph, wheelPosition, wheelPosition), wheel);
    require(fixture.get("slope") == slopeBefore && fixture.get("order") == orderBefore && fixture.values() == cutAfter,
        "Mixed cut/non-cut wheel edits must preserve cut slope and Q");
    require(fixture.values(1).quality > bellAfter.quality,
        "Mixed selection wheel edits must still reach the non-cut band");
}

void testNodeGeometry(Fixture& fixture)
{
    for (const auto shape : { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10 })
    {
        fixture.configure(shape);
        fixture.set("q", 0.5f);
        const auto before = fixture.values();
        fixture.drag(fixture.node(), { 45, 0 });
        require(fixture.get("freq") > before.frequency,
            "The displayed node's shape-specific position must be its interactive drag position");
        requireQuality(fixture.get("q"), before.quality, "Horizontal node movement must preserve Q for every shape");
        unchangedGain(before, fixture.values());
    }
}

void testOrdinaryGainCalibration(Fixture& fixture)
{
    const auto plot = fixture.graph->getLocalBounds().toFloat().reduced(30, 14).withTrimmedBottom(26);
    const float halfHeight = std::floor(plot.getHeight() * 0.4f);
    for (const auto shape : { 0, 1, 3, 7, 8, 10 })
        for (const auto gain : { -6.0f, 0.0f, 6.0f })
            for (const bool fine : { false, true })
            {
                fixture.configure(shape, 0, 1000, gain);
                const auto before = fixture.values();
                const float scale = fine ? 0.1f : 1.0f;
                const auto startingRange = fixture.editor->getDisplayRange();
                fixture.drag(fixture.node(), { 56, -31 }, fine ? juce::ModifierKeys::shiftModifier : 0);
                const auto after = fixture.values();
                const auto expectedGain = fixture.parameter("gain").getNormalisableRange().snapToLegalValue(
                    before.gain + 31.0f * scale / halfHeight * startingRange);
                const auto expectedTarget = fixture.parameter("target_gain").getNormalisableRange().snapToLegalValue(
                    before.target + expectedGain - before.gain);
                const auto expectedFrequency = fixture.parameter("freq").getNormalisableRange().snapToLegalValue(
                    before.frequency * std::exp(56.0f * scale / plot.getWidth() * std::log(3000.0f)));
                require(std::abs(after.gain - expectedGain) < 0.001f && std::abs(after.target - expectedTarget) < 0.001f,
                    "Ordinary and fine gain drags must use the integer plot half-height without doubling shelf movement");
                require(std::abs(after.frequency - expectedFrequency) < 0.01f,
                    "Gain-capable shapes must retain logarithmic frequency calibration while dragging vertically");
                requireQuality(after.quality, before.quality, "Ordinary gain drags must preserve the band's Q");
            }
}

void testControlDrag(Fixture& fixture)
{
    for (const auto shape : { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10 })
        for (const auto gain : { -6.0f, 0.0f, 6.0f })
            for (const bool fine : { false, true })
            {
                fixture.configure(shape, 0, 1000, gain);
                const auto before = fixture.values();
                const float scale = fine ? 0.1f : 1.0f;
                const int modifiers = juce::ModifierKeys::commandModifier
                    | (fine ? juce::ModifierKeys::shiftModifier : 0);
                fixture.drag(fixture.node(), { 72, -24 }, modifiers);
                const auto after = fixture.values();
                const float direction = shape == 0 && gain >= 0.0f ? -1.0f : 1.0f;
                const bool gainless = shape == 2 || shape == 4 || shape == 5 || shape == 6 || shape == 9;
                const auto plot = fixture.graph->getLocalBounds().toFloat().reduced(30, 14).withTrimmedBottom(26);
                const float qualityDelta = gainless
                    ? (shape == 6 ? -1.0f : 1.0f) * 24.0f * scale / (2.0f * std::floor(plot.getHeight() * 0.4f))
                    : direction * 0.005f * 24.0f * scale;
                require(after.frequency > before.frequency, "Ctrl-drag must retain the horizontal frequency axis");
                const auto expectedFrequency = fixture.parameter("freq").getNormalisableRange().snapToLegalValue(
                    before.frequency * std::exp(72.0f * scale / plot.getWidth() * std::log(3000.0f)));
                require(std::abs(after.frequency - expectedFrequency) < 0.01f,
                    "Ctrl and fine modifiers must preserve the calibrated logarithmic frequency movement");
                requireQuality(after.quality, expectedQuality(before.quality, qualityDelta),
                    "Ctrl-drag must use calibrated normalised Q movement for the shape's drag mode");
                unchangedGain(before, after);
            }
}

void testContinuousLowQuality(Fixture& fixture)
{
    fixture.configure(1, 0, 1000, 0);
    fixture.set("q", 0.02753f);
    requireQuality(fixture.get("q"), 0.02753f, "The main Q parameter must not snap low values to thousandths");
    const auto before = fixture.values();
    fixture.drag(fixture.node(), { 0, -5 }, juce::ModifierKeys::commandModifier | juce::ModifierKeys::shiftModifier);
    const auto after = fixture.values();
    requireQuality(after.quality, expectedQuality(before.quality, 0.0025f),
        "Fine Q movement must retain continuous precision close to the minimum");
    require(after.quality > before.quality && after.quality - before.quality < 0.001f,
        "A fine low-Q movement smaller than the old parameter step must remain audible in the parameter value");
    fixture.set("q", 40.0f);
    requireQuality(fixture.get("q"), 40.0f, "The main Q parameter must expose the complete range through 40");
}

void testGroupedBellMovement(Fixture& fixture)
{
    for (const auto anchorGain : { -6.0f, 0.0f, 2.0f, 6.0f })
    {
        fixture.configure(0, 0, 1000, anchorGain);
        fixture.configure(0, 1, 400, -3);
        fixture.set("q", 2, 1);
        fixture.click(fixture.node(1));
        fixture.click(fixture.node(), juce::ModifierKeys::commandModifier);
        const auto firstBefore = fixture.values();
        const auto secondBefore = fixture.values(1);
        fixture.drag(fixture.node(), { 50, -20 }, juce::ModifierKeys::commandModifier);
        const float qualityDelta = (anchorGain >= 0.0f ? -1.0f : 1.0f) * 0.1f;
        requireQuality(fixture.get("q"), expectedQuality(firstBefore.quality, qualityDelta),
            "Grouped Ctrl Q movement must use the selected anchor gain sign");
        requireQuality(fixture.get("q", 1), expectedQuality(secondBefore.quality, qualityDelta),
            "Grouped bells with different gain signs must share the anchor's Q direction");
        unchangedGain(firstBefore, fixture.values());
        unchangedGain(secondBefore, fixture.values(1));
        require(fixture.processor->history.undo() && fixture.values() == firstBefore && fixture.values(1) == secondBefore,
            "Grouped Q edits must undo both bands together");

        const auto startingRange = fixture.editor->getDisplayRange();
        fixture.drag(fixture.node(), { 0, -20 });
        const auto plot = fixture.graph->getLocalBounds().toFloat().reduced(30, 14).withTrimmedBottom(26);
        const float gainDelta = 20.0f / std::floor(plot.getHeight() * 0.4f) * startingRange;
        const float denominator = anchorGain == 0.0f ? 0.0f
            : std::copysign(std::max(std::abs(firstBefore.gain), std::abs(secondBefore.gain)), anchorGain);
        const float firstFactor = denominator == 0.0f ? 1.0f : firstBefore.gain / denominator;
        const float secondFactor = denominator == 0.0f ? 1.0f : secondBefore.gain / denominator;
        const float firstExpected = fixture.parameter("gain").getNormalisableRange().snapToLegalValue(
            firstBefore.gain + firstFactor * gainDelta);
        const float secondExpected = fixture.parameter("gain", 1).getNormalisableRange().snapToLegalValue(
            secondBefore.gain + secondFactor * gainDelta);
        require(std::abs(fixture.get("gain") - firstExpected) < 0.001f
            && std::abs(fixture.get("gain", 1) - secondExpected) < 0.001f,
            "Grouped gain movement must scale against the largest selected gain with the dragged anchor's sign");
        requireQuality(fixture.get("q"), firstBefore.quality, "Grouped gain edits must preserve the anchor Q");
        requireQuality(fixture.get("q", 1), secondBefore.quality, "Grouped gain edits must preserve every other Q");
    }
}

void testLargestSelectedGainAnchor(Fixture& fixture)
{
    for (const int anchor : { 0, 1 })
        for (const float vertical : { -40.0f, 40.0f })
        {
            fixture.configure(0, 0, 1000, 6);
            fixture.configure(0, 1, 200, -11);
            fixture.click(fixture.node());
            fixture.click(fixture.node(1), juce::ModifierKeys::commandModifier);
            const auto firstBefore = fixture.values();
            const auto secondBefore = fixture.values(1);
            const auto plot = fixture.graph->getLocalBounds().toFloat().reduced(30, 14).withTrimmedBottom(26);
            const auto gainDelta = -vertical / std::floor(plot.getHeight() * 0.4f) * fixture.editor->getDisplayRange();
            const auto factor = 1.0f + gainDelta / (anchor == 0 ? 11.0f : -11.0f);
            fixture.drag(fixture.node(anchor), { 0, vertical });
            require(std::abs(fixture.get("gain") - 6.0f * factor) < 0.0001f
                && std::abs(fixture.get("gain", 1) + 11.0f * factor) < 0.0001f,
                "Both drag directions and both mixed-sign anchors must scale from the largest selected absolute gain");
            require(std::abs(fixture.get("target_gain") - firstBefore.target - fixture.get("gain") + firstBefore.gain) < 0.0001f
                && std::abs(fixture.get("target_gain", 1) - secondBefore.target - fixture.get("gain", 1) + secondBefore.gain) < 0.0001f,
                "Proportional group movement must retain every band's dynamic gain offset");
            require(fixture.processor->history.undo() && fixture.values() == firstBefore && fixture.values(1) == secondBefore
                && !fixture.processor->history.canUndo(), "A proportional group drag must remain one undo transaction");
        }
}

void testPlainClickSelection(Fixture& fixture)
{
    fixture.configure(0, 0, 1000, 6);
    fixture.configure(0, 1, 200, -11);
    fixture.click(fixture.node());
    fixture.click(fixture.node(1), juce::ModifierKeys::commandModifier);
    const auto firstBefore = fixture.values();
    const auto secondBefore = fixture.values(1);
    const auto start = fixture.node();
    fixture.graph->mouseDown(mouseEvent(*fixture.graph, start, start));
    fixture.graph->mouseDrag(mouseEvent(*fixture.graph, start + juce::Point<float>(2, 1), start));
    fixture.graph->mouseUp(mouseEvent(*fixture.graph, start + juce::Point<float>(2, 1), start));
    require(fixture.values() == firstBefore && fixture.values(1) == secondBefore && !fixture.processor->history.canUndo(),
        "A plain click with movement below the drag threshold must only change selection");
    fixture.drag(fixture.node(), { 30, -20 });
    require(fixture.values() != firstBefore && fixture.values(1) == secondBefore,
        "A plain click on a group member must reduce selection to that band before the next drag");
    require(fixture.processor->history.undo() && fixture.values() == firstBefore && fixture.values(1) == secondBefore,
        "A drag after collapsing selection must undo only the selected band's edits");

    fixture.click(fixture.node(1), juce::ModifierKeys::commandModifier);
    fixture.click(fixture.node(1), juce::ModifierKeys::commandModifier);
    fixture.drag(fixture.node(), { 30, -20 });
    require(fixture.values() != firstBefore && fixture.values(1) == secondBefore,
        "Ctrl-click must still toggle a member out rather than collapsing selection to it");
    require(fixture.processor->history.undo(), "The Ctrl-click selection regression drag must undo");

    fixture.click(fixture.node(1), juce::ModifierKeys::shiftModifier);
    fixture.drag(fixture.node(), { 30, -20 });
    require(fixture.values() != firstBefore && fixture.values(1) != secondBefore,
        "Shift-click range selection must survive the following plain group drag");
}

void testQualityClampReversal(Fixture& fixture)
{
    for (const auto direction : { -1.0f, 1.0f })
    {
        fixture.configure(0, 0, 1000, 6);
        const auto before = fixture.values();
        const auto start = fixture.node();
        const auto clampedPosition = start + juce::Point<float>(0, direction * 10000.0f);
        const auto reversedPosition = clampedPosition - juce::Point<float>(0, direction * 2.0f);
        const int modifiers = juce::ModifierKeys::commandModifier;
        fixture.graph->mouseDown(mouseEvent(*fixture.graph, start, start, modifiers));
        fixture.graph->mouseDrag(mouseEvent(*fixture.graph, clampedPosition, start, modifiers, true));
        const float limit = direction > 0.0f ? 40.0f : 0.025f;
        requireQuality(fixture.get("q"), limit, "Ctrl Q dragging must reach either range boundary");
        fixture.graph->mouseDrag(mouseEvent(*fixture.graph, reversedPosition, start, modifiers, true));
        fixture.graph->mouseUp(mouseEvent(*fixture.graph, reversedPosition, start, modifiers, true));
        requireQuality(fixture.get("q"), expectedQuality(limit, -direction * 0.01f),
            "Reversing a saturated Ctrl Q drag must respond immediately without consuming overshoot");
        require(fixture.processor->history.undo() && fixture.values() == before,
            "A saturated and reversed Ctrl gesture must remain one undoable action");
    }

    fixture.configure(5);
    const auto before = fixture.values();
    const auto start = fixture.node();
    const auto clampedPosition = start + juce::Point<float>(0, -10000);
    fixture.graph->mouseDown(mouseEvent(*fixture.graph, start, start));
    fixture.graph->mouseDrag(mouseEvent(*fixture.graph, clampedPosition, start, 0, true));
    requireQuality(fixture.get("q"), 40.0f, "Ordinary Q dragging must clamp at its upper boundary");
    fixture.graph->mouseDrag(mouseEvent(*fixture.graph, clampedPosition + juce::Point<float>(0, 2), start, 0, true));
    requireQuality(fixture.get("q"), 40.0f, "Ordinary Q dragging must remain tied to the original cursor displacement");
    fixture.graph->mouseDrag(mouseEvent(*fixture.graph, start, start, 0, true));
    fixture.graph->mouseUp(mouseEvent(*fixture.graph, start, start, 0, true));
    require(fixture.values() == before && !fixture.processor->history.canUndo(),
        "Returning an ordinary saturated Q drag to its origin must exactly restore the original values");
}

void testQualityRangePersistence(Fixture& fixture)
{
    fixture.configure(0);
    const auto& range = fixture.parameter("q").getNormalisableRange();
    require(range.start == 0.025f && range.end == 40.0f && range.interval == 0.0f,
        "The main Q range must be continuous with exact declared endpoints");
    require(range.convertFrom0to1(0.0f) == range.start && range.convertFrom0to1(1.0f) == range.end,
        "Q normalisation endpoints must never round outside their legal physical bounds");
    for (int step = 0; step <= 10000; ++step)
    {
        const auto physical = range.convertFrom0to1(static_cast<float>(step) / 10000.0f);
        require(physical >= range.start && physical <= range.end,
            "Every normalised Q value must remain inside the continuous legal range");
    }

    const std::array<float, 3> values { 0.025f, 0.02753f, 40.0f };
    std::array<float, 24> expected {};
    for (int index = 0; index < 24; ++index)
    {
        fixture.set("q", values[static_cast<size_t>(index % 3)], index);
        expected[static_cast<size_t>(index)] = fixture.processor->parameters.getRawParameterValue(
            "q" + juce::String(index))->load();
    }
    juce::MemoryBlock state;
    fixture.processor->getStateInformation(state);
    for (int index = 0; index < 24; ++index) fixture.set("q", 1.0f, index);
    fixture.processor->setStateInformation(state.getData(), static_cast<int>(state.getSize()));
    for (int index = 0; index < 24; ++index)
        require(fixture.processor->parameters.getRawParameterValue("q" + juce::String(index))->load()
            == expected[static_cast<size_t>(index)], "Host state must preserve Q endpoints and continuous low values exactly");

    const auto captured = ADIQPresetStore::capture(*fixture.processor, "Continuous Q");
    juce::TemporaryFile temporary(".adi-q");
    require(ADIQPresetStore::save(temporary.getFile(), *fixture.processor, captured).wasOk(),
        "A preset containing Q40 and fine low Q values must save successfully");
    ADIQPresetStore::Preset loaded;
    require(ADIQPresetStore::load(temporary.getFile(), *fixture.processor, loaded).wasOk(),
        "A preset containing the full continuous Q range must reload successfully");
    require(loaded.parameters.size() == captured.parameters.size(), "Q persistence preset must keep every parameter");
    for (size_t index = 0; index < captured.parameters.size(); ++index)
        require(loaded.parameters[index].id == captured.parameters[index].id
            && loaded.parameters[index].value == captured.parameters[index].value,
            "Preset save/load must preserve continuous Q and all accompanying physical values exactly");
}

void testSlopeQualityGate(Fixture& fixture)
{
    const auto plot = fixture.graph->getLocalBounds().toFloat().reduced(30, 14).withTrimmedBottom(26);
    const float qualityDelta = 40.0f / (2.0f * std::floor(plot.getHeight() * 0.4f));
    for (const auto shape : { 2, 4 })
        for (const auto slope : { 0.0f, 6.0f, 6.01f, 12.0f, 96.0f })
            for (const bool direct : { false, true })
            {
                fixture.configure(shape);
                fixture.set("slope", slope);
                fixture.set("q", 0.5f);
                const auto before = fixture.values();
                fixture.drag(fixture.node(), { 60, -40 }, direct ? juce::ModifierKeys::commandModifier : 0);
                require(fixture.get("freq") > before.frequency, "Every cut slope must retain horizontal node movement");
                requireQuality(fixture.get("q"), slope > 6.0f ? expectedQuality(before.quality, qualityDelta) : before.quality,
                    "Cut Q dragging must activate only above the one-pole slope, including fractional slopes");
                unchangedGain(before, fixture.values());
            }
    for (const auto order : { 0, 1, 6 })
    {
        fixture.configure(9);
        fixture.set("order", static_cast<float>(order));
        const auto before = fixture.values();
        fixture.drag(fixture.node(), { 60, -40 });
        requireQuality(fixture.get("q"), order > 0 ? expectedQuality(before.quality, qualityDelta) : before.quality,
            "All-pass Q dragging must obey its declared filter-order gate");
    }
    for (const auto shape : { 5, 6 })
    {
        fixture.configure(shape);
        fixture.set("order", 0);
        const auto before = fixture.values();
        fixture.drag(fixture.node(), { 60, -40 });
        requireQuality(fixture.get("q"), expectedQuality(before.quality, shape == 6 ? -qualityDelta : qualityDelta),
            "Notch and band-pass Q dragging must remain active independently of cut-style slope gates");
    }
}
}

void runADIQNodeDragTests()
{
    require(zlp::PFilterType::kChoices[2] == "Low Pass" && zlp::PFilterType::kChoices[4] == "High Pass"
        && zlp::PFilterType::kChoices[5] == "Notch" && zlp::PFilterType::kChoices[6] == "Band Pass"
        && zlp::PFilterType::kChoices[9] == "All Pass",
        "Nongain drag tests must use the actual host filter type indices");
    Fixture fixture;
    for (const auto size : { juce::Point<int>(900, 600), juce::Point<int>(1100, 741), juce::Point<int>(1320, 840) })
    {
        fixture.editor->setSize(size.x, size.y);
        for (const auto shape : { 2, 4, 5, 6, 9 }) testNongainShape(fixture, shape);
        testNodeGeometry(fixture);
        testOrdinaryGainCalibration(fixture);
        testControlDrag(fixture);
        testContinuousLowQuality(fixture);
    }
    testMixedSelection(fixture);
    testGroupedBellMovement(fixture);
    testLargestSelectedGainAnchor(fixture);
    testPlainClickSelection(fixture);
    testQualityClampReversal(fixture);
    testSlopeQualityGate(fixture);
    testQualityRangePersistence(fixture);
    std::cout << "ADI-Q node drag tests passed (calibrated axes, shape geometry, fine/lock, continuous Q, resized views, undo/redo).\n";
}
