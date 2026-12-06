#pragma once

#include <juce_graphics/juce_graphics.h>
#include <algorithm>
#include <span>

namespace adiq
{
struct GraphResponsePaths
{
    juce::Path line;
    juce::Path fill;
    juce::Path envelope;

    void reserve(int points)
    {
        line.preallocateSpace(points * 3);
        fill.preallocateSpace((points + 3) * 3);
        envelope.preallocateSpace((points * 2 + 1) * 3);
    }

    static void updateLine(juce::Path& path, std::span<const float> positions, std::span<const float> values)
    {
        path.clear();
        const auto count = std::min(positions.size(), values.size());
        if (count == 0) return;
        path.startNewSubPath(positions[0], values[0]);
        for (size_t point = 1; point < count; ++point)
            path.lineTo(positions[point], values[point]);
    }

    void update(std::span<const float> positions, std::span<const float> values, std::span<const float> targets)
    {
        updateLine(line, positions, values);
        updateLine(fill, positions, values);
        updateLine(envelope, positions, values);
        const auto count = std::min(positions.size(), values.size());
        if (count == 0) return;
        fill.lineTo(positions[count - 1], 0.0f);
        fill.lineTo(positions[0], 0.0f);
        fill.closeSubPath();
        for (size_t point = std::min(count, targets.size()); point-- > 0;)
            envelope.lineTo(positions[point], targets[point]);
        envelope.closeSubPath();
    }

    static juce::AffineTransform transform(juce::Rectangle<float> area, float halfHeight, float displayRange)
    {
        return { area.getWidth(), 0.0f, area.getX(), 0.0f, -halfHeight / displayRange, area.getY() + halfHeight };
    }
};
}
