#include "Dsp/EnvelopePrimitives.h"
#include <iostream>
#include <utility>

namespace
{
using Envelope = adil::AdaptiveEnvelope;
using View = Envelope::StereoBlockView;
using States = std::array<Envelope, 2>;

void requireSame(float expected, float actual)
{
    if (std::bit_cast<std::uint32_t>(expected) != std::bit_cast<std::uint32_t>(actual))
        throw std::runtime_error("Paired envelope tangent must preserve exact arithmetic and history");
}

std::pair<float, bool> firstSample(float input, float duration, float rate)
{
    const auto proportional = (std::abs(input) * duration) * 0.1f;
    const auto samples = std::max(adil::envelopeEpsilon, ((duration - proportional) + proportional) * rate);
    const auto logarithm = std::clamp(-2.3025851f / samples, -88.0f, 88.0f);
    constexpr auto step = std::numbers::ln2_v<double> / 2048.0;
    const auto index = static_cast<int>(logarithm * static_cast<float>(1.0 / step));
    const auto remainder = ((index % 2048) + 2048) % 2048;
    const auto exponent = (index - remainder) / 2048;
    const auto power = std::bit_cast<double>(static_cast<std::uint64_t>(exponent + 1023) << 52);
    const auto tangent = (1.0 + logarithm - index * step)
        * (std::exp(static_cast<double>(remainder) * step) * power);
    const auto increment = input * (1.0f - static_cast<float>(tangent));
    return {static_cast<float>(0.0 + static_cast<double>(increment)), index == 0};
}

void checkBoundary(double rate, std::array<std::size_t, 3>& categories)
{
    constexpr auto step = std::numbers::ln2_v<double> / 2048.0;
    const auto transition = std::bit_cast<std::uint32_t>(2.3025851f / static_cast<float>(step));
    std::vector<float> periods{1.0f, 128.0f, 4096.0f, 8192.0f, 65536.0f, 1.0e8f};
    for (int offset = -32; offset <= 32; ++offset)
        periods.push_back(std::bit_cast<float>(static_cast<std::uint32_t>(static_cast<std::int64_t>(transition) + offset)));
    for (const auto leftPeriod : periods)
        for (const auto rightPeriod : periods)
        {
            States scalar, stereo;
            for (auto& state : scalar) state.prepare(rate);
            for (auto& state : stereo) state.prepare(rate);
            const std::array input{1.0f, -1.0f};
            const std::array duration{leftPeriod / static_cast<float>(rate), rightPeriod / static_cast<float>(rate)};
            std::array<float, 2> output{};
            const View time{duration.data(), 0.0f, 2};
            const View shape{nullptr, 1.0f, 0};
            const View smoothing{nullptr, 0.0f, 2};
            Envelope::processStereo(stereo[0], stereo[1], 1, {input.data(), 0.0f, 2},
                time, time, shape, shape, smoothing, smoothing, output.data());
            std::size_t zeroCount = 0;
            for (std::size_t channel = 0; channel < input.size(); ++channel)
            {
                const auto [expected, zero] = firstSample(input[channel], duration[channel], static_cast<float>(rate));
                requireSame(expected, output[channel]);
                requireSame(scalar[channel].process(input[channel], duration[channel], duration[channel],
                    1.0f, 1.0f, 0.0f, 0.0f, true), output[channel]);
                zeroCount += static_cast<std::size_t>(zero);
            }
            ++categories[zeroCount];
        }
}

void checkHistory(double rate)
{
    States scalar, stereo;
    for (auto& state : scalar) state.prepare(rate);
    for (auto& state : stereo) state.prepare(rate);
    for (std::size_t sample = 0; sample < 1031; ++sample)
    {
        if (sample == 511)
        {
            for (auto& state : scalar) state.reset();
            for (auto& state : stereo) state.reset();
        }
        const auto scale = sample % 17 < 9 ? 1.0e-6f : 1.0f;
        const std::array input{scale * static_cast<float>(static_cast<int>(sample % 7) - 3),
            scale * static_cast<float>(static_cast<int>(sample % 11) - 5)};
        const std::array duration{sample % 13 < 6 ? 0.01f : 2.0f, sample % 19 < 8 ? 3.0f : 0.002f};
        const View time{duration.data(), 0.0f, 2};
        const View shape{nullptr, 0.5f, 0};
        const View smoothing{nullptr, sample % 23 < 11 ? 0.0f : 0.02f, 0};
        std::array<float, 2> expected{}, actual{};
        for (std::size_t channel = 0; channel < input.size(); ++channel)
            expected[channel] = scalar[channel].process(input[channel], duration[channel], duration[channel],
                shape.scalar, shape.scalar, smoothing.scalar, smoothing.scalar, true);
        Envelope::processStereo(stereo[0], stereo[1], 0, {}, {}, {}, {}, {}, {}, {}, nullptr);
        if (sample % 7 == 3)
            for (std::size_t channel = 0; channel < input.size(); ++channel)
                actual[channel] = stereo[channel].process(input[channel], duration[channel], duration[channel],
                    shape.scalar, shape.scalar, smoothing.scalar, smoothing.scalar, true);
        else
            Envelope::processStereo(stereo[0], stereo[1], 1, {input.data(), 0.0f, 2},
                time, time, shape, shape, smoothing, smoothing, actual.data());
        for (std::size_t channel = 0; channel < input.size(); ++channel)
            requireSame(expected[channel], actual[channel]);
    }
}
}

void runEnvelopeTangentTests()
{
    std::array<std::size_t, 3> categories{};
    for (const auto rate : {44100.0, 48000.0, 192000.0, 3072000.0})
    {
        checkBoundary(rate, categories);
        checkHistory(rate);
    }
    for (const auto count : categories)
        if (count == 0) throw std::runtime_error("Envelope tangent boundary categories must all be exercised");
    std::cout << "PASS envelope tangent boundaries, mixed lanes, smoothing, cache handoff and reset\n";
}
