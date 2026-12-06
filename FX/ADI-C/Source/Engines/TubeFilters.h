// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "../adi/mix/filters/MatchedSection.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>

namespace adic::tube_filters {
using adi::mix::filters::Coefficients;

// Transposed direct form II keeps the delay state continuous when the pole
// coefficients move. Round once between sections, including in a cascade.
struct Section {
    Coefficients coefficients{};
    double first{}, second{};
    void reset() noexcept { first = second = 0.; }
    void prime(float level) noexcept {
        const auto& c = coefficients;
        second = (c.b2 - c.a2) * level;
        first = (c.b1 - c.a1) * level + second;
    }
    float sample(float input) noexcept {
        const double x = input;
        const auto& c = coefficients;
        const double y = c.b0 * x + first;
        first = (c.b1 * x - c.a1 * y) + second;
        second = c.b2 * x - c.a2 * y;
        return static_cast<float>(y);
    }
};

inline double warp(double rate, float logHz) noexcept {
    const float hz = static_cast<float>(std::exp(static_cast<double>(logHz) * std::numbers::ln2));
    const float omega = static_cast<float>((hz + hz) * std::numbers::pi / rate);
    return static_cast<float>(std::tan(static_cast<double>(omega * .5f)));
}

inline Coefficients firstOrder(double t, double b1, double b0, double a0) noexcept {
    const double b = t * b0, a = t * a0, inverse = 1. / (a + 1.);
    return {(b + b1) * inverse, (b - b1) * inverse, 0., (a - 1.) * inverse, 0.};
}

inline Coefficients secondOrder(double t, double b2, double b1, double a1, double a0) noexcept {
    const double squared = t * t * a0, central = squared + 1., damping = t * a1;
    const double inverse = 1. / (central + damping);
    return {(b2 + t * b1) * inverse, -b2 * (inverse + inverse), (b2 - t * b1) * inverse,
            (squared - 1.) * (inverse + inverse), (central - damping) * inverse};
}

inline Coefficients shelf(double t, double rootGain) noexcept {
    return firstOrder(t, 1., rootGain, 1. / rootGain);
}

inline void configureBandpass(std::array<Section, 3>& sections, double t) noexcept {
    // Normalized analogue third-order Butterworth band-pass, centre 60 Hz,
    // bandwidth 1 / sqrt(2). Each pole pair is normalized at the centre.
    sections[0].coefficients = secondOrder(t, 0., .5207800208214266, .2486680268381282, .5424237444470417);
    sections[1].coefficients = secondOrder(t, 0., .9600981153397043, .45843868264215737, 1.8435771115060984);
    sections[2].coefficients = secondOrder(t, 0., .7071067094802856, .7071067094802856, 1.);
}

inline void configureHighpass(std::array<Section, 2>& sections, double t) noexcept {
    constexpr float butterworth = .7071067690849304f;
    constexpr float damping = butterworth / (.7071000337600708f * butterworth);
    sections[0].coefficients = secondOrder(t, 1., 0., damping, 1.);
    sections[1].coefficients = firstOrder(t, 1., 0., 1.);
}

inline bool outputShelf(double rate, Coefficients& result) noexcept {
    constexpr float butterworth = .7071067690849304f;
    const float q = static_cast<float>(std::pow(32., static_cast<float>(std::log(.6699999570846558))
                                               * .13554251194000244f + .5f)) * .125f;
    const double gain = static_cast<float>(std::exp(.4300000071525574 * .1151292546497023));
    const double root = std::pow(gain, .25);
    const float norm = static_cast<float>(std::sqrt(gain)) * static_cast<float>(std::sqrt(gain));
    const float qFactor = butterworth / q;
    adi::mix::filters::MatchRequest request;
    request.numerator = {norm, static_cast<float>(norm * std::numbers::sqrt2 / root * qFactor), norm / (root * root)};
    request.denominator = {1., static_cast<float>(std::numbers::sqrt2 * root * qFactor), root * root};
    const float hz = static_cast<float>(std::exp(13.82376480102539 * std::numbers::ln2));
    const double w = static_cast<float>((hz + hz) * std::numbers::pi / rate);
    const double bend = std::clamp(std::min(w, std::numbers::pi) / std::numbers::pi - .8, 0., .2);
    const float bias = static_cast<float>(bend * bend * 25.);
    const float blend = std::clamp(static_cast<float>(static_cast<double>(bias) * bias * .25 + butterworth * qFactor), .1f, .8f);
    const double half = w * .5;
    request.angularFrequency = w;
    request.points = {std::min(half, .98 * std::numbers::pi), std::min((1. - blend) * half, .9 * std::numbers::pi),
                      std::min((1. - .05 * blend) * half, .9751 * std::numbers::pi)};
    request.highReference = std::numbers::pi;
    return adi::mix::filters::design(request, result) == adi::mix::filters::Status::Ok;
}
} // namespace adic::tube_filters
