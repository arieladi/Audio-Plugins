#pragma once

#include <algorithm>
#include <cmath>

namespace adi
{
// Carry fractional samples between display columns so their time axis stays
// aligned with host time even when the sample rate is not divisible by 120.
class MeterColumnClock
{
public:
    void prepare(double sampleRate) noexcept
    {
        samplesPerColumn = std::max(1.0, sampleRate / 120.0);
        reset();
    }

    void reset() noexcept
    {
        remainder = 0.0;
        advance();
    }

    int length() const noexcept { return samples; }

    void advance() noexcept
    {
        const double next = samplesPerColumn + remainder;
        samples = static_cast<int>(std::floor(next + 0.5));
        remainder = next - samples;
    }

private:
    double samplesPerColumn = 400.0;
    double remainder = 0.0;
    int samples = 400;
};
}
