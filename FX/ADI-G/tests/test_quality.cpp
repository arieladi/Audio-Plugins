#include "../Source/Quality.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <vector>

namespace
{
using Stereo = std::array<std::vector<float>, 2>;

Stereo impulse(double rate, int factor, bool lookahead, int partition, int& latency)
{
    adig::Quality quality;
    quality.prepare(rate, partition, factor);
    latency = quality.latencySamples(lookahead);
    const auto frames = static_cast<std::size_t>(latency + 513);
    Stereo audio{std::vector<float>(frames), std::vector<float>(frames)};
    audio[0][128] = 1;
    audio[1][129] = -.5f;
    for (int i = 0; i < static_cast<int>(frames); i += partition)
    {
        float* planes[]{audio[0].data() + i, audio[1].data() + i};
        const auto unity = [](float* const*, const float* const*, float* const* gain, int n)
        {
            for (int ch = 0; ch < 2; ++ch)
                std::fill_n(gain[ch], n, 1.f);
        };
        quality.process(planes, nullptr, std::min(partition, static_cast<int>(frames) - i), lookahead, 0.f,
                        {0, 0}, {1, 1}, unity);
    }
    return audio;
}
} // namespace

int main()
{
    try
    {
        for (int rate : {44100, 48000, 88200, 96000, 176400, 192000, 352800, 384000, 705600, 768000})
            for (int factor : {1, 2, 4})
                for (bool enabled : {false, true})
                {
                    int latency = 0, oddLatency = 0;
                    const auto regular = impulse(rate, factor, enabled, 512, latency);
                    const auto odd = impulse(rate, factor, enabled, 127, oddLatency);
                    if (oddLatency != latency)
                        throw std::runtime_error("block-dependent latency");
                    for (std::size_t ch = 0; ch < 2; ++ch)
                    {
                        const auto& out = regular[ch];
                        const auto peak = std::max_element(out.begin(), out.end(), [](float a, float b)
                                                           { return std::abs(a) < std::abs(b); });
                        if (std::distance(out.begin(), peak) != 128 + static_cast<int>(ch) + latency)
                            throw std::runtime_error("impulse disagrees with declared delay");
                        for (std::size_t i = 0; i < out.size(); ++i)
                            if (!std::isfinite(out[i]) || std::abs(out[i] - odd[ch][i]) > 2e-6f)
                                throw std::runtime_error("partition error in oversampling");
                    }
                    const int knownFir = factor == 1 ? 0 : (rate == 48000 ? (factor == 2 ? 34 : 40) : -1);
                    const int reserve = static_cast<int>(.01 * rate * factor);
                    if (knownFir >= 0 &&
                        latency != knownFir + (enabled ? (reserve + factor - 1) / factor : 0))
                        throw std::runtime_error("incorrect fixed quality delay");
                }
        std::cout << "60 device-rate/quality/ahead cells, two block sizes, passed\n";
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
