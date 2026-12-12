#include "PluginEditor.h"
#include <cmath>
#include <iostream>
#include <set>
#include <stdexcept>
#include <vector>

namespace
{
void requireScope(bool condition, const std::string& message)
{
    if (!condition) throw std::runtime_error(message);
}

template <typename Type, typename Predicate>
Type* findScopeComponent(juce::Component& component, Predicate predicate)
{
    if (auto* found = dynamic_cast<Type*>(&component); found && predicate(*found)) return found;
    for (auto* child : component.getChildren())
        if (auto* found = findScopeComponent<Type>(*child, predicate)) return found;
    return nullptr;
}

juce::MouseEvent scopeMouse(juce::Component& component, juce::Point<float> position,
                            juce::Point<float> start, int modifiers = 0, bool dragged = false)
{
    const auto now = juce::Time::getCurrentTime();
    return { juce::Desktop::getInstance().getMainMouseSource(), position,
        juce::ModifierKeys(modifiers | juce::ModifierKeys::leftButtonModifier), 1, 0, 0, 0, 0,
        &component, &component, now, start, now, 1, dragged };
}

struct ScopeFixture
{
    std::unique_ptr<ADIQAudioProcessor> processor = std::make_unique<ADIQAudioProcessor>();
    std::unique_ptr<ADIQAudioProcessorEditor> editor;
    juce::Component* graph = nullptr;

    explicit ScopeFixture(float frequency = 1000.0f, int shape = 0)
    {
        set("filter_status0", 2.0f);
        set("filter_type0", static_cast<float>(shape));
        set("freq0", frequency);
        set("gain0", 6.0f);
        set("target_gain0", 0.0f);
        set("q0", 1.0f);
        set("slope0", 12.0f);
        editor = std::make_unique<ADIQAudioProcessorEditor>(*processor);
        graph = findScopeComponent<juce::Component>(*editor, [](const auto& component) { return component.getName() == "EQ graph"; });
        requireScope(graph && editor->getPeer() == nullptr, "Gesture scope tests must have a peerless graph");
        const auto anchor = point(frequency, shape == 0 ? 6.0f : 0.0f);
        graph->mouseDown(scopeMouse(*graph, anchor, anchor));
        graph->mouseUp(scopeMouse(*graph, anchor, anchor));
        graph->mouseMove(scopeMouse(*graph, anchor, anchor));
        processor->history.clear();
    }

    juce::RangedAudioParameter& parameter(const char* identifier)
    {
        auto* result = processor->parameters.getParameter(identifier);
        requireScope(result != nullptr, std::string("Missing scope parameter ") + identifier);
        return *result;
    }

    void set(const char* identifier, float value)
    {
        auto& target = parameter(identifier);
        target.setValueNotifyingHost(target.convertTo0to1(value));
    }

