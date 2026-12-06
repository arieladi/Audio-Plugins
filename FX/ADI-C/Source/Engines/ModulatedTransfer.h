// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "PackedEnvelopeMath.h"
#include <array>

namespace adic::modulated_transfer {
inline float scalar(float sample, float threshold, float knee, float slope, float range) noexcept {
    const float amplitude = std::max(std::abs(sample), 1.e-10f);
    const float db = std::max(-180.f, envelope_math::logAmplitude(amplitude) * 8.68588924407959f);
    float over = db - threshold;
    const float half = knee * .5f;
    if (knee > 0.f && over >= -half && over <= half) {
        const float position = (over + half) / knee;
        over = (position * position) * half;
    }
    const float reduction = std::clamp(over * slope, 0.f, range);
    return 1.f - envelope_math::amplitudeFromLog(-reduction * .115129254758358f);
}

inline std::array<float, 4> fourTargets(const std::array<float, 4>& input, float threshold,
                                        float knee, float slope, float range) noexcept {
#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
    // The two detector filters are independent but use the same transfer.
    // Finish both targets before advancing either envelope's feedback state.
    const __m128 one = _mm_set1_ps(1.f);
    const __m128 samples = _mm_loadu_ps(input.data());
    const __m128 magnitude = _mm_andnot_ps(_mm_set1_ps(-0.f), samples);
    const __m128 log = envelope_math::packedLogAmplitude(_mm_max_ps(magnitude, _mm_set1_ps(1.e-10f)));
    const __m128 db = _mm_max_ps(_mm_set1_ps(-180.f), _mm_mul_ps(log, _mm_set1_ps(8.68588924407959f)));
    __m128 over = _mm_sub_ps(db, _mm_set1_ps(threshold));
    if (knee > 0.f) {
        const __m128 halfKnee = _mm_set1_ps(knee * .5f);
        const __m128 inside = _mm_and_ps(_mm_cmpge_ps(over, _mm_set1_ps(-knee * .5f)),
                                         _mm_cmple_ps(over, halfKnee));
        if (_mm_movemask_ps(inside) != 0) {
            const __m128 position = _mm_div_ps(_mm_add_ps(over, halfKnee), _mm_set1_ps(knee));
            const __m128 curve = _mm_mul_ps(_mm_mul_ps(position, position), halfKnee);
            over = _mm_or_ps(_mm_and_ps(inside, curve), _mm_andnot_ps(inside, over));
        }
    }
    const __m128 reduction = _mm_min_ps(_mm_max_ps(_mm_mul_ps(over, _mm_set1_ps(slope)), _mm_setzero_ps()),
                                        _mm_set1_ps(range));
    if (_mm_movemask_ps(_mm_cmpgt_ps(reduction, _mm_setzero_ps())) == 0)
        return {};

    // Reduction is bounded to [0, 60] dB by the controls, keeping the
    // argument inside the normal exponent range.
    const __m128 x = _mm_mul_ps(reduction, _mm_set1_ps(-.115129254758358f));
    const __m128 attenuation = _mm_sub_ps(one, envelope_math::packedAmplitudeFromLog(x));
    std::array<float, 4> result;
    _mm_storeu_ps(result.data(), attenuation);
    return result;
#else
    std::array<float, 4> result;
    for (std::size_t i = 0; i < result.size(); ++i)
        result[i] = scalar(input[i], threshold, knee, slope, range);
    return result;
#endif
}

inline std::array<float, 2> targets(float first, float second, float threshold,
                                    float knee, float slope, float range) noexcept {
#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
    const auto result = fourTargets({first, second, first, second}, threshold, knee, slope, range);
    return {result[0], result[1]};
#else
    return {scalar(first, threshold, knee, slope, range), scalar(second, threshold, knee, slope, range)};
#endif
}
}
