#pragma once

#include <algorithm>
#include <cmath>
#include <juce_graphics/juce_graphics.h>

namespace adiq
{
struct NodeReadoutPlacement
{
    juce::Rectangle<float> bounds;
    juce::Point<float> pointerTip;
    bool below;
};

inline constexpr double nodeReadoutHoldMilliseconds = 3220.0;
inline constexpr double nodeReadoutFadeMilliseconds = 180.0;
inline constexpr int cardWheelIdleMilliseconds = 500;

inline float nodeReadoutOpacity(double now, double holdUntil)
{
    return static_cast<float>(std::clamp(1.0 - (now - holdUntil) / nodeReadoutFadeMilliseconds, 0.0, 1.0));
}

inline double cardGainDragChange(float distance, bool fine)
{
    return static_cast<double>(distance) * (fine ? 0.005 : 0.043125);
}

inline double cardFieldWheelValue(int field, double value, float detents, bool fine)
{
    if (field == 1) return value + static_cast<double>(detents) * (fine ? 0.04 / 3.0 : 0.15);
    return value * std::pow(field == 0 ? 1.24 : 1.22,
        static_cast<double>(detents) / 3.0 * (fine ? 0.1 : 1.0));
}

inline bool nodeReadoutBridgeContains(juce::Rectangle<float> card, juce::Point<float> anchor,
                                     juce::Point<float> pointer)
{
    if (card.expanded(4.0f).contains(pointer)) return true;
    const auto edge = juce::Point<float>(std::clamp(anchor.x, card.getX(), card.getRight()),
        anchor.y < card.getY() ? card.getY() : card.getBottom());
    return juce::Line<float>(anchor, edge).findNearestPointTo(pointer).getDistanceFrom(pointer) <= 12.0f;
}

inline NodeReadoutPlacement nodeReadoutPlacement(juce::Point<float> anchor,
                                                 juce::Rectangle<float> plot, bool preferBelow,
                                                 float requestedWidth = 124.0f, float requestedHeight = 72.0f,
                                                 float minimumHeight = 0.0f, bool preserveNodeColumn = false)
{
    const float width = std::clamp(requestedWidth, 0.0f, std::max(0.0f, plot.getWidth()));
    float height = std::clamp(requestedHeight, 0.0f, std::max(0.0f, plot.getHeight()));
    const float compactHeight = minimumHeight > 0.0f ? std::min(minimumHeight, height) : height;
    const float aboveSpace = anchor.y - 14.0f - plot.getY();
    const float belowSpace = plot.getBottom() - anchor.y - 14.0f;
    bool below = preferBelow;
    const float preferredSpace = below ? belowSpace : aboveSpace;
    const float oppositeSpace = below ? aboveSpace : belowSpace;
    if (preserveNodeColumn && preferredSpace < compactHeight)
    {
        if (preferredSpace + 7.0f >= compactHeight)
        {
            height = std::min(height, preferredSpace + 7.0f);
            const float positionY = below ? anchor.y + 7.0f : anchor.y - 7.0f - height;
            return { juce::Rectangle<float>(anchor.x - width * 0.5f, positionY, width, height).constrainedWithin(plot),
                { anchor.x, anchor.y + (below ? 7.0f : -7.0f) }, below };
        }
        const float rightSpace = plot.getRight() - anchor.x - 14.0f;
        const float leftSpace = anchor.x - plot.getX() - 14.0f;
        if (std::max(rightSpace, leftSpace) >= width)
        {
            const float positionX = rightSpace >= width ? anchor.x + 14.0f : anchor.x - 14.0f - width;
            const float positionY = below ? anchor.y + 14.0f : anchor.y - 14.0f - height;
            return { juce::Rectangle<float>(positionX, positionY, width, height).constrainedWithin(plot),
                { anchor.x, anchor.y + (below ? 7.0f : -7.0f) }, below };
        }
    }
    if (preferredSpace < compactHeight && oppositeSpace > preferredSpace)
        below = !below;
    const float availableSpace = below ? belowSpace : aboveSpace;
    if (availableSpace >= compactHeight) height = std::min(height, availableSpace);
    const float positionY = below ? anchor.y + 14.0f : anchor.y - 14.0f - height;
    return { juce::Rectangle<float>(anchor.x - width * 0.5f, positionY, width, height).constrainedWithin(plot),
        { anchor.x, anchor.y + (below ? 7.0f : -7.0f) }, below };
}

inline float wheelPositionFromSlope(float slope)
{
    slope = std::clamp(slope, 6.0f, 96.0f);
    if (slope <= 36.0f) return slope / 60.0f;
    if (slope <= 48.0f) return 0.6f + (slope - 36.0f) / 120.0f;
    return 0.7f + (slope - 48.0f) / 240.0f;
}

inline float slopeFromWheelPosition(float position)
{
    position = std::clamp(position, 0.1f, 0.9f);
    if (position <= 0.6f) return position * 60.0f;
    if (position <= 0.7f) return 36.0f + (position - 0.6f) * 120.0f;
    return 48.0f + (position - 0.7f) * 240.0f;
}

inline float wheelVelocity(float detents, double elapsedMilliseconds)
{
    return std::clamp(detents / static_cast<float>(std::clamp(elapsedMilliseconds, 10.0, 500.0)), -1.0f, 1.0f);
}

inline bool reverseBellWheel(float gain, float target, float cursorGain, bool dragging)
{
    if (dragging) return target > 0.0f;
    if (gain >= 0.0f && target >= 0.0f) return true;
    const auto sign = [](float value) { return (value > 0.0f) - (value < 0.0f); };
    return sign(gain) != sign(target) && cursorGain > 0.0f;
}

inline float normalizedQuality(float quality)
{
    return 0.5f + std::log(std::clamp(quality, 0.025f, 40.0f)) / (2.0f * std::log(40.0f));
}

inline float qualityFromNormalized(float normalized)
{
    return std::clamp(std::exp((2.0f * std::clamp(normalized, 0.0f, 1.0f) - 1.0f)
        * std::log(40.0f)), 0.025f, 40.0f);
}

inline bool nodeSupportsQuality(int shape, float slope)
{
    return (shape != 2 && shape != 4 && shape != 9) || (slope > 6.0f && slope <= 96.0f);
}

inline float nodeDisplayGain(int shape, float gain, float quality, float slope)
{
    switch (shape)
    {
        case 1:
        case 3: return gain * 0.5f;
        case 2:
        case 4: return nodeSupportsQuality(shape, slope) ? 60.0f * normalizedQuality(quality) - 30.0f : 0.0f;
        case 5:
        case 6:
        case 9: return 0.0f;
        default: return gain;
    }
}

inline float draggedQuality(float quality, int shape, float anchorGain, float deltaY,
                            float plotHeight, bool directQuality)
{
    if (deltaY == 0.0f) return quality;
    const float change = directQuality
        ? (shape == 0 && anchorGain >= 0.0f ? 0.005f : -0.005f) * deltaY
        : (shape == 6 ? deltaY : -deltaY) / std::max(2.0f, 2.0f * std::floor(plotHeight * 0.5f));
    return qualityFromNormalized(normalizedQuality(quality) + change);
}
}
