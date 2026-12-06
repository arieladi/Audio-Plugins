#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>

class SpectrumTap final
{
public:
    void push(const float* inputLeft, const float* inputRight,
              const double* outputLeft, const double* outputRight, int samples) noexcept
    {
        const auto write = writePosition.load(std::memory_order_relaxed);
        const auto read = readPosition.load(std::memory_order_acquire);
        const auto count = std::min(static_cast<uint32_t>(samples), capacity - (write - read));
        for (uint32_t index = 0; index < count; ++index)
        {
            const auto destination = (write + index) & mask;
            beforeLeft[destination] = inputLeft[index];
            beforeRight[destination] = inputRight[index];
            afterLeft[destination] = static_cast<float>(outputLeft[index]);
            afterRight[destination] = static_cast<float>(outputRight[index]);
        }
        writePosition.store(write + count, std::memory_order_release);
    }

    int pop(float* input, float* output, int maximum) noexcept
    {
        if (input == nullptr || output == nullptr || maximum <= 0)
            return 0;
        const auto read = readPosition.load(std::memory_order_relaxed);
        const auto write = writePosition.load(std::memory_order_acquire);
        const auto count = std::min(static_cast<uint32_t>(maximum), write - read);
        for (uint32_t index = 0; index < count; ++index)
        {
            const auto source = (read + index) & mask;
            input[index] = 0.5f * (beforeLeft[source] + beforeRight[source]);
            output[index] = 0.5f * (afterLeft[source] + afterRight[source]);
        }
        readPosition.store(read + count, std::memory_order_release);
        return static_cast<int>(count);
    }

    int popStereo(float* inputLeft, float* inputRight, float* outputLeft, float* outputRight,
                  int maximum) noexcept
    {
        if (inputLeft == nullptr || inputRight == nullptr || outputLeft == nullptr
            || outputRight == nullptr || maximum <= 0)
            return 0;
        const auto read = readPosition.load(std::memory_order_relaxed);
        const auto write = writePosition.load(std::memory_order_acquire);
        const auto count = std::min(static_cast<uint32_t>(maximum), write - read);
        for (uint32_t index = 0; index < count; ++index)
        {
            const auto source = (read + index) & mask;
            inputLeft[index] = beforeLeft[source];
            inputRight[index] = beforeRight[source];
            outputLeft[index] = afterLeft[source];
            outputRight[index] = afterRight[source];
        }
        readPosition.store(read + count, std::memory_order_release);
        return static_cast<int>(count);
    }

private:
    static constexpr uint32_t capacity = 32768;
    static constexpr uint32_t mask = capacity - 1;
    std::array<float, capacity> beforeLeft {};
    std::array<float, capacity> beforeRight {};
    std::array<float, capacity> afterLeft {};
    std::array<float, capacity> afterRight {};
    std::atomic<uint32_t> writePosition { 0 };
    std::atomic<uint32_t> readPosition { 0 };
};