    juce::Point<float> point(float frequency, float gain) const
    {
        const auto plot = graph->getLocalBounds().toFloat().reduced(30, 14).withTrimmedBottom(26);
        const auto halfHeight = std::floor(plot.getHeight() * 0.4f);
        return { plot.getX() + std::log(frequency / 10.0f) / std::log(3000.0f) * plot.getWidth(),
            plot.getY() + halfHeight - gain / 12.0f * halfHeight };
    }
};

struct ScopeObserver final : juce::AudioProcessorParameter::Listener
{
    struct Counts { int begins = 0, ends = 0, values = 0, depth = 0; };
    ScopeFixture& fixture;
    std::vector<Counts> counts;
    explicit ScopeObserver(ScopeFixture& target) : fixture(target), counts(static_cast<size_t>(target.processor->getParameters().size()))
    {
        for (auto* parameter : fixture.processor->getParameters()) parameter->addListener(this);
    }
    ~ScopeObserver() override
    {
        for (auto* parameter : fixture.processor->getParameters()) parameter->removeListener(this);
    }
    void parameterGestureChanged(int index, bool begin) override
    {
        auto& count = counts.at(static_cast<size_t>(index));
        begin ? ++count.begins : ++count.ends;
        count.depth += begin ? 1 : -1;
        requireScope(count.depth >= 0 && count.depth <= 1, "Host touches must not nest or end twice");
    }
    void parameterValueChanged(int index, float) override
    {
        auto& count = counts.at(static_cast<size_t>(index));
        ++count.values;
        requireScope(count.depth == 1, "Every GUI value notification must be enclosed by its own parameter touch");
    }
    void expect(std::initializer_list<const char*> identifiers)
    {
        std::set<int> expected;
        for (const auto* identifier : identifiers) expected.insert(fixture.parameter(identifier).getParameterIndex());
        for (size_t index = 0; index < counts.size(); ++index)
        {
            const auto& count = counts[index];
            const auto name = fixture.processor->getParameters()[static_cast<int>(index)]->getName(100).toStdString();
            if (expected.contains(static_cast<int>(index)))
                requireScope(count.begins == 1 && count.ends == 1 && count.values > 0 && count.depth == 0,
                    "Expected one balanced changed-parameter touch: " + name);
            else requireScope(count.begins == 0 && count.ends == 0 && count.values == 0 && count.depth == 0,
                "Unchanged parameter must receive no touch or write: " + name);
        }
    }
};

void testNodeTouchScope()
{
    for (const float frequency : { 1000.0f, 1234.567f, 25543.0f })
        for (int mode = 0; mode < 4; ++mode)
        {
            ScopeFixture fixture(frequency);
            ScopeObserver observer(fixture);
            const auto anchor = fixture.point(frequency, 6.0f);
            const auto delta = juce::Point<float>(mode == 0 || mode == 3 ? 20.0f : 0.0f, mode == 0 ? 0.0f : -20.0f);
            const auto modifiers = mode == 2 ? juce::ModifierKeys::commandModifier : 0;
            fixture.graph->mouseDown(scopeMouse(*fixture.graph, anchor, anchor, modifiers));
            observer.expect({});
            for (int step = 1; step <= 4; ++step)
                fixture.graph->mouseDrag(scopeMouse(*fixture.graph, anchor + delta * (static_cast<float>(step) / 4.0f), anchor, modifiers, true));
            fixture.graph->mouseUp(scopeMouse(*fixture.graph, anchor + delta, anchor, modifiers, true));
            if (mode == 0) observer.expect({ "freq0" });
            else if (mode == 1) observer.expect({ "gain0", "target_gain0" });
            else if (mode == 2) observer.expect({ "q0" });
            else observer.expect({ "freq0", "gain0", "target_gain0" });
            requireScope(fixture.processor->history.canUndo(), "Changed node gesture must remain one undo transaction");
        }
    std::cout << "PASS all-parameter node touch scope: horizontal, vertical, quality and diagonal at three frequencies\n";
}

void testSoloTouchScope()
{
    for (const bool move : { false, true })
    {
        ScopeFixture fixture;
        auto* solo = findScopeComponent<juce::Button>(*fixture.editor,
            [](const auto& component) { return component.getTitle() == "Info solo"; });
        requireScope(solo != nullptr, "Scope fixture needs the card Solo control");
        ScopeObserver observer(fixture);
        const auto origin = solo->getLocalBounds().toFloat().getCentre();
        static_cast<juce::Component&>(*solo).mouseDown(scopeMouse(*solo, origin, origin));
        observer.expect({});
        requireScope(fixture.processor->getController().isSoloActive(), "Host-silent Solo must still activate audio audition");
        if (move) static_cast<juce::Component&>(*solo).mouseDrag(scopeMouse(*solo, origin.translated(25, 0), origin, 0, true));
        static_cast<juce::Component&>(*solo).mouseUp(scopeMouse(*solo, origin, origin));
        requireScope(!fixture.processor->getController().isSoloActive(), "Solo release must stop audition");
        if (move) observer.expect({ "freq0" });
        else observer.expect({});
    }
    std::cout << "PASS held Solo has no empty frequency/Q touches; moving audition touches only its changed parameter\n";
}

void testCardTypingTouchScope()
{
    for (const auto* field : { "Info frequency", "Info gain", "Info Q" })
    {
        ScopeFixture fixture;
        auto* component = findScopeComponent<juce::Component>(*fixture.editor,
            [field](const auto& child) { return child.getName() == field; });
        requireScope(component != nullptr, "Scope fixture needs the card field");
        ScopeObserver observer(fixture);
        const auto centre = component->getLocalBounds().toFloat().getCentre();
        component->mouseDoubleClick(scopeMouse(*component, centre, centre));
        auto* entry = findScopeComponent<juce::TextEditor>(*fixture.editor,
            [](const auto& child) { return child.getName() == "Info value editor" && child.isVisible(); });
        requireScope(entry != nullptr, "Card text editor must open");
        observer.expect({});
        entry->setText("abc", false);
        entry->keyPressed(juce::KeyPress(juce::KeyPress::returnKey));
        observer.expect({});
        const auto identifier = juce::String(field).endsWith("frequency") ? "freq0"
            : juce::String(field).endsWith("gain") ? "gain0" : "q0";
        entry->setText(juce::String(field).endsWith("frequency") ? "1200" : "2", false);
        observer.expect({});
        entry->keyPressed(juce::KeyPress(juce::KeyPress::returnKey));
        observer.expect({ identifier });
    }
    std::cout << "PASS opening, typing and rejecting text creates no host touches; commit encloses only the write\n";
}

void testSlopeTouchScope()
{
    ScopeFixture fixture(1000.0f, 2);
    auto* slope = findScopeComponent<juce::ComboBox>(*fixture.editor,
        [](const auto& child) { return child.getTitle() == "Band slope"; });
    requireScope(slope != nullptr, "Scope fixture needs the slope control");
    ScopeObserver observer(fixture);
    slope->setSelectedId(4, juce::sendNotificationSync);
    observer.expect({ "slope0" });
    std::cout << "PASS cut slope selection writes and touches slope only, not unchanged legacy order\n";
}
}

void runADIQGestureScopeTests()
{
    testNodeTouchScope();
    testSoloTouchScope();
    testCardTypingTouchScope();
    testSlopeTouchScope();
}
