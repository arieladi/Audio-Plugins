#pragma once

#include <algorithm>
#include <complex>

#if defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2) || defined(__SSE2__)
#include <emmintrin.h>
#define STILL_SPECTRAL_HAS_SSE2 1
#else
#define STILL_SPECTRAL_HAS_SSE2 0
#endif

namespace still
{
class SpectralKernels
{
public:
    static void encodeMidSide(std::complex<float>* left, std::complex<float>* right, int count) noexcept
    {
        if (left == nullptr || right == nullptr || left == right || count <= 0) return;
        int index = 0;
#if STILL_SPECTRAL_HAS_SSE2
        for (; index <= count - 2; index += 2)
        {
            const auto first = _mm_loadu_ps(reinterpret_cast<const float*>(left + index));
            const auto second = _mm_loadu_ps(reinterpret_cast<const float*>(right + index));
            _mm_storeu_ps(reinterpret_cast<float*>(left + index), _mm_add_ps(first, second));
            _mm_storeu_ps(reinterpret_cast<float*>(right + index), _mm_sub_ps(first, second));
        }
#endif
        for (; index < count; ++index)
        {
            const auto first = left[index];
            const auto second = right[index];
            left[index] = first + second;
            right[index] = first - second;
        }
    }

    static void decodeMidSide(std::complex<float>* middle, std::complex<float>* side, int count) noexcept
    {
        if (middle == nullptr || side == nullptr || middle == side || count <= 0) return;
        int index = 0;
#if STILL_SPECTRAL_HAS_SSE2
        const auto half = _mm_set1_ps(0.5f);
        for (; index <= count - 2; index += 2)
        {
            const auto first = _mm_loadu_ps(reinterpret_cast<const float*>(middle + index));
            const auto second = _mm_loadu_ps(reinterpret_cast<const float*>(side + index));
            _mm_storeu_ps(reinterpret_cast<float*>(middle + index), _mm_mul_ps(_mm_add_ps(first, second), half));
            _mm_storeu_ps(reinterpret_cast<float*>(side + index), _mm_mul_ps(_mm_sub_ps(first, second), half));
        }
#endif
        for (; index < count; ++index)
        {
            const auto first = middle[index];
            const auto second = side[index];
            middle[index] = (first + second) * 0.5f;
            side[index] = (first - second) * 0.5f;
        }
    }

    static float powersAndMinimum(const std::complex<float>* input, float* output, int count) noexcept
    {
        if (input == nullptr || output == nullptr || count <= 0) return 1.0f;
        int index = 0;
        auto minimum = 1.0f;
#if STILL_SPECTRAL_HAS_SSE2
        auto minima = _mm_set1_ps(1.0f);
        for (; index <= count - 4; index += 4)
        {
            const auto first = _mm_loadu_ps(reinterpret_cast<const float*>(input + index));
            const auto second = _mm_loadu_ps(reinterpret_cast<const float*>(input + index + 2));
            const auto real = _mm_shuffle_ps(first, second, _MM_SHUFFLE(2, 0, 2, 0));
            const auto imaginary = _mm_shuffle_ps(first, second, _MM_SHUFFLE(3, 1, 3, 1));
            const auto powers = _mm_add_ps(_mm_mul_ps(real, real), _mm_mul_ps(imaginary, imaginary));
            _mm_storeu_ps(output + index, powers);
            minima = _mm_min_ps(powers, minima);
        }
        alignas(16) float lanes[4];
        _mm_store_ps(lanes, minima);
        for (const auto value : lanes) minimum = std::min(minimum, value);
#endif
        for (; index < count; ++index)
        {
            const auto power = std::norm(input[index]);
            output[index] = power;
            minimum = std::min(minimum, power);
        }
        return minimum;
    }

    static void overlapAdd(float* ring, const float* input, int capacity, int position, int count) noexcept
    {
        if (ring == nullptr || input == nullptr || capacity <= 0 || position < 0
            || position >= capacity || count <= 0 || count > capacity) return;
        const auto firstCount = std::min(count, capacity - position);
        for (int index = 0; index < firstCount; ++index)
            ring[position + index] += input[index];
        for (int index = firstCount; index < count; ++index)
            ring[index - firstCount] += input[index];
    }
};
}

#undef STILL_SPECTRAL_HAS_SSE2
