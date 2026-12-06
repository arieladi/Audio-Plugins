#pragma once

#if defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2) || defined(__SSE2__)
#include <emmintrin.h>
#define STILL_CONTRAST_HAS_SSE2 1
#else
#define STILL_CONTRAST_HAS_SSE2 0
#endif

namespace still
{
class ContrastKernels
{
public:
    static void smoothScalar(float* values, const float* feedback, int count, int passes) noexcept
    {
        if (values == nullptr || feedback == nullptr || count <= 0 || passes <= 0) return;
        for (int pass = 0; pass < passes; ++pass)
        {
            auto state = 0.0;
            const auto smoothBin = [&](int bin)
            {
                state = (1.0 - feedback[bin]) * values[bin] + feedback[bin] * state;
                values[bin] = static_cast<float>(state);
            };
            for (int bin = 0; bin < count; ++bin) smoothBin(bin);
            for (int bin = count - 2; bin > 0; --bin) smoothBin(bin);
        }
    }

    static void smoothPair(float* left, float* right, const float* feedback, int count, int passes) noexcept
    {
        if (left == nullptr || feedback == nullptr || count <= 0 || passes <= 0) return;
        if (right == nullptr || right == left)
        {
            smoothScalar(left, feedback, count, passes);
            return;
        }
#if STILL_CONTRAST_HAS_SSE2
        const auto one = _mm_set1_pd(1.0);
        for (int pass = 0; pass < passes; ++pass)
        {
            auto state = _mm_setzero_pd();
            const auto smoothBin = [&](int bin)
            {
                const auto values = _mm_cvtps_pd(_mm_unpacklo_ps(_mm_load_ss(left + bin), _mm_load_ss(right + bin)));
                const auto coefficient = _mm_set1_pd(static_cast<double>(feedback[bin]));
                state = _mm_add_pd(_mm_mul_pd(_mm_sub_pd(one, coefficient), values), _mm_mul_pd(coefficient, state));
                const auto output = _mm_cvtpd_ps(state);
                _mm_store_ss(left + bin, output);
                _mm_store_ss(right + bin, _mm_shuffle_ps(output, output, _MM_SHUFFLE(1, 1, 1, 1)));
            };
            for (int bin = 0; bin < count; ++bin) smoothBin(bin);
            for (int bin = count - 2; bin > 0; --bin) smoothBin(bin);
        }
#else
        smoothScalar(left, feedback, count, passes);
        smoothScalar(right, feedback, count, passes);
#endif
    }
};
}

#undef STILL_CONTRAST_HAS_SSE2
