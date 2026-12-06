// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "EnvelopeMath.h"
#include <algorithm>
#include <cmath>
#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
#include <emmintrin.h>
#endif

namespace adic {
class AutoThreshold {
public:
    void prepare(double rate) noexcept {
        release = envelope_math::plainCoefficient(10.f, static_cast<float>(rate));
        // At the highest oversampled rates a float rounds a ten-second pole to unity.
        if (release == 0.f) release = static_cast<float>(-std::expm1(-std::log(10.) / (10. * rate)));
        reset();
    }
    void reset() noexcept { peak = 0.; }
    void normalise(float& left, float& right) noexcept {
        const float gain = 1.f / detectorPeak(left, right);
        left *= gain;
        right *= gain;
    }
    void normaliseValve(float* left, float* right, int frames) noexcept {
        int i = 0;
#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
        const int vectorEnd = frames - frames % 16;
        for (; i < vectorEnd; i += 4) {
            alignas(16) float values[4];
            for (int lane = 0; lane < 4; ++lane)
                values[lane] = detectorPeak(left[i + lane], right[i + lane]);
            const auto input = _mm_load_ps(values);
            const auto estimate = _mm_rcp_ps(input);
            const auto gain = _mm_sub_ps(_mm_add_ps(estimate, estimate),
                                         _mm_mul_ps(_mm_mul_ps(estimate, estimate), input));
            _mm_storeu_ps(left + i, _mm_mul_ps(_mm_loadu_ps(left + i), gain));
            _mm_storeu_ps(right + i, _mm_mul_ps(_mm_loadu_ps(right + i), gain));
        }
#endif
        for (; i < frames; ++i) normalise(left[i], right[i]);
    }
private:
    float detectorPeak(float left, float right) noexcept {
        const double magnitude = std::max(std::abs(left), std::abs(right));
        if (magnitude >= peak) peak = magnitude;
        else peak += release * (magnitude - peak);
        return std::max(.01f, static_cast<float>(peak));
    }
    double peak = 0.;
    float release = 0.f;
};
} // namespace adic
