#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>

namespace zldsp::filter {

// Ratios are relative to Nyquist. Three interior magnitudes plus the
// endpoint and DC determine the two power polynomials of a single biquad.
struct ShelfPowerGeometry {
    std::array<double, 3> tangentSquared, relativeSquared;
    double endpointSquared;

    static ShelfPowerGeometry make(double centre, double inverseQ, double amplitude) {
        const double gain = amplitude * amplitude;
        const double curvature = amplitude * (inverseQ * inverseQ - 2.0);
        double lower = centre * 0.5;
        double upper = std::min(centre, 1.0);
        const bool hasExtrema = curvature < -1.0e-9;
        if (hasExtrema) {
            const double sum = gain + 1.0;
            const double ratio = std::sqrt(-curvature / (sum + std::sqrt((sum - curvature) * (sum + curvature))));
            lower = std::min(centre * ratio, 1.0);
            upper = std::min(centre / ratio, 1.0);
        }
        const double edge = std::clamp((upper - 0.8) * 5.0, 0.0, 1.0);
        const double width = std::clamp(0.5 * inverseQ + 0.25 * (edge * edge) * (edge * edge), 0.1, 0.8);
        const bool twoExtrema = hasExtrema && upper < 0.95;
        const double first = twoExtrema ? upper : lower;
        const double second = twoExtrema ? lower : lower * (1.0 - width);
        const double third = lower * (1.0 - 0.05 * width);
        constexpr double pi = std::numbers::pi;
        const double upperRadians = std::max(0.7, upper * pi);
        const double endpoint = twoExtrema
            ? std::clamp(0.77 + 0.0196 * upperRadians * upperRadians, upper + 0.1 * (1.0 - upper), 1.0)
            : 1.0;
        const std::array<double, 3> points {std::min(first, 0.98), std::min(second, 0.90), std::min(third, 0.9751)};
        ShelfPowerGeometry result {};
        for (std::size_t i = 0; i < points.size(); ++i) {
            const double tangent = std::tan(0.5 * pi * points[i]);
            result.tangentSquared[i] = tangent * tangent;
            const double relative = points[i] / centre;
            result.relativeSquared[i] = relative * relative;
        }
        const double relativeEnd = endpoint / centre;
        result.endpointSquared = relativeEnd * relativeEnd;
        return result;
    }
};

inline void prepareShelfPower(double centre, double prototypeQ, double* cache) {
    cache[0] = centre;
    cache[1] = 1.0 / prototypeQ;
    if (cache[1] * cache[1] >= 2.0 - 1.0e-10) {
        const auto fixed = ShelfPowerGeometry::make(centre, cache[1], 1.0);
        std::copy(fixed.tangentSquared.begin(), fixed.tangentSquared.end(), cache + 2);
        std::copy(fixed.relativeSquared.begin(), fixed.relativeSquared.end(), cache + 5);
        cache[8] = fixed.endpointSquared;
    } else {
        cache[8] = 0.0;
    }
}

template <class Coeff>
std::array<double, 5> matchedShelfSection(bool lowShelf, double amplitude, const double* cache) {
    const double gain = amplitude * amplitude;
    ShelfPowerGeometry moving;
    const double* tangent = cache + 2;
    const double* relative = cache + 5;
    double endpoint = cache[8];
    if (endpoint == 0.0) {
        moving = ShelfPowerGeometry::make(cache[0], cache[1], amplitude);
        tangent = moving.tangentSquared.data();
        relative = moving.relativeSquared.data();
        endpoint = moving.endpointSquared;
    }
    // Normalize the shelf excursion before interpolation, so a vanishing
    // gain still gives a well-conditioned pole pair for moving filters.
    const double curvature = amplitude * (cache[1] * cache[1] - 2.0);
    const double offset = curvature / (gain + 1.0);
    const auto excursion = [&](double x) {
        return x * (x + offset) / (gain + x * (curvature + x));
    };
    const double endValue = excursion(endpoint);
    std::array<double, 3> values, ratios, rhs;
    for (std::size_t i = 0; i < values.size(); ++i) {
        values[i] = excursion(relative[i]);
        ratios[i] = values[i] / tangent[i];
        rhs[i] = (values[i] - endValue) * tangent[i];
    }
    // In t=tan(w/2)^2 the normalized excursion is
    // (p*t + end*t*t) / (d + r*t + t*t). Subtracting two rows eliminates p.
    const double v0 = values[0] - values[2], v1 = values[1] - values[2];
    const double u0 = ratios[0] - ratios[2], u1 = ratios[1] - ratios[2];
    const double b0 = rhs[2] - rhs[0], b1 = rhs[2] - rhs[1];
    const double invDet = 1.0 / (v0 * u1 - v1 * u0);
    const double d = (v0 * b1 - v1 * b0) * invDet;
    const double r = (b0 * u1 - b1 * u0) * invDet;
    const double p = rhs[2] + r * values[2] + d * ratios[2];
    const double excursionGain = (gain - 1.0) * (gain + 1.0);
    const double dc = std::sqrt(d);
    const double top = std::sqrt(1.0 + excursionGain * endValue);
    const double denMid = std::sqrt(r + 2.0 * dc);
    const double numMid = std::sqrt(r + excursionGain * p + 2.0 * dc * top);
    if (!(dc > 0.0 && top > 0.0 && denMid > 0.0 && numMid > 0.0)
        || !std::isfinite(dc + top + denMid + numMid)) {
        const double gainDb = 40.0 * std::log10(amplitude);
        return lowShelf ? Coeff::get2LowShelf(0.5 * cache[0], gainDb, 1.0 / cache[1])
                        : Coeff::get2HighShelf(0.5 * cache[0], gainDb, 1.0 / cache[1]);
    }
    // Low and high power responses are complementary in decibels.
    const double denTop = lowShelf ? top : 1.0, numTop = lowShelf ? 1.0 : top;
    const double denLinear = lowShelf ? numMid : denMid, numLinear = lowShelf ? denMid : numMid;
    const double scale = lowShelf ? gain : 1.0;
    const double denSum = dc + denLinear + denTop;
    const double numSum = dc + numLinear + numTop;
    if constexpr (Coeff::usesStateVariableShelf) {
        const double c1 = 2.0 * dc / denSum, c2 = std::sqrt(denTop / dc);
        return {scale * numSum / (2.0 * dc), c1, c2, scale * c2 * numTop / denTop, scale};
    } else {
        const double inv = 1.0 / denSum;
        return {2.0 * (dc - denTop) * inv, (dc - denLinear + denTop) * inv,
                scale * numSum * inv, scale * 2.0 * (dc - numTop) * inv,
                scale * (dc - numLinear + numTop) * inv};
    }
}
} // namespace zldsp::filter
