#pragma once

#include <array>
#include <complex>
#include <cstddef>

namespace adil::multirate_detail
{
struct alignas(16) DoubleCoefficient
{
    double lanes[2];
};

using FirKernel = int (*)(const float*, float*, int, const DoubleCoefficient*, std::size_t) noexcept;

struct Kernels
{
    FirKernel up = nullptr;
    FirKernel down = nullptr;
};

using PackedSpectrum128 = std::array<std::complex<float>, 128>;
void accumulateLongSpectrumAvx(const PackedSpectrum128* history, std::size_t capacity, std::size_t newest,
                               const PackedSpectrum128* kernels, const unsigned char* endpointsOnly,
                               std::size_t count, PackedSpectrum128& output) noexcept;
bool avxAvailable() noexcept;
void shortFirAvx(const float* recent, float* output, std::size_t frames,
                 const float* coefficients, std::size_t taps) noexcept;
Kernels selectKernels(bool enabled = true) noexcept;
}
