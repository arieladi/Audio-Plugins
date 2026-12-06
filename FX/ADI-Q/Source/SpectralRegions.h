#pragma once

#include "SpectralMagnitude.h"
#include "SpectralRegionLayout.h"

namespace adi_q::spectral_internal
{
// Each detector has a flat central interval and overlaps its two neighbours.
// The intervals are logarithmic, while the FFT bins are evenly spaced in Hz.
class SpectralRegions
{
public:
    static bool active(const SpectralDynamics::Band& band) noexcept
    {
        const bool bell = band.automaticThreshold && band.shape == SpectralDynamics::Shape::Bell;
        const bool shelf = !band.automaticThreshold && band.shape != SpectralDynamics::Shape::Bell;
        return (bell || shelf) && std::abs(band.rangeDb) >= 1.0e-6f;
    }

    void configure(const SpectralDynamics::Band& band, double spacing, int bins, double upperRatio) noexcept
    {
        const double centre = std::log2(band.frequencyHz / 1000.0);
        const bool bell = band.shape == SpectralDynamics::Shape::Bell;
        const bool lowShelf = band.shape == SpectralDynamics::Shape::LowShelf;
        const SpectralRegionLayout layout(band, spacing * (bins - 1), upperRatio);
        const int previousCount = count;
        count = layout.count;
        const double step = layout.step;
        inverseStep = static_cast<float>(1.0 / step);
        minimumRatio = std::exp(-std::abs(band.rangeDb) * 0.1151292546497023f);
        automatic = band.automaticThreshold;
        setThreshold(band.thresholdDb);
        const auto binAt = [&](double edge)
        {
            return static_cast<int>(std::clamp(std::ceil(1000.0 * std::exp2(edge) / spacing), 0.0,
                                               static_cast<double>(bins)));
        };
        // The shelf detector spans DC to Nyquist over the positive-frequency bins.
        // Its last regular bin represents Nyquist. Synthesis retains the physical FFT grid.
        const double detectorOffset = bell || bins < 3 ? 0.0 : std::log2(static_cast<double>(bins - 1) / (bins - 2));
        auto endpoint = band;
        endpoint.staticGainDb += band.rangeDb;
        const OrderedMagnitude base(band), target(endpoint);
        for (int i = 0; i < count; ++i)
        {
            const auto edge = layout.octaveAt(i);
            auto& region = intervals[i];
            if (i >= previousCount)
                region.removal = 0.0f;
            region.octave = static_cast<float>(edge - detectorOffset);
            region.begin = binAt(edge - detectorOffset - step);
            region.firstOutput = lowShelf && i == 0 ? 0 : binAt(edge);
            region.endOutput = band.shape == SpectralDynamics::Shape::HighShelf && i + 1 == count ? bins : binAt(edge + step);
            region.end = binAt(edge - detectorOffset + 2.0 * step);
            const auto hz = 1000.0 * std::exp2(edge);
            const auto proportion = (target.at(hz) - base.at(hz)) / band.rangeDb;
            const auto shape = std::clamp(bell ? proportion : std::abs(proportion), 0.0f, 1.0f);
            region.detectorGain = shape * static_cast<float>(std::exp((edge - centre) * band.tiltDbPerOctave
                                                                      * 0.1151292546497023));
        }
    }

    void setThreshold(float db) noexcept
    {
        manualRatio = std::exp(db * 0.1151292546497023f);
    }

    void reset() noexcept
    {
        referenceLevel = 0.001f;
        for (int i = 0; i < count; ++i)
            intervals[i].removal = 0.0f;
    }

    // Returns the largest positive dB excursion. The caller supplies one normalized
    // spectrum shared by all bands that use the same input and channel placement.
    template <typename Apply>
    float update(const float* power, const float* octaves, float referenceRelease,
                 float attack, float release, Apply&& apply) noexcept
    {
        float highest = 0.001f;
        for (int i = 0; i < count; ++i)
        {
            auto& r = intervals[i];
            float strongest = 0.0f;
            for (int k = r.begin; k < r.firstOutput; ++k)
                strongest = std::max(strongest, power[k] * (1.0f + (octaves[k] - r.octave) * inverseStep));
            for (int k = r.firstOutput; k < r.endOutput; ++k)
                strongest = std::max(strongest, power[k]);
            for (int k = r.endOutput; k < r.end; ++k)
                strongest = std::max(strongest, power[k] * (2.0f - (octaves[k] - r.octave) * inverseStep));
            r.level = std::sqrt(strongest) * r.detectorGain;
            highest = std::max(highest, r.level);
        }
        if (automatic)
            referenceLevel = std::max(highest, highest + referenceRelease * (referenceLevel - highest));
        const auto threshold = automatic ? referenceLevel * minimumRatio : manualRatio;
        float peak = 0.0f;
        for (int i = 0; i < count; ++i)
        {
            auto& r = intervals[i];
            const float requested = r.level > threshold ? 1.0f - std::max(minimumRatio, threshold / r.level) : 0.0f;
            const float coefficient = requested > r.removal ? attack : release;
            r.removal = requested + coefficient * (r.removal - requested);
            if (r.removal < 1.0e-12f)
                r.removal = 0.0f;
            peak = std::max(peak, apply(r.firstOutput, r.endOutput, r.removal));
        }
        return peak;
    }

private:
    struct Interval
    {
        int begin = 0, firstOutput = 0, endOutput = 0, end = 0;
        float octave = 0.0f, detectorGain = 0.0f, level = 0.0f, removal = 0.0f;
    };
    std::array<Interval, 128> intervals {};
    int count = 0;
    bool automatic = true;
    float manualRatio = 1.0f;
    float inverseStep = 1.0f, minimumRatio = 1.0f, referenceLevel = 0.001f;
};
}
