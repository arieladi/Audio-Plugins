#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <numbers>

namespace adi::view
{
// The centre is a unity peak. The second matching frequency and Nyquist have
// the same gain as the continuous-time resonator at those frequencies.
struct ListeningResonator
{
    double b0{}, b1{}, b2{}, a1{}, a2{};

    static ListeningResonator design(double rate, double hz, double octaves) noexcept
    {
        const double requested = hz / rate;
        const double centre = std::min(requested, static_cast<double>(.49f));
        const double lower = std::min(requested * std::exp2(-.5 * octaves), static_cast<double>(.48f));
        const double width = (centre - lower) * (centre + lower) / lower;
        const double nyquistDistance = .25 - centre * centre;
        const double widthProduct = .5 * width;
        const double norm = std::hypot(nyquistDistance, widthProduct);
        const double nyquistGain = widthProduct / norm;
        const double peakDistance = nyquistDistance / norm;

        const double peak = std::tan(std::numbers::pi * centre);
        const double reflected = std::tan(2. * std::numbers::pi * centre * centre);
        const double ratio = peak / reflected;
        const double squaredRatio = ratio * ratio;
        const double poleFrequency = peakDistance * peak * peak;
        const double poleWidth = peak * nyquistGain
            * std::sqrt(std::max(0., squaredRatio - 2. / (1. + peakDistance)));
        const double zeroWidth = peak * nyquistGain * std::sqrt(std::max(0., squaredRatio - 2.));
        const double scale = 1. / (1. + poleFrequency + poleWidth);
        return { (nyquistGain + zeroWidth) * scale, -2. * nyquistGain * scale,
                 (nyquistGain - zeroWidth) * scale, 2. * (poleFrequency - 1.) * scale,
                 (1. + poleFrequency - poleWidth) * scale };
    }
};

class SpectrumListen
{
public:
    static constexpr int defaultWidth = 200;
    static constexpr int maximumWidth = 700;
    static double bandwidth(int step) noexcept { return std::clamp(step, 1, maximumWidth) * .01; }
    static std::uint32_t selection(int hz, int step) noexcept
    {
        return static_cast<std::uint32_t>(std::clamp(hz, 20, 48000))
            | (static_cast<std::uint32_t>(std::clamp(step, 1, maximumWidth)) << 16u);
    }
    void reset() noexcept { *this = {}; }
    bool active() const noexcept { return current.id != 0 || remaining > 0; }

    void process(float* left, float* right, int frames, double rate, std::uint32_t wanted) noexcept
    {
        for (int offset = 0; offset < frames;)
        {
            if (remaining == 0 && current.id != wanted)
            {
                previous = current;
                current = {};
                current.id = wanted;
                if (wanted != 0)
                    current.coefficients = ListeningResonator::design(rate, wanted & 65535u, bandwidth(static_cast<int>(wanted >> 16u)));
                duration = std::max(1, static_cast<int>(std::lround(rate * .01)));
                remaining = duration;
                increment = 1. / duration;
            }
            if (!active()) return;
            const int count = remaining > 0 ? std::min(remaining, frames - offset) : frames - offset;
            for (int n = 0; n < count; ++n)
            {
                const int index = offset + n;
                const double mix = remaining > 0 ? (duration - remaining + n + 1.) * increment : 1.;
                const auto sample = [&](double input, int channel)
                {
                    const double output = current.apply(input, channel);
                    if (remaining == 0) return static_cast<float>(output);
                    const double old = previous.apply(input, channel);
                    return static_cast<float>(old + mix * (output - old));
                };
                left[index] = sample(left[index], 0);
                if (right != nullptr) right[index] = sample(right[index], 1);
            }
            if (remaining > 0) remaining -= count;
            offset += count;
        }
    }
private:
    struct Filter
    {
        ListeningResonator coefficients;
        std::uint32_t id{};
        double z1[2]{}, z2[2]{};
        double apply(double input, int channel) noexcept
        {
            if (id == 0) return input;
            if (!std::isfinite(input)) input = 0.;
            const auto& c = coefficients;
            const double output = c.b0 * input + z1[channel];
            z1[channel] = c.b1 * input - c.a1 * output + z2[channel];
            z2[channel] = c.b2 * input - c.a2 * output;
            return output;
        }
    };
    Filter current{}, previous{};
    int duration{}, remaining{};
    double increment{};
};
}
