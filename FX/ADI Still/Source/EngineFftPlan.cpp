#include "EngineFftPlan.h"
#include "fft.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <new>

extern "C" unsigned mufft_get_cpu_flags(void);

namespace still
{
namespace
{
constexpr int firstMufftSize = 16384;
constexpr int mufftSizeCount = 5;
constexpr std::uintptr_t mufftAlignment = 32;
constexpr unsigned mufftAvxCapability = 1u;
static_assert((firstMufftSize << (mufftSizeCount - 1)) == RealFftPlan::maximumSize);

bool rangesOverlap(const void* first, std::size_t firstBytes,
                   const void* second, std::size_t secondBytes) noexcept
{
    const auto firstAddress = reinterpret_cast<std::uintptr_t>(first);
    const auto secondAddress = reinterpret_cast<std::uintptr_t>(second);
    return firstAddress <= secondAddress ? secondAddress - firstAddress < firstBytes
                                         : firstAddress - secondAddress < secondBytes;
}

bool validWorkspace(int size, const float* workspace, const float* scratch) noexcept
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

std::size_t planIndex(int size) noexcept
{
    auto index = std::size_t { 0 };
    for (int remaining = size / firstMufftSize; remaining > 1; remaining >>= 1) ++index;
    return index;
}

bool validForwardBuffers(const float* input, const std::complex<float>* output, int size,
                         const float* workspace, const float* scratch) noexcept
{
    if (input == nullptr || output == nullptr || !validWorkspace(size, workspace, scratch))
        return false;
    const auto realBytes = static_cast<std::size_t>(size) * sizeof(float);
    const auto spectrumBytes = static_cast<std::size_t>(size + 2) * sizeof(float);
    return !rangesOverlap(input, realBytes, scratch, realBytes)
        && !rangesOverlap(output, spectrumBytes, scratch, realBytes)
        && !rangesOverlap(output, spectrumBytes, workspace, realBytes)
        && (input == workspace || !rangesOverlap(input, realBytes, workspace, realBytes));
}
}

struct EngineFftPlan::Storage
{
    std::array<mufft_plan_1d*, mufftSizeCount> forward {};
    std::array<mufft_plan_1d*, mufftSizeCount> inverse {};
    float* staging = nullptr;
    int largestPlan = 0;

