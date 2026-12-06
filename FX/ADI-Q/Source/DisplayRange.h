#pragma once

#include <algorithm>
#include <array>
#include <cmath>

namespace adiq
{
inline constexpr std::array<float, 4> displayRanges { 3.0f, 6.0f, 12.0f, 30.0f };

inline float displayRangePeak(float gain, float targetGain, bool dynamicsEnabled)
{
    const auto magnitude = [](float value) { return std::isfinite(value) ? std::abs(value) : 0.0f; };
    return dynamicsEnabled ? std::max(magnitude(gain), magnitude(targetGain)) : magnitude(gain);
}

class AutomaticDisplayRange
{
public:
    static constexpr float baseRange = 12.0f;
    static constexpr float maximumRange = 30.0f;
    static constexpr double expansionSeconds = 0.080;
    static constexpr double contractionSeconds = 0.180;

    float target() const { return static_cast<float>(target_); }
    float displayed() const { return static_cast<float>(displayed_); }

    void resetHistory() {}

    void reset(float initialRange = baseRange)
    {
        if (!std::isfinite(initialRange)) return;
        target_ = std::clamp(initialRange, baseRange, maximumRange);
        displayed_ = target_;
    }

    float advance(float maximumMagnitude, double elapsedSeconds)
    {
        if (!std::isfinite(maximumMagnitude) || !std::isfinite(elapsedSeconds) || elapsedSeconds < 0.0)
            return displayed();
        const auto magnitude = std::abs(static_cast<double>(maximumMagnitude));
        target_ = std::clamp(static_cast<double>(baseRange) + std::max(0.0, magnitude - baseRange) * 1.08,
                             static_cast<double>(baseRange), static_cast<double>(maximumRange));
        if (elapsedSeconds == 0.0) return displayed();
        const auto timeConstant = target_ > displayed_ ? expansionSeconds : contractionSeconds;
        const auto blend = -std::expm1(-elapsedSeconds / timeConstant);
        displayed_ += (target_ - displayed_) * blend;
        if (std::abs(target_ - displayed_) < 0.0001) displayed_ = target_;
        return displayed();
    }

private:
    double target_ = baseRange;
    double displayed_ = baseRange;
};
}
