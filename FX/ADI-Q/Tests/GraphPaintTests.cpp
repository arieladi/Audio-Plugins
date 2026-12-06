#include "GraphResponsePaths.h"
#include "PluginEditor.h"

#include <array>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <vector>

namespace
{
void requirePaint(bool condition, const char* message)
{
    if (!condition) throw std::runtime_error(message);
}

void testResponsePathTransforms()
{
    const std::array<float, 7> positions { 0.0f, 0.15f, 0.38f, 0.55f, 0.72f, 0.91f, 1.04f };
    const std::array<float, 7> values { 0.0f, 1.0f, 3.5f, 6.0f, 3.5f, 1.0f, 0.2f };
    const std::array<float, 7> targets { 0.0f, -2.0f, -7.0f, -12.0f, -7.0f, -2.0f, -0.4f };
    adiq::GraphResponsePaths paths;
    paths.reserve(static_cast<int>(positions.size()));
    paths.update(positions, values, targets);
    const juce::Rectangle<float> area(30, 14, 640, 380);
    const auto halfHeight = std::floor(area.getHeight() * 0.4f);
    for (float range : { 12.0f, 12.01f, 13.08f, 16.32f, 24.96f, 30.0f })
    {
        const auto transform = adiq::GraphResponsePaths::transform(area, halfHeight, range);
        juce::Path expectedLine;
        for (size_t point = 0; point < positions.size(); ++point)
        {
            const auto horizontal = area.getX() + area.getWidth() * positions[point];
            const auto vertical = area.getY() + halfHeight - values[point] / range * halfHeight;
            if (point == 0) expectedLine.startNewSubPath(horizontal, vertical);
            else expectedLine.lineTo(horizontal, vertical);
        }
        auto expectedFill = expectedLine;
        expectedFill.lineTo(area.getX() + area.getWidth() * positions.back(), area.getY() + halfHeight);
        expectedFill.lineTo(area.getX(), area.getY() + halfHeight);
        expectedFill.closeSubPath();
        auto expectedEnvelope = expectedLine;
        for (size_t point = positions.size(); point-- > 0;)
            expectedEnvelope.lineTo(area.getX() + area.getWidth() * positions[point],
                area.getY() + halfHeight - targets[point] / range * halfHeight);
        expectedEnvelope.closeSubPath();
        juce::Path transformed = paths.line;
        transformed.applyTransform(transform);
        requirePaint(transformed.getBounds().toNearestInt() == expectedLine.getBounds().toNearestInt(),
            "Cached response transform must preserve curve bounds and overscan at every reactive scale");
        const auto render = [&](bool cached)
        {
            juce::Image image(juce::Image::RGB, 720, 420, true, juce::SoftwareImageType());
            juce::Graphics graphics(image);
            graphics.fillAll(juce::Colours::black);
            graphics.setColour(juce::Colours::grey.withAlpha(0.25f));
            graphics.fillPath(cached ? paths.fill : expectedFill, cached ? transform : juce::AffineTransform());
            graphics.setColour(juce::Colours::white.withAlpha(0.25f));
            graphics.fillPath(cached ? paths.envelope : expectedEnvelope, cached ? transform : juce::AffineTransform());
            graphics.setColour(juce::Colours::white);
            graphics.strokePath(cached ? paths.line : expectedLine, juce::PathStrokeType(2.2f),
                cached ? transform : juce::AffineTransform());
            return image;
        };
        const auto cached = render(true);
        const auto expanded = render(false);
        double error = 0.0;
        for (int vertical = 0; vertical < cached.getHeight(); ++vertical)
            for (int horizontal = 0; horizontal < cached.getWidth(); ++horizontal)
                error += std::abs(static_cast<int>(cached.getPixelAt(horizontal, vertical).getRed())
                    - static_cast<int>(expanded.getPixelAt(horizontal, vertical).getRed()));
        requirePaint(error / static_cast<double>(cached.getWidth() * cached.getHeight()) < 0.1,
            "Cached line, fill, endpoint envelope and stroke width must retain software-raster geometry");
    }
    paths.update({}, {}, {});
    requirePaint(paths.line.isEmpty() && paths.fill.isEmpty() && paths.envelope.isEmpty(),
        "An empty response must not leave stale cached paths");
    std::cout << "PASS normalized response-path cache geometry across continuous display scales\n";
}

juce::Component* findGraph(juce::Component& parent)
{
    if (parent.getName() == "EQ graph") return &parent;
    for (auto* child : parent.getChildren())
        if (auto* graph = findGraph(*child)) return graph;
    return nullptr;
}

void testOffscreenGraphPaint()
{
    auto processor = std::make_unique<ADIQAudioProcessor>();
    const auto set = [&](const char* identifier, float value)
    {
        auto* parameter = processor->parameters.getParameter(identifier);
        requirePaint(parameter != nullptr, "Graph paint fixture parameter missing");
        parameter->setValueNotifyingHost(parameter->convertTo0to1(value));
    };
    set("filter_status0", 2.0f);
    set("freq0", 1000.0f);
    set("gain0", 24.0f);
    set("q0", 1.0f);
    set("analyzer_mode", 0.0f);
    auto editor = std::make_unique<ADIQAudioProcessorEditor>(*processor);
    editor->setSize(1100, 700);
    auto* graph = findGraph(*editor);
    requirePaint(graph != nullptr && graph->getWidth() > 0 && graph->getHeight() > 0,
        "Offscreen paint fixture needs the actual graph component without a native peer");
    requirePaint(editor->getPeer() == nullptr, "The paint benchmark must not create a desktop window");
    juce::Image image(juce::Image::RGB, graph->getWidth(), graph->getHeight(), true, juce::SoftwareImageType());
    const auto measure = [&]
    {
        juce::Graphics graphics(image);
        const auto start = juce::Time::getMillisecondCounterHiRes();
        graph->paint(graphics);
        return juce::Time::getMillisecondCounterHiRes() - start;
    };
    measure();
    double steadyTotal = 0.0;
    for (int frame = 0; frame < 12; ++frame) steadyTotal += measure();
    juce::MemoryBlock before;
    processor->getStateInformation(before);
    double animatedTotal = 0.0;
    double animatedMaximum = 0.0;
    double firstScalePaint = 0.0;
    for (int frame = 0; frame < 30; ++frame)
    {
        editor->advanceDisplayRange(1.0 / 60.0);
        const auto elapsed = measure();
        if (frame == 0) firstScalePaint = elapsed;
        animatedTotal += elapsed;
        animatedMaximum = std::max(animatedMaximum, elapsed);
    }
    requirePaint(editor->getDisplayRange() > 24.0f && editor->getDisplayRange() < 25.1f,
        "Cached plotting must not change the accepted reactive-scale policy");
    juce::MemoryBlock after;
    processor->getStateInformation(after);
    requirePaint(before == after, "Scale painting must not change parameters or persisted state");
    std::cout << "OFFSCREEN SOFTWARE graph paint ms: steady_mean=" << steadyTotal / 12.0
        << " scale_first=" << firstScalePaint << " scale_mean=" << animatedTotal / 30.0
        << " scale_max=" << animatedMaximum << " (not Direct2D, host, vblank or live acceptance)\n";
}
}

void runADIQGraphPaintTests()
{
    testResponsePathTransforms();
    testOffscreenGraphPaint();
}