    ~Storage()
    {
        for (auto* plan : forward) mufft_free_plan_1d(plan);
        for (auto* plan : inverse) mufft_free_plan_1d(plan);
        mufft_free(staging);
    }
};

EngineFftPlan::EngineFftPlan(bool forcePffft, int largestSize) : fallback(RealFftPlan::shared())
{
    if (forcePffft || largestSize < firstMufftSize || (mufft_get_cpu_flags() & mufftAvxCapability) == 0)
        return;
    if (largestSize > RealFftPlan::maximumSize)
        largestSize = RealFftPlan::maximumSize;
    storage = std::make_unique<Storage>();
    storage->staging = static_cast<float*>(mufft_alloc(static_cast<std::size_t>(largestSize + 2) * sizeof(float)));
    if (storage->staging == nullptr) throw std::bad_alloc();
    storage->largestPlan = largestSize;
    for (int size = firstMufftSize; size <= largestSize; size *= 2)
    {
        const auto index = planIndex(size);
        storage->forward[index] = mufft_create_plan_1d_r2c(static_cast<unsigned>(size), MUFFT_FLAG_CPU_ANY);
        storage->inverse[index] = mufft_create_plan_1d_c2r(static_cast<unsigned>(size), MUFFT_FLAG_CPU_ANY);
        if (storage->forward[index] == nullptr || storage->inverse[index] == nullptr
            || !mufft_prepare_r2c_padded(storage->forward[index], MUFFT_FLAG_CPU_ANY)) throw std::bad_alloc();
    }
}

EngineFftPlan::~EngineFftPlan() = default;

bool EngineFftPlan::usesMufftForSize(int size) const noexcept
{
    return storage != nullptr && size >= firstMufftSize && size <= storage->largestPlan
        && (size & (size - 1)) == 0;
}

bool EngineFftPlan::forwardReal(const float* input, std::complex<float>* output, int size,
                               float* alignedWorkspace, float* alignedScratch) const noexcept
{
    if (!usesMufftForSize(size) || reinterpret_cast<std::uintptr_t>(output) % mufftAlignment != 0)
        return fallback.forwardReal(input, output, size, alignedWorkspace, alignedScratch);
    if (!validForwardBuffers(input, output, size, alignedWorkspace, alignedScratch)) return false;
    return forwardPrepared(input, output, size, false);
}

bool EngineFftPlan::forwardPadded(float* input, int populated, std::complex<float>* output, int size,
                                 float* alignedWorkspace, float* alignedScratch) const noexcept
{
    if (populated < 0 || populated > size / 2
        || !validForwardBuffers(input, output, size, alignedWorkspace, alignedScratch)) return false;
    const bool accelerated = usesMufftForSize(size) && reinterpret_cast<std::uintptr_t>(output) % mufftAlignment == 0;
    std::fill(input + populated, input + (accelerated ? size / 2 : size), 0.0f);
    if (accelerated) return forwardPrepared(input, output, size, true);
    return fallback.forwardReal(input, output, size, alignedWorkspace, alignedScratch);
}

bool EngineFftPlan::forwardPrepared(const float* input, std::complex<float>* output, int size, bool padded) const noexcept
{
    const auto realBytes = static_cast<std::size_t>(size) * sizeof(float);
    const auto spectrumBytes = static_cast<std::size_t>(size + 2) * sizeof(float);
    if (reinterpret_cast<std::uintptr_t>(input) % mufftAlignment != 0
        || rangesOverlap(input, realBytes, output, spectrumBytes))
    {
        std::memcpy(storage->staging, input, padded ? realBytes / 2 : realBytes);
        input = storage->staging;
    }
    auto* plan = storage->forward[planIndex(size)];
    if (padded) mufft_execute_r2c_padded(plan, output, input);
    else mufft_execute_plan_1d(plan, output, input);
    output[0].imag(0.0f);
    output[size / 2].imag(0.0f);
    return true;
}

bool EngineFftPlan::inverseReal(const std::complex<float>* input, float* output, int size,
                               float* alignedWorkspace, float* alignedScratch) const noexcept
{
    return inversePrefix(input, output, size, size, alignedWorkspace, alignedScratch);
}

bool EngineFftPlan::inversePrefix(const std::complex<float>* input, float* output, int size, int count,
                                  float* alignedWorkspace, float* alignedScratch) const noexcept
{
    if (count < 0 || count > size) return false;
    if (!usesMufftForSize(size) || reinterpret_cast<std::uintptr_t>(output) % mufftAlignment != 0)
        return fallback.inverseReal(input, output, size, alignedWorkspace, alignedScratch);
    if (input == nullptr || output == nullptr || !validWorkspace(size, alignedWorkspace, alignedScratch)) return false;
    const auto realBytes = static_cast<std::size_t>(size) * sizeof(float);
    const auto spectrumBytes = static_cast<std::size_t>(size + 2) * sizeof(float);
    if (rangesOverlap(input, spectrumBytes, alignedScratch, realBytes)
        || rangesOverlap(output, realBytes, alignedScratch, realBytes)
        || rangesOverlap(input, spectrumBytes, alignedWorkspace, realBytes)
        || (output != alignedWorkspace && rangesOverlap(output, realBytes, alignedWorkspace, realBytes)))
        return false;
    const auto dcImaginary = input[0].imag();
    const auto nyquistImaginary = input[size / 2].imag();
    std::uint32_t dcBits = 0;
    std::uint32_t nyquistBits = 0;
    std::memcpy(&dcBits, &dcImaginary, sizeof(dcBits));
    std::memcpy(&nyquistBits, &nyquistImaginary, sizeof(nyquistBits));
    const void* transformInput = input;
    if (reinterpret_cast<std::uintptr_t>(input) % mufftAlignment != 0
        || rangesOverlap(input, spectrumBytes, output, realBytes) || dcBits != 0 || nyquistBits != 0)
    {
        std::memcpy(storage->staging, input, spectrumBytes);
        storage->staging[1] = 0.0f;
        storage->staging[size + 1] = 0.0f;
        transformInput = storage->staging;
    }
    mufft_execute_plan_1d(storage->inverse[planIndex(size)], output, transformInput);
    const auto scale = 1.0f / static_cast<float>(size);
    for (int index = 0; index < count; ++index) output[index] *= scale;
    return true;
}
}
