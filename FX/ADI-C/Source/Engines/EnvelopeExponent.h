// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>

#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
#include <emmintrin.h>
#endif

namespace adic {
// Construct on prepare, then keep a pointer in each processing lane.
// The table stores one octave. The exponent and a first-order local
// correction extend it over the full envelope time-constant range.
class EnvelopeExponent {
public:
    static const EnvelopeExponent &prepare() {
        static const EnvelopeExponent value;
        return value;
    }
    float evaluate(float x) const noexcept {
        x = std::clamp(x, -88.f, 88.f);
        const auto step = static_cast<int>(x * 2954.639404296875f);
        const auto index = static_cast<unsigned>(step) & 2047U;
        const auto exponent = static_cast<std::uint64_t>((step >> 11) + 1023);
        const double coarse = std::bit_cast<double>((exponent << 52U) | fraction[index]);
        return static_cast<float>((static_cast<double>(x) - static_cast<double>(step) * stepSize + 1.) * coarse);
    }
#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
    // The two low lanes retain the scalar table and its double-precision correction.
    __m128 evaluatePair(__m128 x) const noexcept {
        x = _mm_min_ps(_mm_set1_ps(88.f), _mm_max_ps(x, _mm_set1_ps(-88.f)));
        const auto steps = _mm_cvttps_epi32(_mm_mul_ps(x, _mm_set1_ps(2954.639404296875f)));
        const auto coarseValue = [&](int step) noexcept {
            const auto exponent = static_cast<std::uint64_t>((step >> 11) + 1023);
            return std::bit_cast<double>((exponent << 52U) | fraction[static_cast<unsigned>(step) & 2047U]);
        };
        const auto coarse = _mm_setr_pd(coarseValue(_mm_cvtsi128_si32(steps)),
                                        coarseValue(_mm_cvtsi128_si32(_mm_srli_si128(steps, 4))));
        const auto base = _mm_mul_pd(_mm_cvtepi32_pd(steps), _mm_set1_pd(stepSize));
        const auto correction = _mm_add_pd(_mm_sub_pd(_mm_cvtps_pd(x), base), _mm_set1_pd(1.));
        return _mm_cvtpd_ps(_mm_mul_pd(correction, coarse));
    }
#endif
private:
    static constexpr double stepSize = .0003384507717577858;
    EnvelopeExponent() {
        for (std::size_t i = 0; i < fraction.size(); ++i)
            fraction[i] = std::bit_cast<std::uint64_t>(std::exp(static_cast<double>(i) * stepSize)) & 0x000fffffffffffffULL;
    }
    std::array<std::uint64_t, 2048> fraction{};
};
}
