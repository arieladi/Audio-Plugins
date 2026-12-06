#pragma once

#include <algorithm>
#include <cmath>

namespace adiq
{
struct LogFrequencyTick
{
    double frequency = 0.0;
    double position = 0.0;
    bool labelled = false;
    bool decade = false;
};

template <typename Visitor>
void forEachLogFrequencyTick(double minimumHz, double maximumHz, Visitor&& visitor)
{
    if (!std::isfinite(minimumHz) || !std::isfinite(maximumHz) || minimumHz <= 0.0 || maximumHz <= minimumHz)
        return;
    const auto firstDecade = static_cast<int>(std::floor(std::log10(minimumHz)));
    const auto lastDecade = static_cast<int>(std::floor(std::log10(maximumHz)));
    const auto lowerLog = std::log(minimumHz);
    const auto logSpan = std::log(maximumHz) - lowerLog;
    for (int exponent = firstDecade; exponent <= lastDecade; ++exponent)
    {
        const auto decade = std::pow(10.0, static_cast<double>(exponent));
        for (int division = 1; division <= 9; ++division)
        {
            const auto frequency = decade * static_cast<double>(division);
            if (!std::isfinite(frequency) || frequency < minimumHz * (1.0 - 1.0e-12)
                || frequency > maximumHz * (1.0 + 1.0e-12))
                continue;
            visitor(LogFrequencyTick { frequency, std::clamp((std::log(frequency) - lowerLog) / logSpan, 0.0, 1.0),
                division == 1 || division == 2 || division == 5, division == 1 });
        }
    }
}

inline double gainGridStep(double displayRange)
{
    if (!std::isfinite(displayRange) || displayRange <= 0.0) return 0.0;
    if (displayRange <= 6.0) return 1.0;
    if (displayRange <= 15.0) return 3.0;
    if (displayRange <= 25.0) return 5.0;
    if (displayRange <= 30.0) return 10.0;
    return std::pow(10.0, std::floor(std::log10(displayRange)));
}

template <typename Visitor>
void forEachGainGridTick(double displayRange, Visitor&& visitor)
{
    const auto step = gainGridStep(displayRange);
    if (step <= 0.0) return;
    const auto outermost = static_cast<int>(std::floor(displayRange / step));
    for (int index = -outermost; index <= outermost; ++index)
        visitor(static_cast<double>(index) * step);
}
}
