// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "EnvelopeMath.h"
#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
#include <emmintrin.h>

namespace adic::envelope_math {
// Same operations and rounding order as the scalar envelope. Input must be
// positive and normal, and the exponent argument within [-88.37625, 88.37625].
inline __m128 packedLogAmplitude(__m128 positive) noexcept {
    const __m128 one = _mm_set1_ps(1.f);
    const __m128 half = _mm_set1_ps(.5f);
    const __m128i bits = _mm_castps_si128(positive);
    __m128 exponent = _mm_cvtepi32_ps(_mm_sub_epi32(_mm_srli_epi32(bits, 23), _mm_set1_epi32(126)));
    const __m128 mantissa = _mm_castsi128_ps(_mm_or_si128(_mm_and_si128(bits, _mm_set1_epi32(0x007fffff)),
                                                         _mm_set1_epi32(0x3f000000)));
    const __m128 low = _mm_cmplt_ps(mantissa, _mm_set1_ps(.7071067690849304f));
    exponent = _mm_sub_ps(exponent, _mm_and_ps(low, one));
    const __m128 r = _mm_add_ps(_mm_sub_ps(mantissa, one), _mm_and_ps(low, mantissa));
    __m128 log = envelope_math::logPolynomial(_mm_set1_ps(.07037683576345444f), [r](__m128 a, float c) {
        return _mm_add_ps(_mm_mul_ps(a, r), _mm_set1_ps(c));
    });
    log = _mm_mul_ps(_mm_mul_ps(_mm_mul_ps(log, r), r), r);
    log = _mm_add_ps(log, _mm_mul_ps(exponent, _mm_set1_ps(-.00021219444170128554f)));
    log = _mm_sub_ps(log, _mm_mul_ps(_mm_mul_ps(r, r), half));
    return _mm_add_ps(_mm_add_ps(log, r), _mm_mul_ps(exponent, _mm_set1_ps(.693359375f)));
}

inline __m128 packedAmplitudeFromLog(__m128 x) noexcept {
    const __m128 one = _mm_set1_ps(1.f);
    const __m128 half = _mm_set1_ps(.5f);
    const __m128 scaled = _mm_add_ps(_mm_mul_ps(x, _mm_set1_ps(1.4426950216293335f)), half);
    const __m128i truncated = _mm_cvttps_epi32(scaled);
    const __m128i n = _mm_add_epi32(truncated, _mm_castps_si128(_mm_cmpgt_ps(_mm_cvtepi32_ps(truncated), scaled)));
    const __m128 nf = _mm_cvtepi32_ps(n);
    const __m128 residual = _mm_sub_ps(_mm_sub_ps(x, _mm_mul_ps(nf, _mm_set1_ps(.693359375f))),
                                       _mm_mul_ps(nf, _mm_set1_ps(-.00021219444170128554f)));
    __m128 exp = envelope_math::expPolynomial(_mm_set1_ps(.00019875691214110702f), [residual](__m128 a, float c) {
        return _mm_add_ps(_mm_mul_ps(a, residual), _mm_set1_ps(c));
    });
    exp = _mm_add_ps(_mm_mul_ps(exp, _mm_mul_ps(residual, residual)), residual);
    const __m128 power = _mm_castsi128_ps(_mm_slli_epi32(_mm_add_epi32(n, _mm_set1_epi32(127)), 23));
    return _mm_mul_ps(_mm_add_ps(exp, one), power);
}
} // namespace adic::envelope_math
#endif
