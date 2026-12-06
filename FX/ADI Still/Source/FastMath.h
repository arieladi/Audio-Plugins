#pragma once

#include <complex>

namespace still::fastMath
{
void complexExp(std::complex<float>* values, int count) noexcept;
void log1p(float* values, int count) noexcept;
void expm1(float* values, int count) noexcept;
void positivePow(float* values, const float* exponents, int count) noexcept;
void phaseLogMask(const float* input, std::complex<float>* output, int count,
                  float effectiveMix, float responseTrim) noexcept;
}
