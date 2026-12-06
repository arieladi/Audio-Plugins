#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>

namespace zldsp::filter {
// Second-order high-pass with an exact DC zero. Fit inverse power rather
// than amplitude so the same calculation covers deep cuts and narrow peaks.
template <class Coeff>
std::array<double, 5> matchedHighPassSection(double normalizedFrequency, double quality) {
    const double centre = normalizedFrequency * 2.0; // fraction of Nyquist
    const double inverseQ2 = 1.0 / (quality * quality);
    const double resonance = std::max(0.0, 1.0 - 0.5 * inverseQ2);
    // Beyond a displayed Q of 20 the sampling knot stays put; the
    // prototype magnitudes and peak still follow the full Q control.
    constexpr double maximumKnotQ = 20.0;
    const double anchorResonance = std::min(resonance, 1.0 - 1.0 / (maximumKnotQ * maximumKnotQ));
    double shoulder = centre / (1.0 + anchorResonance * (std::max(0.5, std::sqrt(anchorResonance)) - 1.0));
    shoulder = std::min({shoulder, 0.7 + 0.3 * anchorResonance,
                         1.0 - std::clamp(shoulder - 1.0, 0.0, 0.3)});
    const double lower = shoulder * (0.2 - (0.18 / 14.0) * std::clamp(inverseQ2 - 8.0, 0.0, 14.0));
    double edge = 1.0;
    if (resonance > 0.0) {
        const double peak = centre / std::sqrt(resonance);
        if (peak < 1.0) {
            const double offset = (peak - 0.3) / 0.72;
            const double extension = 0.785 + 0.2 * offset * offset;
            if (extension < 0.96)
                edge = std::max(peak, extension);
        }
    }
    const auto inversePower = [centre, inverseQ2](double frequency) {
        const double ratio = centre / frequency;
        const double squared = ratio * ratio;
        const double delta = 1.0 - squared;
        return delta * delta + squared * inverseQ2;
    };
    const double topPower = inversePower(edge);
    const std::array<double, 3> points{shoulder, lower, shoulder * 0.001};
    std::array<double, 3> t, target, rhs;
    for (std::size_t i = 0; i < points.size(); ++i) {
        const double cotangent = 1.0 / std::tan((std::numbers::pi / 2.0) * points[i]);
        t[i] = cotangent * cotangent;
        target[i] = inversePower(points[i]);
        rhs[i] = (target[i] - topPower) / t[i];
    }
    // In t=cot(w/2)^2, inverse power is (U+Vt+Wt^2)/(1+Nt).
    // Subtract adjacent rows to eliminate V, then solve W and N.
    const double step01 = 1.0 / (t[0] - t[1]);
    const double step12 = 1.0 / (t[1] - t[2]);
    const double first = (rhs[0] - rhs[1]) * step01;
    const double second = (rhs[1] - rhs[2]) * step12;
    const double slope01 = (target[0] - target[1]) * step01;
    const double slope12 = (target[1] - target[2]) * step12;
    const double numerator = std::max(0.0, (second - first) / (slope01 - slope12));
    const double quadratic = first + numerator * slope01;
    const double linear = rhs[0] + numerator * target[0] - quadratic * t[0];
    const double dc = std::sqrt(quadratic);
    const double top = std::sqrt(topPower);
    const double mid = std::sqrt(linear + 2.0 * dc * top);
    if (!(dc > 0.0 && top > 0.0 && mid > 0.0) || !std::isfinite(dc + top + mid + numerator))
        return Coeff::get2HighPass(normalizedFrequency, quality);
    const double norm = 1.0 / (dc + top + mid);
    const double zero = std::sqrt(numerator);
    if constexpr (Coeff::usesStateVariableShelf) {
        const double integrator = std::sqrt(top / dc);
        return {(1.0 + zero) / (2.0 * dc), 2.0 * dc * norm, integrator, integrator / top, 0.0};
    } else {
        return {2.0 * (dc - top) * norm, (dc + top - mid) * norm,
                (1.0 + zero) * norm, -2.0 * norm, (1.0 - zero) * norm};
    }
}
} // namespace zldsp::filter
