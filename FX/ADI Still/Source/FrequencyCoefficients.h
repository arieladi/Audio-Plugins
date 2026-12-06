#pragma once

#include <algorithm>
#include <cmath>

namespace still
{
class FrequencyCoefficients
{
public:
    struct Preparation
    {
        float sharpWidth;
        float baselineWidth;
        float exponent;
        float pivot;
        float length;
        float sharpCap;
    };

    struct Pair
    {
        float sharp;
        float baseline;
    };

    static Preparation prepare(float sharpness, float selectivity, double sampleRate,
                               int frameSize, int binCount, bool hard) noexcept
    {
        const auto sharpPosition = std::clamp(sharpness, 0.0f, 10.0f) * 0.1f;
        const auto baselinePosition = std::clamp(selectivity, 0.0f, 10.0f) * 0.1f;
        const auto shape = std::pow(sharpPosition, 0.7f);
        const auto baselineShape = std::pow(baselinePosition, 2.0f);
        const auto maximumWidth = hard ? 1200.0f : 800.0f;
        const auto sharpWidth = interpolate(15.0f, maximumWidth, shape);
        const auto baselineWidth = interpolate(9.0f, 180.0f, baselineShape);
        const auto exponent = 1.0f - interpolate(0.01f, 1.0f, shape);
        const auto rate = static_cast<float>(sampleRate);
        const auto pivot = (1000.0f / (rate * 0.5f)) * static_cast<float>(binCount);
        const auto length = (2048.0f / static_cast<float>(frameSize)) * static_cast<float>(binCount);
        return { sharpWidth, baselineWidth, exponent, pivot, length, maximumWidth * 2.0f };
    }

    static Pair atBin(const Preparation& preparation, int bin) noexcept
    {
        if (bin <= 0) return { 0.0f, 0.0f };
        const auto position = static_cast<float>(bin);
        const auto ratio = position <= preparation.pivot ? preparation.pivot / position
            : std::pow(preparation.pivot / position, preparation.exponent);
        return { feedback(ratio, preparation.sharpWidth, preparation.sharpCap, preparation.length),
                 feedback(ratio, preparation.baselineWidth, 360.0f, preparation.length) };
    }

private:
    static float interpolate(float lower, float upper, float position) noexcept
    {
        const auto lowLog = std::log(lower);
        const auto highLog = std::log(upper);
        return std::exp((highLog - lowLog) * position + lowLog);
    }

    static float feedback(float ratio, float width, float cap, float length) noexcept
    {
        const auto scaled = ratio * width;
        const auto denominator = scaled / cap + 1.0f;
        const auto inverse = std::abs(1.0f / denominator);
        const auto normalized = (inverse * scaled) / length;
        return static_cast<float>(std::exp(static_cast<double>(normalized) * -6.283185307179586));
    }
};
}
