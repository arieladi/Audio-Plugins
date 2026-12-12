#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>

namespace zldsp::filter {

// Four affine power coefficients, an endpoint bound, and the three pairs of
// interior interpolation data needed only when that bound is active.
using BellPowerCache = std::array<double, 11>;

inline bool bellNeedsEndpointLimit(const double* cache, double denominatorPower) noexcept {
    return cache[4] > 0.0 && (denominatorPower <= 0.0 || denominatorPower > cache[4]);
}

// Adjust the single remaining interpolation degree of freedom while holding
// all three interior magnitudes fixed. U and V are the polynomials in the
// power ratio (U + gain*V) / (U + V/gain). The adjustment has delta V(1)=1.
inline const double* limitBellEndpoint(const double* cache, double inverseGain,
                                      std::array<double, 4>& adjusted) noexcept {
    constexpr double pi2 = std::numbers::pi * std::numbers::pi;
    const double denominatorPower = cache[3] + cache[2] * inverseGain;
    if (!bellNeedsEndpointLimit(cache, denominatorPower))
        return cache;

    const auto* s = cache + 5;
    const auto* stiffness = cache + 8;
    const double fraction = (s[1] - s[0]) / (s[2] - s[0]);
    std::array<double, 3> base, slope;
    for (std::size_t i = 0; i < base.size(); ++i) {
        base[i] = stiffness[i] * s[i];
        slope[i] = stiffness[i] * (1.0 - s[i]);
    }
    const double v = (base[0] + fraction * (base[2] - base[0]) - base[1])
                   / (slope[1] - slope[0] - fraction * (slope[2] - slope[0]));
    const double left = base[0] + v * slope[0];
    const double right = base[2] + v * slope[2];
    const double b = (right - left) / (s[2] - s[0]);
    const double a = left - b * s[0];
    const double endpoint = a + b;
    const double step = (cache[4] - denominatorPower) / (endpoint + inverseGain);
    if (!std::isfinite(step))
        return cache;
    adjusted = {cache[0] + step * v / (2.0 * pi2), cache[1] + step * a / (2.0 * pi2),
                cache[2] + step, cache[3] + step * endpoint};
    return adjusted.data();
}

// Match the prototype on both shoulders, at the centre, and at the upper
// endpoint. Gain is deliberately absent: one design serves the entire gain
// envelope, including the vectorized coefficient generator.
inline bool designBellPower(double cyclesPerSample, double prototypeQ, double* cache) noexcept {
    cache[4] = 0.0;
    constexpr double pi = std::numbers::pi;
    constexpr double pi2 = pi * pi;
    const double centre = 2.0 * cyclesPerSample; // in units of Nyquist
    if (!(centre > 0.0 && prototypeQ > 0.0))
        return false;
    const double limitedCentre = std::min(centre, 1.0);
    const double edge = std::clamp(5.0 * (centre - 0.8), 0.0, 1.0);
    const double edgeSquared = edge * edge;
    const double width = std::clamp((std::numbers::sqrt2 / 2.0) / prototypeQ
                                    + 0.25 * edgeSquared * edgeSquared, 0.1, 0.8);
    const std::array<double, 4> frequencies {
        limitedCentre * (1.0 - width), std::min(0.9751, limitedCentre * (1.0 - 0.05 * width)),
        std::min(0.98, centre), 1.0
    };
    std::array<double, 4> sinePower {}, detuning {};
    for (std::size_t i = 0; i < frequencies.size(); ++i) {
        const double sine = i == 3 ? 1.0 : std::sin((pi / 2.0) * frequencies[i]);
        sinePower[i] = sine * sine;
        const double analogue = i == 3 ? std::clamp(1.2 * centre, 0.9, 1.0) : frequencies[i];
        const double offset = analogue / centre - centre / analogue;
        detuning[i] = offset * offset;
    }

    // W(s) = (1 + a*s + b*s²) / (c*s + d*s²), s = sin²(w/2).
    // Subtract the centre equation before eliminating the other two unknowns.
    // This avoids a general matrix solver during frequency automation.
    const double sc = sinePower[2];
    const double wc = detuning[2];
    const auto slope = [&](std::size_t i) { return (detuning[i] - wc) / (sinePower[i] - sc); };
    const double baseSlope = slope(3);
    const double slope0 = slope(0) - baseSlope;
    const double slope1 = slope(1) - baseSlope;
    const double offset0 = detuning[0] - detuning[3];
    const double offset1 = detuning[1] - detuning[3];
    const double rhs0 = (1.0 - 1.0 / sinePower[0]) / sc;
    const double rhs1 = (1.0 - 1.0 / sinePower[1]) / sc;
    const double determinant = slope0 * offset1 - slope1 * offset0;
    if (determinant == 0.0)
        return false;
    const double inv = 1.0 / determinant;
    const double centreWeight = (rhs0 * offset1 - rhs1 * offset0) * inv;
    const double d = (slope0 * rhs1 - slope1 * rhs0) * inv;
    const double c = centreWeight - sc * d;
    const double b = 1.0 / sc + baseSlope * centreWeight + detuning[3] * d;
    const double a = (-1.0 / sc - b * sc) + wc * centreWeight;

    // The existing minimum-phase factorizer takes two affine functions of
    // gain: the linear power term and the power at Nyquist. Only their four
    // coefficients are stored. Audio filtering still uses one biquad.
    const double inverseQSquared = 1.0 / (prototypeQ * prototypeQ);
    const std::array<double, 4> result {
        0.5 * pi2 * c * inverseQSquared, pi2 * (1.0 + 0.5 * a),
        pi2 * pi2 * (c + d) * inverseQSquared, pi2 * pi2 * (1.0 + a + b)
    };
    if (!std::all_of(result.begin(), result.end(), [](double value) { return std::isfinite(value); }))
        return false;
    std::copy(result.begin(), result.end(), cache);
    // Keep the denominator's DC-to-Nyquist ratio safely away from zero in the
    // bilinear domain. sin(w/2)^2 supplies the cotangent ratios without another
    // trigonometric evaluation. Store powers in the factorizer's pi^4 units.
    cache[4] = 400.0 * pi2 * pi2 * ((1.0 - sc) / sc)
        * std::sqrt(((1.0 - sinePower[0]) * (1.0 - sinePower[1])) / (sinePower[0] * sinePower[1]));
    for (std::size_t i = 0; i < 3; ++i) {
        cache[5 + i] = sinePower[i];
        cache[8 + i] = detuning[i] / inverseQSquared;
    }
    return true;
}
} // namespace zldsp::filter
