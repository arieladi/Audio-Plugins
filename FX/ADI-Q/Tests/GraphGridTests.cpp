#include "GraphGrid.h"

#include <array>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <vector>

namespace
{
void requireGraphGrid(bool condition, const char* message)
{
    if (!condition) throw std::runtime_error(message);
}

std::vector<adiq::LogFrequencyTick> ticksFor(double minimum, double maximum)
{
    std::vector<adiq::LogFrequencyTick> ticks;
    adiq::forEachLogFrequencyTick(minimum, maximum,
        [&ticks](const adiq::LogFrequencyTick& tick) { ticks.push_back(tick); });
    return ticks;
}
}

void runADIQGraphGridTests()
{
    const auto full = ticksFor(10.0, 30000.0);
    requireGraphGrid(full.size() == 30 && full.front().frequency == 10.0 && full.back().frequency == 30000.0,
        "The full frequency grid must contain all nine logarithmic divisions in each visible decade");
    requireGraphGrid(full.front().position == 0.0 && full.back().position == 1.0,
        "Frequency-grid endpoints must retain their exact normalized axis positions");
    std::size_t labelledCount = 0;
    for (std::size_t index = 0; index < full.size(); ++index)
    {
        const auto& tick = full[index];
        if (index > 0)
            requireGraphGrid(tick.frequency > full[index - 1].frequency && tick.position > full[index - 1].position,
                "Frequency ticks must be unique and strictly ordered in log space");
        const auto expected = std::log(tick.frequency / 10.0) / std::log(3000.0);
        requireGraphGrid(std::abs(tick.position - expected) < 1.0e-12,
            "Every minor grid line must use the logarithmic frequency mapping");
        const auto division = static_cast<int>(std::round(tick.frequency / std::pow(10.0, std::floor(std::log10(tick.frequency)))));
        requireGraphGrid(tick.labelled == (division == 1 || division == 2 || division == 5),
            "Only one, two and five divisions may carry a frequency label");
        requireGraphGrid(tick.decade == (division == 1),
            "Decade emphasis must be independent of whether minor divisions carry labels");
        if (tick.labelled) ++labelledCount;
    }
    requireGraphGrid(labelledCount == 11, "The full axis must retain its eleven principal frequency labels");
    const auto decade = ticksFor(10.0, 100.0);
    requireGraphGrid(decade.size() == 10, "A decade must include its upper boundary only once");
    const auto octaveOne = decade[3].position - decade[1].position;
    const auto octaveTwo = decade[7].position - decade[3].position;
    requireGraphGrid(std::abs(octaveOne - octaveTwo) < 1.0e-12,
        "Twenty-to-forty and forty-to-eighty must have equal horizontal spacing");
    const auto clipped = ticksFor(23.0, 6800.0);
    requireGraphGrid(clipped.size() == 22 && clipped.front().frequency == 30.0 && clipped.back().frequency == 6000.0,
        "Zoomed ranges must clip decade divisions rather than stretch or invent ticks at the edges");
    for (const auto& tick : clipped)
        requireGraphGrid(tick.position > 0.0 && tick.position < 1.0,
            "Clipped ticks must remain strictly inside a non-aligned view");
    const auto aligned = ticksFor(20.0, 80.0);
    requireGraphGrid(aligned.size() == 7 && aligned.front().position == 0.0 && aligned.back().position == 1.0,
        "A zoom with aligned minor boundaries must include both endpoint lines");
    const auto invalid = std::numeric_limits<double>::quiet_NaN();
    requireGraphGrid(ticksFor(0.0, 30000.0).empty() && ticksFor(100.0, 10.0).empty()
        && ticksFor(invalid, 30000.0).empty(), "Invalid log axes must not produce grid lines");
    const std::array<double, 6> ranges { 3.0, 6.0, 12.0, 15.0, 25.0, 30.0 };
    const std::array<double, 6> steps { 1.0, 1.0, 3.0, 3.0, 5.0, 10.0 };
    for (std::size_t index = 0; index < ranges.size(); ++index)
    {
        std::vector<double> gains;
        adiq::forEachGainGridTick(ranges[index], [&gains](double gain) { gains.push_back(gain); });
        requireGraphGrid(adiq::gainGridStep(ranges[index]) == steps[index]
            && gains.front() == -ranges[index] && gains.back() == ranges[index],
            "Gain grids must use the intended integer step and include both signed range endpoints");
        requireGraphGrid(gains.size() == static_cast<std::size_t>(2.0 * ranges[index] / steps[index] + 1.0),
            "Gain labels and gain grid lines must share the same complete tick set");
        std::size_t zeroCount = 0;
        for (const auto gain : gains)
        {
            requireGraphGrid(gain == std::round(gain), "Gain labels must represent exact integer decibels");
            if (gain == 0.0) ++zeroCount;
            else requireGraphGrid(std::abs(gain) >= 1.0 && std::round(gain) != 0.0,
                "A nonzero small-range gain label must never round to a duplicate zero");
        }
        requireGraphGrid(zeroCount == 1, "Each gain scale must have exactly one zero reference");
    }
    for (const auto scale : { 12.001, 13.08, 14.99, 15.001, 20.64, 24.99, 25.001, 29.99 })
    {
        std::vector<double> gains;
        adiq::forEachGainGridTick(scale, [&gains](double gain) { gains.push_back(gain); });
        const auto step = scale <= 15.0 ? 3.0 : scale <= 25.0 ? 5.0 : 10.0;
        requireGraphGrid(adiq::gainGridStep(scale) == step && !gains.empty(),
            "Intermediate animated scales must use a readable three, five or ten decibel grid");
        requireGraphGrid(gains.front() == -gains.back() && std::abs(gains.front()) <= scale,
            "Animated grid boundaries must be symmetric and never exceed the current range");
        requireGraphGrid(gains.size() == static_cast<std::size_t>(2.0 * std::floor(scale / step) + 1.0),
            "Animated grids must retain every whole step without inventing fractional boundary labels");
        for (std::size_t index = 0; index < gains.size(); ++index)
            requireGraphGrid(std::isfinite(gains[index]) && std::abs(gains[index]) <= scale
                && (index == 0 || gains[index] - gains[index - 1] == step),
                "Every animated tick must be finite, in bounds and exactly one gain step apart");
    }
    std::size_t invalidTicks = 0;
    adiq::forEachGainGridTick(invalid, [&invalidTicks](double) { ++invalidTicks; });
    adiq::forEachGainGridTick(-12.0, [&invalidTicks](double) { ++invalidTicks; });
    adiq::forEachGainGridTick(0.0, [&invalidTicks](double) { ++invalidTicks; });
    adiq::forEachGainGridTick(std::numeric_limits<double>::infinity(), [&invalidTicks](double) { ++invalidTicks; });
    requireGraphGrid(invalidTicks == 0, "Invalid gain scales must not produce ticks");
    std::cout << "Logarithmic frequency divisions and gain label grid tests passed\n";
}
