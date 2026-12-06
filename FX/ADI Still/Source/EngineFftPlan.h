#pragma once

#include "RealFftPlan.h"
#include <memory>

namespace still
{
class EngineFftPlan
{
public:
    explicit EngineFftPlan(bool forcePffft = false, int largestSize = RealFftPlan::maximumSize);
    ~EngineFftPlan();
    EngineFftPlan(const EngineFftPlan&) = delete;
    EngineFftPlan& operator=(const EngineFftPlan&) = delete;

    bool forwardReal(const float* input, std::complex<float>* output, int size,
                     float* alignedWorkspace, float* alignedScratch) const noexcept;
    // The caller supplies a full writable input buffer with the first populated
    // samples initialized. The remainder represents zero.
    bool forwardPadded(float* input, int populated, std::complex<float>* output, int size,
                       float* alignedWorkspace, float* alignedScratch) const noexcept;
    bool inverseReal(const std::complex<float>* input, float* output, int size,
                     float* alignedWorkspace, float* alignedScratch) const noexcept;
    // The full output buffer is writable. Only its first count samples are used.
    bool inversePrefix(const std::complex<float>* input, float* output, int size, int count,
                       float* alignedWorkspace, float* alignedScratch) const noexcept;
    bool usesMufftForSize(int size) const noexcept;

private:
    bool forwardPrepared(const float* input, std::complex<float>* output, int size, bool padded) const noexcept;
    struct Storage;
    const RealFftPlan& fallback;
    std::unique_ptr<Storage> storage;
};
}
