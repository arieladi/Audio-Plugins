#pragma once

#include <algorithm>
#include <cmath>

namespace still
{
class DetectorEnvelope
{
public:
    struct Coefficients
    {
        float pole;
        float step;
    };

    static Coefficients prepare(double sampleRate, int frameSize, int resolution) noexcept
    {
        const auto rate = static_cast<float>(sampleRate);
        const auto divisor = static_cast<float>(2 << std::clamp(resolution, 0, 3));
        const auto frameRate = (rate / static_cast<float>(frameSize)) * divisor;
        const auto ratePerMs = static_cast<double>(frameRate) * 0.001;
        const auto pole = static_cast<float>(std::pow(static_cast<double>(0.1f), 1.0 / (50.0 * ratePerMs)));
        return { pole, 1.0f - pole };
    }

    static float apply(float state, float magnitude, const Coefficients& coefficients) noexcept
    {
        state *= coefficients.pole;
        state += magnitude * coefficients.step;
        return state;
    }
};
}
