#pragma once

#include <array>
#include <complex>

struct PFFFT_Setup;

namespace still
{
class RealFftPlan
{
public:
    static constexpr int minimumOrder = 12;
    static constexpr int maximumOrder = 18;
    static constexpr int minimumSize = 1 << minimumOrder;
    static constexpr int maximumSize = 1 << maximumOrder;
    static constexpr int requiredAlignment = 16;

    static const RealFftPlan& shared();

    RealFftPlan(const RealFftPlan&) = delete;
    RealFftPlan& operator=(const RealFftPlan&) = delete;

    bool perform(std::complex<float>* buffer, int size, bool inverse,
                 float* alignedWorkspace, float* alignedScratch,
                 bool mirrorOutput = true) const noexcept;
    bool forwardReal(const float* input, std::complex<float>* output, int size,
                     float* alignedWorkspace, float* alignedScratch) const noexcept;
    bool inverseReal(const std::complex<float>* input, float* output, int size,
                     float* alignedWorkspace, float* alignedScratch) const noexcept;

private:
    RealFftPlan();
    ~RealFftPlan();

    std::array<PFFFT_Setup*, maximumOrder - minimumOrder + 1> setups {};
};
}
