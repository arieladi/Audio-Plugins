// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "MatchedSection.hpp"

#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
#define ADI_FILTERS_HAS_PACKED_DFI 1
#include <emmintrin.h>

namespace adi::mix::filters::detail {
// Two independent double Direct Form I recurrences with a float boundary at
// each output. The same arithmetic serves the block and sample entry points.
struct PackedDfi {
    __m128d b0 = _mm_set1_pd(1.), b1{}, b2{}, a1{}, a2{};
    __m128d x1{}, x2{}, y1{}, y2{};

    void configure(const Coefficients &left, const Coefficients &right) noexcept {
        b0 = _mm_set_pd(right.b0, left.b0);
        b1 = _mm_set_pd(right.b1, left.b1);
        b2 = _mm_set_pd(right.b2, left.b2);
        a1 = _mm_set_pd(right.a1, left.a1);
        a2 = _mm_set_pd(right.a2, left.a2);
    }

    std::array<float, 2> process(float left, float right) noexcept {
        const auto x = _mm_set_pd(right, left);
        const auto feed = _mm_add_pd(_mm_add_pd(_mm_mul_pd(x, b0), _mm_mul_pd(x1, b1)), _mm_mul_pd(x2, b2));
        const auto y = _mm_sub_pd(_mm_sub_pd(feed, _mm_mul_pd(y1, a1)), _mm_mul_pd(y2, a2));
        x2 = x1;
        x1 = x;
        y2 = y1;
        y1 = y;
        const auto rounded = _mm_cvtpd_ps(y);
        return {_mm_cvtss_f32(rounded), _mm_cvtss_f32(_mm_shuffle_ps(rounded, rounded, _MM_SHUFFLE(1, 1, 1, 1)))};
    }
};
}
#else
#define ADI_FILTERS_HAS_PACKED_DFI 0
#endif
