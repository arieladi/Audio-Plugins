#include "Dsp/ControlPrimitives.h"
#include <array>
#include <bit>
#include <cstdint>
#include <iostream>
#include <random>
#include <stdexcept>

void runSampleHistoryTests()
{
    std::mt19937 random(981);
    std::size_t comparisons = 0;
    for (const auto capacity : {0, 1, 2, 7, 31, 128, 255, 4096, 16384})
    {
        adil::SampleHistory scalar, blocked;
        scalar.prepare(capacity);
        blocked.prepare(capacity);
        for (int block = 0; block < 10000; ++block)
        {
            if (block % 173 == 0) { scalar.reset(); blocked.reset(); }
            if (block % 5 == 4)
            {
                std::array<float, 257> incoming;
                for (auto& input : incoming)
                {
                    input = std::bit_cast<float>(static_cast<std::uint32_t>(random()));
                    scalar.push(adil::finiteSample(input));
                }
                blocked.appendFinite(incoming);
                for (int age = 0; age <= capacity; age += std::max(1, capacity / 7))
                    if (std::bit_cast<std::uint32_t>(scalar.read(age)) != std::bit_cast<std::uint32_t>(blocked.read(age)))
                        throw std::runtime_error("Block append diverged from scalar history");
            }
            if (block % 3 == 1)
            {
                const auto input = std::bit_cast<float>(static_cast<std::uint32_t>(random()));
                const auto age = random() % (capacity + 1);
                const auto frames = random() % 129;
                std::array<float, 128> output;
                blocked.processConstant(input, age, std::span<float>(output.data(), frames));
                for (std::size_t index = 0; index < frames; ++index)
                {
                    const auto expected = scalar.process(input, age);
                    if (std::bit_cast<std::uint32_t>(output[index]) != std::bit_cast<std::uint32_t>(expected))
                        throw std::runtime_error("Constant input diverged from scalar delay");
                    ++comparisons;
                }
            }
            {
                adil::SampleHistory::Block view(blocked);
                const auto count = random() % 129;
                for (std::size_t frame = 0; frame < count; ++frame)
                {
                    const auto input = std::bit_cast<float>(static_cast<std::uint32_t>(random()));
                    const auto age = random() % (capacity + 1);
                    const auto expected = scalar.process(input, age);
                    const auto actual = view.process(input, age);
                    if (std::bit_cast<std::uint32_t>(expected) != std::bit_cast<std::uint32_t>(actual))
                        throw std::runtime_error("SampleHistory block mismatch");
                    ++comparisons;
                }
            }
            for (int frame = 0; frame < 7; ++frame)
            {
                const auto input = std::bit_cast<float>(static_cast<std::uint32_t>(random()));
                const auto age = random() % (capacity + 1);
                const auto expected = scalar.process(input, age);
                const auto actual = blocked.process(input, age);
                if (std::bit_cast<std::uint32_t>(expected) != std::bit_cast<std::uint32_t>(actual))
                    throw std::runtime_error("SampleHistory scalar continuation mismatch");
                ++comparisons;
            }
        }
    }
    std::cout << comparisons << " bit-exact history block and scalar comparisons\n";
}
