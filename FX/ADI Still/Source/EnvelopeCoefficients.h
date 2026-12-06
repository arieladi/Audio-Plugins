#pragma once

#include <algorithm>
#include <cmath>

namespace still
{
class EnvelopeCoefficients
{
public:
    struct Preparation
    {
        float attackMs;
        float releaseMs;
        float pivot;
        double ratePerMs;
        float modeScale;

        bool matches(const Preparation& other) const noexcept
        {
            return attackMs == other.attackMs && releaseMs == other.releaseMs &&
                   pivot == other.pivot && ratePerMs == other.ratePerMs && modeScale == other.modeScale;
        }
    };

    struct Pole
    {
        float pole;
        float complement;
    };

    struct Pair
    {
        Pole attack;
        Pole release;
    };

    static Preparation prepare(float attackControl, float releaseControl, double sampleRate,
                               int frameSize, int resolution, int binCount, bool hard) noexcept
    {
        const auto attackPosition = std::clamp(attackControl, 0.0f, 10.0f) * 0.1f;
        const auto releasePosition = std::clamp(releaseControl, 0.0f, 10.0f) * 0.1f;
        const auto attackLow = std::log(25.0f);
        const auto attackHigh = std::log(60000.0f);
        const auto releaseLow = std::log(10.0f);
        const auto releaseHigh = std::log(30000.0f);
        const auto attackMs = std::exp((attackHigh - attackLow) * attackPosition + attackLow);
        const auto releasePower = std::pow(releasePosition, 1.2f);
        const auto releaseMs = std::exp(releasePower * (releaseHigh - releaseLow) + releaseLow);
        const auto rate = static_cast<float>(sampleRate);
        const auto divisor = static_cast<float>(2 << std::clamp(resolution, 0, 3));
        const auto frameRate = (rate / static_cast<float>(frameSize)) * divisor;
        const auto pivot = (2000.0f / (rate * 0.5f)) * static_cast<float>(binCount);
        return { attackMs, releaseMs, pivot, static_cast<double>(frameRate) * 0.001, hard ? 4.0f : 1.0f };
    }

    static Pair atBin(const Preparation& preparation, int bin) noexcept
    {
        const auto frequencyScale = std::pow(preparation.pivot / static_cast<float>(bin + 1), 0.25f);
        const auto scaledFrequency = frequencyScale * preparation.modeScale;
        const auto attackTime = (preparation.attackMs * 0.25f) * scaledFrequency;
        const auto attackDenominator = attackTime / (preparation.attackMs * 4.0f) + 1.0f;
        const auto effectiveAttack = std::abs(1.0f / attackDenominator) * attackTime;
        const auto releaseTime = (preparation.releaseMs * 0.25f) * scaledFrequency;
        const auto releaseDenominator = releaseTime / preparation.releaseMs + 1.0f;
        const auto effectiveRelease = std::abs(1.0f / releaseDenominator) * releaseTime;
        return { poleFor(effectiveAttack, preparation.ratePerMs), poleFor(effectiveRelease, preparation.ratePerMs) };
    }

    static float apply(float state, float target, float attackStep, float releaseStep) noexcept
    {
        const auto difference = target - state;
        const auto positive = difference > 0.0f ? difference : 0.0f;
        const auto negative = difference < 0.0f ? difference : 0.0f;
        state += positive * attackStep;
        state += negative * releaseStep;
        return state;
    }

private:
    static Pole poleFor(float milliseconds, double ratePerMs) noexcept
    {
        const auto exponent = 1.0 / (std::max(static_cast<double>(milliseconds), 0.000000001) * ratePerMs);
        const auto pole = std::pow(static_cast<double>(0.1f), exponent);
        return { static_cast<float>(pole), static_cast<float>(1.0 - pole) };
    }
};
}
