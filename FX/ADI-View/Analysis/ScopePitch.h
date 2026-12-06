// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <limits>
#include <span>

namespace adiview {
struct ScopePitch {
    double frequencyHz{};
    double confidence{};
};

// The analysis window covers 120 ms on a bounded, uniform sample clock.
// Differences use the same overlap at every lag. Stop at the first eligible
// minimum so a stronger upper harmonic cannot choose an unrelated octave.
inline ScopePitch findScopePitch(std::span<const float,1536> samples) noexcept {
    constexpr double detectorRate = 12800.;
    constexpr double lowHz = 20., highHz = 1000.;
    constexpr int lastLag = static_cast<int>(detectorRate / lowHz);

    constexpr int overlap = 1536 - lastLag - 2;
    double refPower = 0., refSum = 0.;
    for (const float x : samples) {
        refPower += double(x)*x;
        refSum += x;
    }
    const auto count = static_cast<double>(samples.size());
    if (!(refPower - refSum*refSum/count > count*1.e-10)) return {};
    double cumulative = 0., leftDifference = 0., lastDifference = 0.;
    double leftNormal = 1., lastNormal = 1.;
    for (int lag=1;lag<=lastLag+1;++lag) {
        double difference = 0.;
        for (int i=0;i<overlap;++i) {
            const double delta = double(samples[static_cast<std::size_t>(i)])
                               - samples[static_cast<std::size_t>(i+lag)];
            difference += delta*delta;
        }
        cumulative += difference;
        const auto normal = cumulative>1.e-24 ? difference*lag/cumulative : 1.;
        const auto peakLag = lag-1;
        if (peakLag>=2 && lastNormal<.13 && lastNormal<=leftNormal && lastNormal<=normal) {
            const auto curvature = leftDifference+difference-2.*lastDifference;
            const auto correction = curvature>1.e-18
                ? std::clamp(.5*(leftDifference-difference)/curvature,-.5,.5) : 0.;
            const auto hz = detectorRate/(peakLag+correction);
            if (hz>highHz*1.01) return {};
            if (hz>=lowHz*.99)
                return {std::clamp(hz,lowHz,highHz),1.-lastNormal};
        }
        leftDifference=lastDifference; lastDifference=difference;
        leftNormal=lastNormal; lastNormal=normal;
    }
    return {};
}
}
