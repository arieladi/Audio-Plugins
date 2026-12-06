#include "PianoScale.h"
#include "PluginEditor.h"
#include <cmath>
#include <iostream>
#include <stdexcept>

namespace
{
void requirePiano(bool condition, const char* message)
{
    if (!condition) throw std::runtime_error(message);
}

juce::Component* pianoComponent(juce::Component& parent, const juce::String& name)
{
    if (parent.getName() == name) return &parent;
    for (auto* child : parent.getChildren())
        if (auto* found = pianoComponent(*child, name)) return found;
    return nullptr;
}

juce::MouseEvent pianoMouse(juce::Component& component, juce::Point<float> position, bool dragged = false)
{
    const auto now = juce::Time::getCurrentTime();
    return { juce::Desktop::getInstance().getMainMouseSource(), position,
        juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier), 1, 0, 0, 0, 0,
        &component, &component, now, position, now, 1, dragged };
}
}

void runADIQPianoScaleTests()
{
    requirePiano(adiq::noteFrequency(69) == 440.0, "Piano concert pitch is exact");
    requirePiano(std::abs(adiq::noteFrequency(30) - 46.2493028389543) < 1.0e-10, "Piano F sharp1 precision");
    for (int note = 4; note <= 141; ++note)
    {
        const auto frequency = adiq::noteFrequency(note);
        requirePiano(std::abs(adiq::frequencyNote(frequency) - note) < 1.0e-10, "Piano pitch conversion round trip");
        requirePiano(std::abs(adiq::nearestNoteFrequency(frequency * 1.001) - frequency) < 1.0e-8,
            "Piano quantization is exact rather than rounded display text");
        requirePiano(adiq::blackPianoKey(note) == adiq::blackPianoKey(note + 12), "Piano key colours repeat each octave");
    }
    auto processor = std::make_unique<ADIQAudioProcessor>();
    auto editor = std::make_unique<ADIQAudioProcessorEditor>(*processor);
    auto* graph = pianoComponent(*editor, "EQ graph");
    auto* piano = pianoComponent(*editor, "Frequency piano");
    requirePiano(graph && piano && editor->getPeer() == nullptr, "Piano tests use offscreen components only");
    const auto plot = graph->getLocalBounds().toFloat().reduced(30, 14).withTrimmedBottom(26);
    const auto xFor = [&](double frequency)
    { return plot.getX() + static_cast<float>(std::log(frequency / 10.0) / std::log(3000.0)) * plot.getWidth(); };
    const juce::Point<float> start { xFor(440.0), plot.getY() + std::floor(plot.getHeight() * 0.4f) };
    graph->mouseDoubleClick(pianoMouse(*graph, start));
    auto* frequency = processor->parameters.getParameter("freq0");
    requirePiano(frequency != nullptr, "Piano target parameter exists");
    const auto value = [&] { return frequency->convertFrom0to1(frequency->getValue()); };
    const auto before = value();
    const juce::Point<float> key { xFor(adiq::noteFrequency(30)), 10 };
    piano->mouseDown(pianoMouse(*piano, key));
    const juce::Point<float> otherKey { xFor(adiq::noteFrequency(33)), 10 };
    piano->mouseDrag(pianoMouse(*piano, otherKey, true));
    piano->mouseUp(pianoMouse(*piano, otherKey, true));
    requirePiano(std::abs(value() - adiq::noteFrequency(33)) < 0.0001, "Piano drag snaps selected frequency to exact semitone");
    requirePiano(processor->history.undo(), "Piano edit records one undo action");
    requirePiano(std::abs(value() - before) < 0.001, "Piano undo restores pregesture frequency");
    requirePiano(processor->history.redo(), "Piano edit can be redone");
    juce::MemoryBlock state;
    processor->getStateInformation(state);
    piano->mouseDown(pianoMouse(*piano, key));
    processor->setStateInformation(state.getData(), static_cast<int>(state.getSize()));
    const auto restored = value();
    piano->mouseDrag(pianoMouse(*piano, otherKey, true));
    piano->mouseUp(pianoMouse(*piano, otherKey, true));
    requirePiano(value() == restored, "Host restore invalidates an in-flight piano drag");
    requirePiano(editor->getLocalBounds().contains(piano->getBounds()), "Piano stays inside editor");
    const auto* rack = pianoComponent(*editor, "Band controls");
    requirePiano(rack && !rack->getBounds().intersects(piano->getBounds()), "Piano does not overlap the controls rack");
    std::cout << "PASS piano math, note tuning, gesture undo and host restore\n";
}
