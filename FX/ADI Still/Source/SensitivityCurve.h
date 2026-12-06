#pragma once

#include "ResonanceEngine.h"
#include "SensitivityMath.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>

namespace still
{
class SensitivityCurve
{
public:
    SensitivityCurve() noexcept = default;

    SensitivityCurve(const Parameters& parameters, double sampleRate) noexcept
    {
        prepare(parameters, sampleRate);
    }

    void prepare(const Parameters& parameters, double sampleRate) noexcept
    {
        designRate = 4.0 * std::max(44100.0, std::isfinite(sampleRate) ? sampleRate : 44100.0);
        filters = {};
        internalPeak = peak(4000.0, parameters.hard ? 1.0 : static_cast<double>(0.8f), linearGain(6.0f));
        if (parameters.lowEnabled)
            makeCut(filters[0], parameters.lowHz, parameters.lowSlope, parameters.lowQ, true);
        if (parameters.highEnabled)
            makeCut(filters[1], parameters.highHz, parameters.highSlope, parameters.highQ, false);
        for (size_t index = 0; index < parameters.bands.size(); ++index)
        {
            const auto& band = parameters.bands[index];
            auto& filter = filters[index + 2];
            filter.balance = std::clamp(band.balance, -100.0f, 100.0f);
            if (!band.enabled) continue;
            const auto frequency = std::max(2.0, static_cast<double>(band.frequency));
            const auto quality = std::clamp(static_cast<double>(band.quality), 0.1, 10.0);
            const auto gain = std::clamp(band.sensitivityDb, -12.0f, 12.0f);
            switch (band.type)
            {
                case 1: filter.append(shelf(frequency, quality, linearGain(gain), false)); break;
                case 2: filter.append(shelf(frequency, quality, linearGain(gain), true)); break;
                case 3:
                case 4:
                {
                    const auto spread = 1.0 + 1.0 / (2.0 * quality * quality);
                    const auto ratio = std::sqrt(spread + std::sqrt(spread * spread - 1.0));
                    const auto lower = std::max(0.0, frequency / ratio);
                    const auto upper = std::min(designRate * 0.5, frequency * ratio);
                    if (band.type == 3)
                    {
                        // The paired shelves use the same three-decimal damping on both skirts.
                        const auto shelfQuality = std::round(std::pow(2.0, -0.25) * 1000.0) / 1000.0;
                        for (int stage = 0; stage < 2; ++stage)
                            filter.append(shelf(lower, shelfQuality, linearGain(gain * 0.5f), true));
                        for (int stage = 0; stage < 2; ++stage)
                            filter.append(shelf(upper, shelfQuality, linearGain(gain * -0.5f), true));
                    }
                    else
                    {
                        for (int section = 0; section < 2; ++section)
                            for (int stage = 0; stage < 2; ++stage)
                                filter.append(cutSection(upper, butterworthQuality(4, section), true));
                        for (int section = 0; section < 2; ++section)
                            for (int stage = 0; stage < 2; ++stage)
                                filter.append(cutSection(lower, butterworthQuality(4, section), false));
                        filter.append(notch(frequency, 6.0));
                        filter.parallelReject = true;
                    }
                    break;
                }
                case 5:
                    filter.append(shelf(frequency, quality, linearGain(-gain), false));
                    filter.append(shelf(frequency, quality, linearGain(gain), true));
                    break;
                default: filter.append(peak(frequency, quality, linearGain(gain))); break;
            }
        }
    }

    std::array<float, 6> responsesAt(double frequency) const noexcept
    {
        const auto delay = delayAt(frequency);
        const auto delaySquared = delay * delay;
        std::array<float, 6> responses {};
        for (size_t index = 0; index < filters.size(); ++index)
            responses[index] = filters[index].magnitudeAt(delay, delaySquared);
        return responses;
    }

    float internalResponseAt(double frequency) const noexcept
    {
        const auto delay = delayAt(frequency);
        return internalPeak.magnitudeAt(delay, delay * delay);
    }

    float combineResponses(const std::array<float, 6>& responses, int channel = 0) const noexcept
    {
        auto response = 1.0f;
        for (size_t index = 0; index < filters.size(); ++index)
        {
            const auto weight = channel < 0 ? 1.0f : std::clamp(1.0f + (channel == 0 ? -1.0f : 1.0f)
                * filters[index].balance * 0.01f, 0.0f, 1.0f);
            response *= 1.0f + weight * (responses[index] - 1.0f);
        }
        return response;
    }

