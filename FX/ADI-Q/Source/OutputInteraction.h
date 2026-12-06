#pragma once

#include <algorithm>
#include <cmath>

namespace adiq
{
inline constexpr double outputLevelBandWidth = 2.4;

inline double outputDragGainPerPixel(double logicalPixelsPerSecond, bool fine)
{
    if (fine) return 0.012;
    return 0.012 + std::min(0.044, std::abs(logicalPixelsPerSecond) * 0.0011);
}

class OutputLevelCurve final
{
public:
    explicit OutputLevelCurve(double width = outputLevelBandWidth) : bandWidth(width) {}

    double change(double level, double unacceleratedChange) const
    {
        if (!std::isfinite(level) || !std::isfinite(unacceleratedChange) || unacceleratedChange == 0.0) return 0.0;
        return gainForPosition(positionForGain(level) + unacceleratedChange) - level;
    }

private:
    double positionForGain(double gain) const
    {
        const auto magnitude = std::abs(gain);
        return std::copysign(std::min(magnitude, bandWidth)
            + std::clamp(magnitude - bandWidth, 0.0, 2.0 * bandWidth) / 2.0
            + std::clamp(magnitude - 3.0 * bandWidth, 0.0, 3.0 * bandWidth) / 3.0
            + std::max(0.0, magnitude - 6.0 * bandWidth) / 4.5, gain);
    }

    double gainForPosition(double position) const
    {
        const auto magnitude = std::abs(position);
        return std::copysign(magnitude + std::max(0.0, magnitude - bandWidth)
            + std::max(0.0, magnitude - 2.0 * bandWidth)
            + 1.5 * std::max(0.0, magnitude - 3.0 * bandWidth), position);
    }

    double bandWidth;
};

class OutputDragAcceleration final
{
public:
    explicit OutputDragAcceleration(double bandWidth = outputLevelBandWidth) : levelCurve(bandWidth) {}

    double change(double level, double distance, double elapsedMilliseconds, bool fine)
    {
        if (!std::isfinite(level) || !std::isfinite(distance) || !std::isfinite(elapsedMilliseconds)) return 0.0;
        auto movement = distance;
        if (!started)
        {
            initialDistance += distance;
            if (std::abs(initialDistance) <= 9.0) return 0.0;
            movement = initialDistance - std::copysign(9.0, initialDistance);
            started = true;
        }
        return levelCurve.change(level, movement * outputDragGainPerPixel(
            1000.0 * distance / std::max(1.0, elapsedMilliseconds), fine));
    }

    void reset() { initialDistance = 0.0; started = false; }

private:
    double initialDistance = 0.0;
    bool started = false;
    OutputLevelCurve levelCurve;
};

class OutputWheelAcceleration final
{
public:
    explicit OutputWheelAcceleration(double bandWidth = outputLevelBandWidth) : levelCurve(bandWidth) {}

    double change(double level, float detents, double elapsedMilliseconds, bool fine) const
    {
        if (!std::isfinite(detents) || !std::isfinite(elapsedMilliseconds)) return 0.0;
        const auto interval = std::clamp(elapsedMilliseconds, 10.0, 500.0);
        const auto velocity = std::clamp(static_cast<double>(detents) / interval, -1.0, 1.0);
        if (!fine) return levelCurve.change(level, 24.0 * velocity);
        constexpr double fineStepsPerDb = 1500.0;
        const auto gainPerDetent = std::round(2.4 * fineStepsPerDb / interval) / fineStepsPerDb;
        return levelCurve.change(level, gainPerDetent * (velocity * interval));
    }

private:
    OutputLevelCurve levelCurve;
};
}
