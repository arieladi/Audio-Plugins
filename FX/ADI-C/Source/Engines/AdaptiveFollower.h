// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "EnvelopeMath.h"
#include <cmath>
#include <limits>

namespace adic {
inline float advanceAdaptiveFollower(double& level, float target, float sampleRate, float attackSeconds,
                                     float releaseSeconds, float attackShape, float releaseShape,
                                     float releaseCurve, float curveValue = -1.f) noexcept {
    const double error = static_cast<double>(target) - level;
    constexpr float epsilon = std::numeric_limits<float>::epsilon();
    const bool falling = error <= -epsilon;
    float seconds = falling ? static_cast<float>(static_cast<double>(releaseSeconds) / (std::sqrt(level) + 1.))
                            : attackSeconds;
    const float shape = falling ? releaseShape : attackShape;
    if (shape != 1.f) {
        const float change = static_cast<float>(static_cast<double>(seconds) * error * (falling ? -.1 : .1));
        seconds = (seconds - change) * shape + change;
    }
    if (falling && releaseCurve != 0.f && error > -10.)
        seconds += (curveValue < 0.f ? static_cast<float>(std::exp(error)) : curveValue) * releaseCurve;
    const float frames = seconds * sampleRate;
    const double step = frames > epsilon
            ? 1. - static_cast<double>(envelope_math::amplitudeFromLog(-2.3025851249694824f / frames)) : 1.;
    level += error * step;
    return static_cast<float>(level);
}
}
