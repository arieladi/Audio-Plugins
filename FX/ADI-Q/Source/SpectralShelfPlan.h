#pragma once

#include "SpectralMagnitude.h"
#include "SpectralRegionLayout.h"

#include <cstdint>
#include <span>
#include <vector>

namespace adi_q::spectral_internal
{
// A manual shelf uses two independent frequency grids. Several detector
// intervals overlap at an input bin, while each synthesis bin has one owner.
class SpectralShelfPlan
{
public:
    struct Region
    {
        double octave = 0.0;
        float sensitivity = 0.0f;
        float attack = 0.0f;
        float release = 0.0f;
    };

    void prepare(int maximumDetectorBins, int maximumSynthesisBins)
    {
        detector.resize(static_cast<std::size_t>(maximumDetectorBins));
        synthesis.resize(static_cast<std::size_t>(maximumSynthesisBins));
    }

    void configure(const SpectralDynamics::Band& band, double hostRate, double workingRate,
                   int detectorSize, int synthesisSize, float attackProportion, float releaseProportion,
                   int hopFrames, std::span<float> endpointDb, std::span<float> baseDb) noexcept
    {
        const auto type = band.shape == SpectralDynamics::Shape::LowShelf ? zldsp::filter::kLowShelf : zldsp::filter::kHighShelf;
        const auto quality = zldsp::filter::FilterDesign::shelfPrototypeQuality(type, 2, band.order == 1 ? 1.0f : band.q);
        const double width = (1.0 / band.order) / quality;
        const SpectralRegionLayout layout(band, 0.5 * hostRate, std::hypot(1.0, width) + width);
        count = layout.count;
        detectorCount = detectorSize / 2 + 1;
        outputCount = synthesisSize / 2 + 1;
        positiveRange = band.rangeDb > 0;
        minGain = std::exp(-std::abs(band.rangeDb) * dbToLogGain);
        setThreshold(band.thresholdDb);
        auto endpoint = band;
        endpoint.staticGainDb += band.rangeDb;
        const OrderedMagnitude base(band), target(endpoint);
        const double centre = std::log2(band.frequencyHz / 1000.0);
        for (int index = 0; index < count; ++index)
        {
            auto& region = regions[static_cast<std::size_t>(index)];
            region.octave = layout.octaveAt(index);
            const auto hz = 1000.0 * std::exp2(region.octave);
            const auto shape = normalizedDifference(target.at(hz), base.at(hz), band.rangeDb);
            region.sensitivity = std::abs(shape) * static_cast<float>(std::exp((region.octave - centre) * band.tiltDbPerOctave * dbToLogGain));
        }
        setTimes(workingRate, attackProportion, releaseProportion, hopFrames);
        const double physicalHalfSize = detectorSize * 0.5 * (hostRate / workingRate);
        const double detectorStep = (workingRate / detectorSize) * physicalHalfSize / (physicalHalfSize - 1.0);
        firstDetectorBin = detectorCount;
        endDetectorBin = 0;
        for (int bin = 0; bin < detectorCount; ++bin)
        {
            auto& source = detector[static_cast<std::size_t>(bin)];
            source = {};
            if (bin == 0) continue;
            const double position = (std::log2(bin * detectorStep / 1000.0) - layout.first) / layout.step;
            const int interval = static_cast<int>(std::floor(position));
            source.first = static_cast<std::uint8_t>(std::clamp(interval - 1, 0, count));
            source.end = static_cast<std::uint8_t>(std::clamp(interval + 2, 0, count));
            if (source.first < source.end)
            {
                firstDetectorBin = std::min(firstDetectorBin, bin);
                endDetectorBin = bin + 1;
            }
            for (int index = source.first; index < source.end; ++index)
            {
                const auto offset = position - index;
                const auto taper = std::clamp(std::min(1.0 + offset, 2.0 - offset), 0.0, 1.0);
                const auto sensitivity = regions[static_cast<std::size_t>(index)].sensitivity;
                source.weights[static_cast<std::size_t>(index - source.first)] = static_cast<float>(taper * sensitivity * sensitivity);
            }
        }
        const double synthesisStep = workingRate / synthesisSize;
        if (band.staticGainDb == 0.0f) std::fill_n(baseDb.data(), outputCount, 0.0f);
        else base.writeBins(synthesisStep, baseDb.data(), outputCount);
        if (endpoint.staticGainDb == 0.0f) std::fill_n(endpointDb.data(), outputCount, 0.0f);
        else target.writeBins(synthesisStep, endpointDb.data(), outputCount);
        for (int bin = 0; bin < outputCount; ++bin)
        {
            const auto i = static_cast<std::size_t>(bin);
            const int index = bin == 0 ? -1 : static_cast<int>(std::floor((std::log2(bin * synthesisStep / 1000.0) - layout.first) / layout.step));
            synthesis[i] = { index >= 0 && index < count ? index : -1,
                             normalizedDifference(endpointDb[i], baseDb[i], band.rangeDb),
                             std::exp(baseDb[i] * dbToLogGain) };
        }
    }

