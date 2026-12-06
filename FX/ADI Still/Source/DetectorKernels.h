#pragma once

#include <cmath>
#include <complex>
#include <limits>

#if defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2) || defined(__SSE2__)
#include <emmintrin.h>
#define STILL_DETECTOR_HAS_SSE2 1
#else
#define STILL_DETECTOR_HAS_SSE2 0
#endif

namespace still
{
class DetectorKernels
{
public:
    static constexpr bool hasSse2 = STILL_DETECTOR_HAS_SSE2 != 0;

    static void averageNeighborsScalar(float* values, int count, int passes) noexcept
    {
        if (values == nullptr || count < 2 || passes <= 0) return;
        for (int pass = 0; pass < passes; ++pass)
        {
            for (int bin = 0; bin < count - 1; ++bin)
                values[bin] = 0.5f * (values[bin] + values[bin + 1]);
            for (int bin = count - 1; bin > 0; --bin)
                values[bin] = 0.5f * (values[bin - 1] + values[bin]);
        }
    }

    static void averageNeighbors(float* values, int count, int passes) noexcept
    {
#if STILL_DETECTOR_HAS_SSE2
        if (values == nullptr || count < 2 || passes <= 0) return;
        const auto half = _mm_set1_ps(0.5f);
        for (int pass = 0; pass < passes; ++pass)
        {
            int bin = 0;
            for (; bin <= count - 5; bin += 4)
            {
                const auto current = _mm_loadu_ps(values + bin);
                const auto next = _mm_loadu_ps(values + bin + 1);
                _mm_storeu_ps(values + bin, _mm_mul_ps(half, _mm_add_ps(current, next)));
            }
            for (; bin < count - 1; ++bin)
                values[bin] = 0.5f * (values[bin] + values[bin + 1]);
            bin = count - 1;
            for (; bin >= 4; bin -= 4)
            {
                const auto previous = _mm_loadu_ps(values + bin - 4);
                const auto current = _mm_loadu_ps(values + bin - 3);
                _mm_storeu_ps(values + bin - 3, _mm_mul_ps(half, _mm_add_ps(previous, current)));
            }
            for (; bin > 0; --bin)
                values[bin] = 0.5f * (values[bin - 1] + values[bin]);
        }
#else
        averageNeighborsScalar(values, count, passes);
#endif
    }

    static float magnitudeFromPower(std::complex<float> value) noexcept
    {
        const auto power = std::norm(value);
        if (power >= std::numeric_limits<float>::min() && power <= std::numeric_limits<float>::max())
            return std::sqrt(power);
        return std::abs(value);
    }

    static void magnitudes(const std::complex<float>* input, float* output, int count) noexcept
    {
        if (input == nullptr || output == nullptr || count <= 0) return;
        int index = 0;
#if STILL_DETECTOR_HAS_SSE2
        const auto minimum = _mm_set1_ps(std::numeric_limits<float>::min());
        const auto maximum = _mm_set1_ps(std::numeric_limits<float>::max());
        for (; index <= count - 4; index += 4)
        {
            const auto first = _mm_loadu_ps(reinterpret_cast<const float*>(input + index));
            const auto second = _mm_loadu_ps(reinterpret_cast<const float*>(input + index + 2));
            const auto real = _mm_shuffle_ps(first, second, _MM_SHUFFLE(2, 0, 2, 0));
            const auto imaginary = _mm_shuffle_ps(first, second, _MM_SHUFFLE(3, 1, 3, 1));
            const auto power = _mm_add_ps(_mm_mul_ps(real, real), _mm_mul_ps(imaginary, imaginary));
            const auto eligible = _mm_and_ps(_mm_cmpge_ps(power, minimum), _mm_cmple_ps(power, maximum));
            if (_mm_movemask_ps(eligible) == 15)
                _mm_storeu_ps(output + index, _mm_sqrt_ps(power));
            else
                for (int lane = 0; lane < 4; ++lane)
                    output[index + lane] = magnitudeFromPower(input[index + lane]);
        }
#endif
        for (; index < count; ++index)
            output[index] = magnitudeFromPower(input[index]);
    }
};
}

#undef STILL_DETECTOR_HAS_SSE2
