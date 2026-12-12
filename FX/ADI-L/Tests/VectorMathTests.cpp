#include "Dsp/VectorMath.h"
#include <iostream>
#include <random>
#include <stdexcept>

void runVectorMathTests()
{
    std::mt19937 random(44017);
    constexpr std::size_t count = 1000003;
    std::vector<float> input(count), output(count);
    for (std::size_t index = 0; index < count; ++index)
        input[index] = std::bit_cast<float>(static_cast<std::uint32_t>(
            (random() & 0x807fffffU) | ((random() % 254U) << 23)));
    adil::approximateDecibelsBlock(input.data(), output.data(), count);
    for (std::size_t index = 0; index < count; ++index)
        if (std::bit_cast<std::uint32_t>(output[index]) != std::bit_cast<std::uint32_t>(adil::approximateDecibels(input[index])))
            throw std::runtime_error("Vector logarithm must preserve scalar arithmetic");
    for (auto& value : input) value = static_cast<float>(static_cast<int>(random() % 1600001U) - 800000) / 1000.0f;
    output = input;
    adil::approximateAmplitudeBlock(output.data(), output.data(), count);
    for (std::size_t index = 0; index < count; ++index)
        if (std::bit_cast<std::uint32_t>(output[index]) != std::bit_cast<std::uint32_t>(adil::approximateAmplitude(input[index])))
            throw std::runtime_error("In-place vector exponential must preserve scalar arithmetic");
    std::cout << "PASS two million vector conversion bit comparisons, aliasing and partial vectors\n";
}
