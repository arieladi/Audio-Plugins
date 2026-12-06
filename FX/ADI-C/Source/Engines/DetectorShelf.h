// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "../adi/mix/filters/MatchedSection.hpp"
#include <algorithm>
#include <cmath>
#include <numbers>
namespace adic {
enum class DetectorShelf { dark, gentle };
inline bool designDetectorShelf(DetectorShelf type, double sampleRate, adi::mix::filters::Coefficients &result) noexcept {
    const bool dark = type == DetectorShelf::dark;
    constexpr double pi = std::numbers::pi;
    constexpr float butterworth = .7071067690849304f;
    const float normalizedQ = static_cast<float>(std::log(dark ? .24547985196113586 : .25)) * .13554251194000244f + .5f;
    const float q = static_cast<float>(std::pow(32., normalizedQ)) * .125f;
    const float damping = butterworth / q;
    const float gain = static_cast<float>(std::exp((dark ? -11. : -.11600112915039062) * .1151292546497023));
    const double prototypeScale = std::pow(static_cast<double>(gain), dark ? .25 : .5);
    const float numeratorScale = std::sqrt(gain) * std::sqrt(gain);
    const double hz = static_cast<float>(std::exp((dark ? 14.70455265045166 : 9.781359672546387) * std::numbers::ln2));
    const double omega = static_cast<float>((hz + hz) * pi / sampleRate);
    const double bend = std::clamp(std::min(omega, pi) / pi - .8, 0., .2);
    const float weight = static_cast<float>(bend * bend * 25.);
    const float factor = std::clamp(static_cast<float>(static_cast<double>(weight) * weight * .25 + butterworth * damping), .1f, .8f);
    // A second-order high-shelf prototype with conjugate poles and zeros.
    // Polynomials are stored in descending powers of s.
    const double twiceCosine = 2. * std::sin(pi * .25);
    adi::mix::filters::MatchRequest request;
    request.numerator = {numeratorScale, static_cast<float>(numeratorScale * twiceCosine / prototypeScale * damping),
                         numeratorScale / (prototypeScale * prototypeScale)};
    request.denominator = {1., static_cast<float>(twiceCosine * prototypeScale * damping),
                           prototypeScale * prototypeScale};
    request.angularFrequency = omega;
    const double midpoint = omega * .5;
    request.points = {std::min(midpoint, .98 * pi), std::min((1. - factor) * midpoint, .90 * pi),
                      std::min((1. - .05 * factor) * midpoint, .9751 * pi)};
    if (!dark) {
        const double center = std::min(omega, .6 * pi);
        request.points = {center, .05 * center, .5 * center};
    }
    request.highReference = pi;
    return adi::mix::filters::design(request, result) == adi::mix::filters::Status::Ok;
}
}
