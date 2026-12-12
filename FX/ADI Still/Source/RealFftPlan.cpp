#include "RealFftPlan.h"

#include "pffft.h"

#include <cstdint>
#include <cstring>
#include <new>

namespace still
{
namespace
{
bool rangesOverlap(const void* first, std::size_t firstBytes,
                   const void* second, std::size_t secondBytes) noexcept
{
    const auto firstAddress = reinterpret_cast<std::uintptr_t>(first);
    const auto secondAddress = reinterpret_cast<std::uintptr_t>(second);
    return firstAddress <= secondAddress ? secondAddress - firstAddress < firstBytes
                                         : firstAddress - secondAddress < secondBytes;
}

bool validRealWorkspace(int size, const float* workspace, const float* scratch) noexcept
{
    if (workspace == nullptr || scratch == nullptr
        || size < RealFftPlan::minimumSize || size > RealFftPlan::maximumSize
        || (size & (size - 1)) != 0
        || reinterpret_cast<std::uintptr_t>(workspace) % RealFftPlan::requiredAlignment != 0
        || reinterpret_cast<std::uintptr_t>(scratch) % RealFftPlan::requiredAlignment != 0)
        return false;
    const auto bytes = static_cast<std::size_t>(size) * sizeof(float);
    return !rangesOverlap(workspace, bytes, scratch, bytes);
}
}

const RealFftPlan& RealFftPlan::shared()
{
    static const RealFftPlan plan;
    return plan;
}

RealFftPlan::RealFftPlan()
{
    for (int order = minimumOrder; order <= maximumOrder; ++order)
    {
        auto*& setup = setups[static_cast<std::size_t>(order - minimumOrder)];
        setup = pffft_new_setup(1 << order, PFFFT_REAL);
        if (setup == nullptr)
        {
            for (auto* allocated : setups)
                pffft_destroy_setup(allocated);
            throw std::bad_alloc();
        }
    }
}

RealFftPlan::~RealFftPlan()
{
    for (auto* setup : setups)
        pffft_destroy_setup(setup);
}

bool RealFftPlan::perform(std::complex<float>* buffer, int size, bool inverse,
                          float* alignedWorkspace, float* alignedScratch,
                          bool mirrorOutput) const noexcept
{
    if (buffer == nullptr || alignedWorkspace == nullptr || alignedScratch == nullptr
        || alignedWorkspace == alignedScratch || size < minimumSize || size > maximumSize
        || (size & (size - 1)) != 0
        || reinterpret_cast<std::uintptr_t>(alignedWorkspace) % requiredAlignment != 0
        || reinterpret_cast<std::uintptr_t>(alignedScratch) % requiredAlignment != 0)
        return false;

    int setupIndex = 0;
    for (int remaining = size / minimumSize; remaining > 1; remaining >>= 1)
        ++setupIndex;
    auto* setup = setups[static_cast<std::size_t>(setupIndex)];
    const auto halfSize = size / 2;

    if (!inverse)
    {
        for (int index = 0; index < size; ++index)
            alignedWorkspace[index] = buffer[index].real();
        pffft_transform_ordered(setup, alignedWorkspace, alignedWorkspace, alignedScratch, PFFFT_FORWARD);
        buffer[0] = { alignedWorkspace[0], 0.0f };
        buffer[halfSize] = { alignedWorkspace[1], 0.0f };
        std::memcpy(static_cast<void*>(buffer + 1), alignedWorkspace + 2,
                    static_cast<std::size_t>(size - 2) * sizeof(float));
        if (mirrorOutput)
            for (int bin = 1; bin < halfSize; ++bin)
                buffer[size - bin] = std::conj(buffer[bin]);
    }
    else
    {
        alignedWorkspace[0] = buffer[0].real();
        alignedWorkspace[1] = buffer[halfSize].real();
        std::memcpy(alignedWorkspace + 2, buffer + 1, static_cast<std::size_t>(size - 2) * sizeof(float));
        pffft_transform_ordered(setup, alignedWorkspace, alignedWorkspace, alignedScratch, PFFFT_BACKWARD);
        const auto scale = 1.0f / static_cast<float>(size);
        for (int index = 0; index < size; ++index)
            buffer[index] = { alignedWorkspace[index] * scale, 0.0f };
    }
    return true;
}

bool RealFftPlan::forwardReal(const float* input, std::complex<float>* output, int size,
                             float* alignedWorkspace, float* alignedScratch) const noexcept
{
    if (input == nullptr || output == nullptr || !validRealWorkspace(size, alignedWorkspace, alignedScratch))
        return false;
    const auto realBytes = static_cast<std::size_t>(size) * sizeof(float);
    const auto spectrumBytes = static_cast<std::size_t>(size + 2) * sizeof(float);
    if (rangesOverlap(input, realBytes, alignedScratch, realBytes)
        || rangesOverlap(output, spectrumBytes, alignedScratch, realBytes)
        || rangesOverlap(output, spectrumBytes, alignedWorkspace, realBytes)
        || (input != alignedWorkspace && rangesOverlap(input, realBytes, alignedWorkspace, realBytes)))
        return false;

    int setupIndex = 0;
    for (int remaining = size / minimumSize; remaining > 1; remaining >>= 1)
        ++setupIndex;
    const auto alignedInput = reinterpret_cast<std::uintptr_t>(input) % requiredAlignment == 0;
    if (!alignedInput)
        std::memcpy(alignedWorkspace, input, realBytes);
    pffft_transform_ordered(setups[static_cast<std::size_t>(setupIndex)], alignedInput ? input : alignedWorkspace,
                            alignedWorkspace, alignedScratch, PFFFT_FORWARD);
    output[0] = { alignedWorkspace[0], 0.0f };
    output[size / 2] = { alignedWorkspace[1], 0.0f };
    std::memcpy(static_cast<void*>(output + 1), alignedWorkspace + 2,
                static_cast<std::size_t>(size - 2) * sizeof(float));
    return true;
}

bool RealFftPlan::inverseReal(const std::complex<float>* input, float* output, int size,
                             float* alignedWorkspace, float* alignedScratch) const noexcept
{
    if (input == nullptr || output == nullptr || !validRealWorkspace(size, alignedWorkspace, alignedScratch))
        return false;
    const auto realBytes = static_cast<std::size_t>(size) * sizeof(float);
    const auto spectrumBytes = static_cast<std::size_t>(size + 2) * sizeof(float);
    if (rangesOverlap(input, spectrumBytes, alignedScratch, realBytes)
        || rangesOverlap(output, realBytes, alignedScratch, realBytes)
        || rangesOverlap(input, spectrumBytes, alignedWorkspace, realBytes)
        || (output != alignedWorkspace && rangesOverlap(output, realBytes, alignedWorkspace, realBytes)))
        return false;

    int setupIndex = 0;
    for (int remaining = size / minimumSize; remaining > 1; remaining >>= 1)
        ++setupIndex;
    alignedWorkspace[0] = input[0].real();
    alignedWorkspace[1] = input[size / 2].real();
    std::memcpy(alignedWorkspace + 2, input + 1, static_cast<std::size_t>(size - 2) * sizeof(float));
    const auto alignedOutput = reinterpret_cast<std::uintptr_t>(output) % requiredAlignment == 0;
    auto* transformed = alignedOutput ? output : alignedWorkspace;
    pffft_transform_ordered(setups[static_cast<std::size_t>(setupIndex)], alignedWorkspace,
                            transformed, alignedScratch, PFFFT_BACKWARD);
    const auto scale = 1.0f / static_cast<float>(size);
    for (int index = 0; index < size; ++index)
        output[index] = transformed[index] * scale;
    return true;
}
}