    void reset() noexcept { requested.fill(0.0f); removal.fill(0.0f); published.fill(0.0f); }

    void setThreshold(float db) noexcept { threshold = std::exp(db * dbToLogGain); }

    void setTimes(double workingRate, float attackProportion, float releaseProportion, int hopFrames = 512) noexcept
    {
        const double a = std::clamp(static_cast<double>(attackProportion), 0.0, 1.0);
        const double r = std::clamp(static_cast<double>(releaseProportion), 0.0, 1.0);
        const auto segment = [r](double begin, double end) { return std::max(0.0, std::min(r, end) - begin); };
        const double releaseCurve = segment(0.0, 1.0 / 7.0) + 16.0 * segment(1.0 / 7.0, 5.0 / 14.0)
            + 22.0 * segment(5.0 / 14.0, 5.0 / 7.0) + 50.0 * segment(5.0 / 7.0, 1.0);
        for (int index = 0; index < count; ++index)
        {
            auto& region = regions[static_cast<std::size_t>(index)];
            const double time = std::clamp(0.10857919 - 0.0065373 * (region.octave + std::log2(1000.0)), 0.005, 0.066);
            const double tick = -static_cast<double>(hopFrames) / (workingRate * time);
            region.attack = static_cast<float>(std::exp(tick / (0.005 + 2.4994 * a * a * a)));
            region.release = static_cast<float>(std::exp(tick / (1.0 + 0.826 * releaseCurve)));
        }
    }

    void detect(std::span<const float> normalizedKeyPower) noexcept
    {
        requested.fill(0.0f);
        for (int bin = firstDetectorBin; bin < endDetectorBin; ++bin)
        {
            const auto& source = detector[static_cast<std::size_t>(bin)];
            const auto power = normalizedKeyPower[static_cast<std::size_t>(bin)];
            for (int index = source.first; index < source.end; ++index)
            {
                auto& peak = requested[static_cast<std::size_t>(index)];
                peak = std::max(peak, power * source.weights[static_cast<std::size_t>(index - source.first)]);
            }
        }
        for (int index = 0; index < count; ++index)
        {
            auto& level = requested[static_cast<std::size_t>(index)];
            level = std::sqrt(level);
            level = level > threshold ? 1.0f - std::max(minGain, threshold / level) : 0.0f;
        }
    }

    bool advance() noexcept
    {
        bool changed = false;
        for (int index = 0; index < count; ++index)
        {
            const auto i = static_cast<std::size_t>(index);
            const float difference = removal[i] - requested[i];
            float updated = requested[i] + difference * (difference < 0.0f ? regions[i].attack : regions[i].release);
            if (updated < 1.0e-12f) updated = 0.0f;
            changed |= std::abs(updated - published[i]) > 1.e-7f;
            removal[i] = updated;
        }
        if (changed) std::copy_n(removal.begin(), count, published.begin());
        return changed;
    }

    float gainAt(int bin) const noexcept
    {
        const auto& output = synthesis[static_cast<std::size_t>(bin)];
        if (output.region < 0) return output.baseGain;
        const float change = 1.0f - std::abs(output.weight) * removal[static_cast<std::size_t>(output.region)];
        return positiveRange == (output.weight > 0) ? output.baseGain / change : output.baseGain * change;
    }

    float changeDbAt(int bin) const noexcept
    {
        const auto& output = synthesis[static_cast<std::size_t>(bin)];
        return 20.0f * std::log10(gainAt(bin) / output.baseGain);
    }

private:
    static float normalizedDifference(float endpoint, float base, float range) noexcept
    {
        return std::abs(range) < 1.0e-6f ? 0.0f : std::clamp((endpoint - base) / range, -1.0f, 1.0f);
    }

    struct DetectorBin { std::uint8_t first = 0, end = 0; std::array<float, 3> weights {}; };
    struct SynthesisBin { int region = -1; float weight = 0.0f, baseGain = 1.0f; };
    static constexpr float dbToLogGain = 0.1151292546497023f;
    std::vector<DetectorBin> detector;
    std::vector<SynthesisBin> synthesis;
    std::array<Region, 128> regions {};
    std::array<float, 128> requested {}, removal {}, published {};
    int count = 0, detectorCount = 0, outputCount = 0;
    int firstDetectorBin = 0, endDetectorBin = 0;
    bool positiveRange = false;
    float threshold = 0.0f, minGain = 1.0f;
};
}