    float responseAt(double frequency, int channel = 0) const noexcept
    {
        return combineResponses(responsesAt(frequency), channel);
    }

private:
    static constexpr double twoPi = 6.283185307179586476925286766559;

    static double butterworthQuality(int order, int section) noexcept
    {
        const auto poleAngle = (2.0 * section + 1.0) * twoPi / (4.0 * order);
        const auto poleQuality = 1.0 / (2.0 * std::cos(poleAngle));
        const auto precision = order == 2 ? 1000.0 : 100.0;
        return std::round(poleQuality * precision) / precision;
    }

    struct Section
    {
        Section() noexcept = default;

        Section(std::array<double, 3> upper, std::array<double, 3> lower) noexcept
            : originalNumerator(upper), originalDenominator(lower)
        {
            for (size_t index = 0; index < numerator.size(); ++index)
            {
                numerator[index] = static_cast<float>(upper[index]);
                denominator[index] = static_cast<float>(lower[index]);
            }
        }

        float magnitudeAt(std::complex<float> delay, std::complex<float> delaySquared) const noexcept
        {
            auto upper = std::complex<float>(numerator[0], 0.0f);
            upper += numerator[1] * delay;
            upper += numerator[2] * delaySquared;
            auto lower = std::complex<float>(denominator[0], 0.0f);
            lower += denominator[1] * delay;
            lower += denominator[2] * delaySquared;
            const auto energy = lower.real() * lower.real() + lower.imag() * lower.imag();
            if (energy > 0.0f && std::isfinite(energy))
            {
                const auto reciprocal = 1.0f / energy;
                const auto real = (upper.real() * lower.real() + upper.imag() * lower.imag()) * reciprocal;
                const auto imaginary = (upper.imag() * lower.real() - upper.real() * lower.imag()) * reciprocal;
                const auto magnitude = std::sqrt(real * real + imaginary * imaginary);
                if (std::isfinite(magnitude)) return magnitude;
            }
            const auto preciseDelay = std::polar(1.0, std::atan2(static_cast<double>(delay.imag()), static_cast<double>(delay.real())));
            const auto preciseSquared = preciseDelay * preciseDelay;
            const auto preciseUpper = originalNumerator[0] + originalNumerator[1] * preciseDelay + originalNumerator[2] * preciseSquared;
            const auto preciseLower = originalDenominator[0] + originalDenominator[1] * preciseDelay + originalDenominator[2] * preciseSquared;
            return static_cast<float>(std::abs(preciseUpper / preciseLower));
        }

        std::array<float, 3> numerator { 1.0f, 0.0f, 0.0f };
        std::array<float, 3> denominator { 1.0f, 0.0f, 0.0f };
        std::array<double, 3> originalNumerator { 1.0, 0.0, 0.0 };
        std::array<double, 3> originalDenominator { 1.0, 0.0, 0.0 };
    };

    struct Filter
    {
        std::array<Section, 9> sections {};
        int count = 0;
        float balance = 0.0f;
        bool parallelReject = false;

        void append(Section section) noexcept
        {
            sections[static_cast<size_t>(count++)] = section;
        }

        float magnitudeAt(std::complex<float> delay, std::complex<float> delaySquared) const noexcept
        {
            if (parallelReject)
            {
                auto highPass = 1.0f;
                auto lowPass = 1.0f;
                for (int index = 0; index < 4; ++index)
                {
                    highPass *= sections[static_cast<size_t>(index)].magnitudeAt(delay, delaySquared);
                    lowPass *= sections[static_cast<size_t>(index + 4)].magnitudeAt(delay, delaySquared);
                }
                return (highPass + lowPass) * sections[8].magnitudeAt(delay, delaySquared);
            }
            auto result = 1.0f;
            for (int index = 0; index < count; ++index)
                result *= sections[static_cast<size_t>(index)].magnitudeAt(delay, delaySquared);
            return result;
        }
    };

    static float linearGain(float decibels) noexcept
    {
        return static_cast<float>(std::pow(10.0, static_cast<double>(decibels) / 20.0));
    }

