// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "CharacterCurve.h"
#include "PackedEnvelopeMath.h"
#include <limits>

namespace adic::tube_transfer {
inline float knee(float detector, float blend) noexcept {
    const float level = (std::clamp(detector, -1.f, 1.f) + 1.f) * .5f;
    const float shaped = level > .1f ? static_cast<float>(std::exp(static_cast<double>((level - 1.f) * 36.f)
                                                                 * .1151292546497023)) : level * .239883244f;
    return .95f * (1.f - blend) + shaped * blend;
}

inline float powerRoundTrip(float magnitude) noexcept {
    if (magnitude == 0.f) return 0.f;
    return envelope_math::amplitudeFromLog(envelope_math::logAmplitude(
        std::max(magnitude, std::numeric_limits<float>::min())));
}

inline float sample(float input, CharacterCurve::Gain gain, float knee) noexcept {
    const float x = input * gain.drive;
    const float scaled = x < 0.f ? x + x * -.5f : x;
    const float magnitude = powerRoundTrip(std::abs(scaled));
    const float compressed = CharacterCurve::softKnee(magnitude, {1.f, 1.f}, knee);
    const float result = std::copysign(powerRoundTrip(compressed), scaled);
    return (x < 0.f ? result + result : result) * gain.compensation;
}

#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
inline __m128 packedRoundTrip(__m128 magnitude) noexcept {
    const __m128 normal = _mm_max_ps(magnitude, _mm_set1_ps(std::numeric_limits<float>::min()));
    const __m128 log = envelope_math::packedLogAmplitude(normal);
    const __m128 clipped = _mm_min_ps(_mm_max_ps(log, _mm_set1_ps(-88.37625885009766f)), _mm_set1_ps(88.37625885009766f));
    return _mm_andnot_ps(_mm_cmpeq_ps(magnitude, _mm_setzero_ps()), envelope_math::packedAmplitudeFromLog(clipped));
}
#endif

inline void process(float* audio, const float* drive, const float* compensation, const float* detector,
                    const float* blend, int count) noexcept {
    int i = 0;
#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
    const __m128 sign = _mm_set1_ps(-0.f);
    const __m128 one = _mm_set1_ps(1.f);
    for (; i + 3 < count; i += 4) {
        const __m128 x = _mm_mul_ps(_mm_loadu_ps(audio + i), _mm_loadu_ps(drive + i));
        const __m128 negative = _mm_cmplt_ps(x, _mm_setzero_ps());
        const __m128 half = _mm_add_ps(x, _mm_mul_ps(x, _mm_set1_ps(-.5f)));
        const __m128 asymmetric = _mm_or_ps(_mm_and_ps(negative, half), _mm_andnot_ps(negative, x));
        const __m128 magnitude = packedRoundTrip(_mm_andnot_ps(sign, asymmetric));
        // The detector contribution to the threshold is nonnegative. Below
        // the lower bound this transfer is linear for every detector value.
        const __m128 lower = _mm_mul_ps(_mm_set1_ps(.95f), _mm_sub_ps(one, _mm_loadu_ps(blend + i)));
        const int candidates = _mm_movemask_ps(_mm_cmpgt_ps(magnitude, lower));
        __m128 curved = magnitude;
        if (candidates != 0) {
            std::array<float, 4> thresholds;
            _mm_storeu_ps(thresholds.data(), lower);
            for (int j = 0; j < 4; ++j)
                if (candidates & (1 << j)) thresholds[j] = knee(detector[i+j], blend[i+j]);
            const __m128 threshold = _mm_loadu_ps(thresholds.data());
            const __m128 above = _mm_cmpgt_ps(magnitude, threshold);
            const __m128 room = _mm_sub_ps(one, threshold);
            // A knee at unity has zero width and stays at full scale.
            const __m128 width = _mm_or_ps(room, _mm_and_ps(_mm_cmpeq_ps(room, _mm_setzero_ps()), one));
            const __m128 excess = _mm_div_ps(_mm_max_ps(_mm_sub_ps(magnitude, threshold), _mm_setzero_ps()), width);
            const __m128 exp = envelope_math::packedAmplitudeFromLog(_mm_min_ps(_mm_add_ps(excess, excess), _mm_set1_ps(44.f)));
            const __m128 bend = _mm_add_ps(threshold, _mm_mul_ps(_mm_div_ps(_mm_sub_ps(exp, one), _mm_add_ps(exp, one)), room));
            curved = _mm_or_ps(_mm_and_ps(above, bend), _mm_andnot_ps(above, magnitude));
        }
        const __m128 result = _mm_or_ps(packedRoundTrip(curved), _mm_and_ps(sign, asymmetric));
        const __m128 restored = _mm_or_ps(_mm_and_ps(negative, _mm_add_ps(result, result)), _mm_andnot_ps(negative, result));
        _mm_storeu_ps(audio + i, _mm_mul_ps(restored, _mm_loadu_ps(compensation + i)));
    }
#endif
    for (; i < count; ++i) audio[i] = sample(audio[i], {drive[i], compensation[i]}, knee(detector[i], blend[i]));
}
} // namespace adic::tube_transfer
