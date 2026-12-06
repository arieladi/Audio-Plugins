#pragma once

#include "SpectralDynamics.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace adi_q::spectral_internal
{
struct SpectralRegionLayout
{
    SpectralRegionLayout(const SpectralDynamics::Band& band, double nyquistHz,
                         double upperRatio) noexcept
    {
        const bool bell = band.shape == SpectralDynamics::Shape::Bell;
        const double centre = std::log2(band.frequencyHz / 1000.0);
        const double half = bell ? std::asinh((std::numbers::sqrt2 / band.q) * (0.5 + 1.0 / band.order))
                                    / std::numbers::ln2 : std::log2(upperRatio);
        constexpr double shelfFloorHz = 3.321928094887362;
        first = band.shape == SpectralDynamics::Shape::LowShelf ? std::log2(shelfFloorHz / 1000.0) : centre - half;
        const double end = band.shape == SpectralDynamics::Shape::HighShelf ? std::log2(nyquistHz / 1000.0) : centre + half;
        const double span = bell ? 2.0 * half : std::max(end - first, 0.01);
        const double progress = std::clamp(bell ? std::log10(band.frequencyHz / 80.0) * 0.5
                                                : (0.5 * (first + end) - std::log2(0.08)) / std::log2(100.0), 0.0, 1.0);
        const double bassStep = 0.25 - 0.1875 * band.density;
        const double trebleStep = 0.05 - 0.0375 * band.density;
        count = std::clamp(static_cast<int>(span / std::lerp(bassStep, trebleStep, progress)), 4, 128);
        step = span / count;
    }

    double octaveAt(int index) const noexcept { return first + index * step; }

    int count = 0;
    double first = 0.0;
    double step = 0.0;
};
}
