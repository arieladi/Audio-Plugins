#include "Dsp/VariableAverage.h"
#include <array>
#include <bit>
#include <cstdint>
#include <iostream>
#include <random>
#include <stdexcept>

namespace
{
void requireAverage(bool condition, const char* message)
{
    if (!condition) throw std::runtime_error(message);
}

bool sameSample(float first, float second)
{
    return std::bit_cast<std::uint32_t>(first) == std::bit_cast<std::uint32_t>(second);
}
}

void runAverageBlockTests()
{
    std::mt19937 random(297411);
    std::size_t comparisons = 0;
    for (const std::size_t capacity : {1, 2, 7, 16, 257, 2409, 9609})
    {
        for (const std::size_t stride : {1, 2, 3, 7})
        {
            adil::VariableAverage scalar, blocked;
            scalar.prepare(48000.0, capacity);
            blocked.prepare(48000.0, capacity);
            const auto lane = stride - 1;
            const std::array<std::size_t, 8> sizes{0, 1, 2, 7, 31, 127, 513, capacity * 2 + 3};
            for (std::size_t round = 0; round < 160; ++round)
            {
                if (round % 23 == 0) { scalar.reset(); blocked.reset(); }
                const auto window = round % 11 == 0 ? capacity : 1 + random() % capacity;
                requireAverage(scalar.setWindow(window) && blocked.setWindow(window), "Average window rejected");
                requireAverage(!scalar.setWindow(0) && !blocked.setWindow(0), "Average accepted zero window");
                requireAverage(!scalar.setWindow(capacity + 1) && !blocked.setWindow(capacity + 1), "Average accepted oversized window");
                const auto frames = sizes[round % sizes.size()];
                std::vector<float> input(frames * stride, 42.0f), output(frames * stride, 42.0f), expected(frames);
                for (std::size_t sample = 0; sample < frames; ++sample)
                {
                    const auto value = std::bit_cast<float>(static_cast<std::uint32_t>(random()));
                    input[sample * stride + lane] = value;
                    expected[sample] = scalar.process(value);
                }
                std::size_t reads = 0, writes = 0;
                blocked.processBlock(frames,
                    [&](std::size_t sample) { ++reads; return input[sample * stride + lane]; },
                    [&](std::size_t sample, float value) { ++writes; output[sample * stride + lane] = value; });
                requireAverage(reads == frames && writes == frames, "Average callback count differs");
                requireAverage(blocked.windowSize() == scalar.windowSize(), "Average window changed during block");
                for (std::size_t sample = 0; sample < frames; ++sample)
                {
                    requireAverage(sameSample(expected[sample], output[sample * stride + lane]), "Average block sample differs");
                    for (std::size_t channel = 0; channel < lane; ++channel)
                        requireAverage(output[sample * stride + channel] == 42.0f, "Average overwrote another lane");
                    ++comparisons;
                }
                requireAverage(scalar.setWindow(capacity) && blocked.setWindow(capacity), "Average history expansion failed");
                for (std::size_t sample = 0; sample < 17; ++sample)
                {
                    const auto value = std::bit_cast<float>(static_cast<std::uint32_t>(random()));
                    requireAverage(sameSample(scalar.process(value), blocked.process(value)), "Average scalar continuation differs");
                    ++comparisons;
                }
            }
        }
    }
    std::cout << "PASS " << comparisons << " bit-exact average block, wrap, window and scalar continuation checks\n";
}
