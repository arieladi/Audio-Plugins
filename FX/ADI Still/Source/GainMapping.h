#pragma once

#include <cmath>

namespace still
{
class GainMapping
{
public:
    static float toLinear(float decibels) noexcept
    {
        const auto scale = static_cast<float>(std::log(10.0) / 20.0);
        return std::exp(decibels * scale);
    }
};
}