    Section peak(double frequency, double quality, float gain) const noexcept
    {
        const auto omega = twoPi * std::max(2.0, frequency) / designRate;
        const auto amplitude = static_cast<double>(std::sqrt(gain));
        const auto alpha = std::sin(omega) / (2.0 * quality);
        const auto middle = -2.0 * std::cos(omega);
        return { { 1.0 + alpha * amplitude, middle, 1.0 - alpha * amplitude },
                 { 1.0 + alpha / amplitude, middle, 1.0 - alpha / amplitude } };
    }

    Section shelf(double frequency, double quality, float gain, bool highPass) const noexcept
    {
        const auto omega = twoPi * std::max(2.0, frequency) / designRate;
        const auto cosine = std::cos(omega);
        const auto amplitude = static_cast<double>(std::sqrt(gain));
        const auto beta = std::sin(omega) * std::sqrt(amplitude) / quality;
        const auto sum = amplitude + 1.0;
        const auto difference = amplitude - 1.0;
        if (highPass)
            return { { amplitude * (sum + difference * cosine + beta),
                       -2.0 * amplitude * (difference + sum * cosine),
                       amplitude * (sum + difference * cosine - beta) },
                     { sum - difference * cosine + beta,
                       2.0 * (difference - sum * cosine), sum - difference * cosine - beta } };
        return { { amplitude * (sum - difference * cosine + beta),
                   2.0 * amplitude * (difference - sum * cosine),
                   amplitude * (sum - difference * cosine - beta) },
                 { sum + difference * cosine + beta,
                   -2.0 * (difference + sum * cosine), sum + difference * cosine - beta } };
    }

    Section cutSection(double frequency, double quality, bool highPass) const noexcept
    {
        const auto tangent = highPass ? std::tan(0.5 * twoPi * frequency / designRate)
                                     : 1.0 / std::tan(0.5 * twoPi * frequency / designRate);
        const auto square = tangent * tangent;
        const auto damping = (1.0 / quality) * tangent;
        const auto normalization = 1.0 / (damping + 1.0 + square);
        const auto middle = highPass ? normalization * 2.0 * (square - 1.0) : (1.0 - square) * normalization * 2.0;
        return { { normalization, (highPass ? -2.0 : 2.0) * normalization, normalization },
                 { 1.0, middle, ((1.0 - damping) + square) * normalization } };
    }

    Section notch(double frequency, double quality) const noexcept
    {
        const auto tangent = 1.0 / std::tan(0.5 * twoPi * frequency / designRate);
        const auto square = tangent * tangent;
        const auto damping = (1.0 / quality) * tangent;
        const auto normalization = 1.0 / (damping + 1.0 + square);
        const auto outer = (1.0 + square) * normalization;
        const auto middle = 2.0 * (1.0 - square) * normalization;
        return { { outer, middle, outer }, { 1.0, middle, (1.0 - damping + square) * normalization } };
    }

    void makeCut(Filter& filter, float frequency, int slope, float quality, bool highPass) const noexcept
    {
        const auto cutoff = std::max(2.0, static_cast<double>(frequency));
        slope = std::clamp(slope, 0, 3);
        if (slope == 0)
        {
            const auto pole = std::exp(-twoPi * cutoff / designRate);
            const auto coefficient = (1.0 + pole) * 0.5;
            filter.append(highPass ? Section { { coefficient, -coefficient, 0.0 }, { 1.0, -pole, 0.0 } }
                                  : Section { { 1.0 - pole, 0.0, 0.0 }, { 1.0, -pole, 0.0 } });
        }
        else
        {
            const auto order = 1 << slope;
            for (int section = 0; section < order / 2; ++section)
                filter.append(cutSection(cutoff, butterworthQuality(order, section), highPass));
        }
        const auto resonanceGain = 1.0f + 0.5f * (std::clamp(quality, 0.707f, 10.0f) - 0.707f);
        filter.append(peak(cutoff, 0.5 * static_cast<double>(1 << slope), resonanceGain));
    }

    std::complex<float> delayAt(double frequency) const noexcept
    {
        const auto angularScale = static_cast<float>(twoPi / static_cast<double>(static_cast<float>(designRate)));
        const auto angle = static_cast<float>(std::max(0.0, frequency)) * angularScale;
        return SensitivityMath::unitDelay(angle);
    }

    double designRate = 192000.0;
    std::array<Filter, 6> filters {};
    Section internalPeak;
};
}
