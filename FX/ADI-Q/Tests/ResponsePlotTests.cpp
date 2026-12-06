#include "ResponsePlot.h"
#include "dsp/filter/iir_filter/tdf/tdf.hpp"
#include "dsp/filter/iir_filter/parallel/parallel.hpp"
#include "dsp/filter/ideal_filter/ideal.hpp"

#include <iostream>
#include <limits>
#include <stdexcept>

namespace
{
void require(bool condition, const char* message)
{
    if (!condition) throw std::runtime_error(message);
}

double sectionMagnitude(const std::array<double, 5>& section, double frequency, double sampleRate)
{
    const auto angle = 2.0 * std::numbers::pi * frequency / sampleRate;
    const std::complex<double> numerator {
        section[2] + section[3] * std::cos(angle) + section[4] * std::cos(2.0 * angle),
        -section[3] * std::sin(angle) - section[4] * std::sin(2.0 * angle)
    };
    const std::complex<double> denominator {
        1.0 + section[0] * std::cos(angle) + section[1] * std::cos(2.0 * angle),
        -section[0] * std::sin(angle) - section[1] * std::sin(2.0 * angle)
    };
    return std::abs(numerator / denominator);
}

void testDigitalBellPower()
{
    using zldsp::filter::IvantsovCoeff;
    for (const double sampleRate : { 44100.0, 48000.0, 96000.0, 192000.0 })
        for (const double centre : { 10.0, 1000.0, 16000.0, 22000.0, 23995.0, 24000.0, 24060.0, 30000.0 })
            for (const double q : { 0.025, 0.5, 1.0, 2.0, 4.0, 40.0 })
            {
                const double prototypeQ = q / std::numbers::sqrt2;
                zldsp::filter::BellPowerCache cache {};
                IvantsovCoeff::update2PeakDynamicCache(centre / sampleRate, prototypeQ, cache.data());
                for (const double gain : { -30.0, -18.0, -6.0, 0.0, 6.0, 30.0 })
                {
                    const auto section = IvantsovCoeff::get2Peak(centre / sampleRate, gain, prototypeQ);
                    const auto cached = IvantsovCoeff::get2PeakWithCache(std::pow(10.0, gain / 40.0), cache.data());
                    require(std::abs(section[1]) < 1.0 && (1.0 + section[0] + section[1]) > 0.0
                            && (1.0 - section[0] + section[1]) > 0.0, "Bell poles must remain stable");
                    for (size_t i = 0; i < section.size(); ++i)
                        require(std::abs(section[i] - cached[i]) < 1.0e-9,
                                "Settled and modulated bells must use consistent coefficients");
                    const double frequency = 0.5 * sampleRate;
                    const double targetHz = std::clamp(1.2 * centre, 0.9 * frequency, frequency);
                    const double detuning = (targetHz / centre - centre / targetHz) * prototypeQ;
                    const double stiffness = detuning * detuning;
                    const double amplitude = std::pow(10.0, gain / 20.0);
                    const double expected = 10.0 * std::log10((stiffness + amplitude) / (stiffness + 1.0 / amplitude));
                    const double actual = 20.0 * std::log10(sectionMagnitude(section, frequency, sampleRate));
                    const double denominatorResponse = (1.0 - section[0] + section[1])
                                                     / (1.0 + section[0] + section[1]);
                    const double scaledPower = std::pow(std::numbers::pi, 4) * denominatorResponse * denominatorResponse;
                    require(cache[4] == 0.0 || scaledPower <= cache[4] * 1.00001,
                            "The bell denominator must respect its endpoint stability margin");
                    if (!zldsp::filter::bellNeedsEndpointLimit(cache.data(), cache[3] + cache[2] / amplitude))
                    {
                        require(std::abs(actual - expected) < 0.01, "Bell frequency response at Nyquist");
                    }
                    else
                    {
                        require(std::abs(scaledPower / cache[4] - 1.0) < 1e-5,
                                "An active margin must use the closest admissible denominator");
                        for (std::size_t anchor = 0; anchor < 3; ++anchor)
                        {
                            const double position = std::asin(std::sqrt(cache[5 + anchor])) * sampleRate / std::numbers::pi;
                            const double offset = (position / centre - centre / position) * prototypeQ;
                            const double targetPower = (offset * offset + amplitude) / (offset * offset + 1.0 / amplitude);
                            const double measured = sectionMagnitude(section, position, sampleRate);
                            require(std::abs(10.0 * std::log10(measured * measured / targetPower)) < 0.001,
                                    "Constraining the endpoint must preserve all three interior bell magnitudes");
                        }
                    }
                }
            }
}

void testGrid()
{
    for (const auto sampleRate : { 44100.0, 48000.0, 96000.0 })
    {
        adiq::ResponsePlotGrid<512> grid;
        grid.update(std::log(10.0), std::log(30000.0), sampleRate);
        require(grid.count == 512, "The visible response needs a complete sampling grid");
        const auto upper = std::min(sampleRate * 0.5, 30000.0);
        require(std::abs(grid.frequencies.back() - upper) < 0.01, "The response must end at the visible frequency or Nyquist");
        require(std::abs(grid.positions.back() - std::log(upper / 10.0) / std::log(3000.0)) < 1.0e-6,
            "The response endpoint must retain its true graph position");
        require(sampleRate > 60000.0 || grid.positions.back() < 1.0f,
            "The graph must not stretch a Nyquist-clamped tail to the right edge");
        for (std::size_t point = 1; point < grid.count; ++point)
        {
            require(grid.frequencies[point] > grid.frequencies[point - 1], "Every curve sample must represent a distinct frequency");
            require(grid.positions[point] > grid.positions[point - 1], "Curve x positions must increase");
            require(grid.frequencies[point] <= sampleRate * 0.5, "No digital response may be drawn beyond Nyquist");
        }
        grid.update(std::log(2000.0), std::log(12000.0), sampleRate);
        require(grid.count == 512 && std::abs(grid.positions.back() - 1.0f) < 1.0e-6f,
            "A valid frequency zoom must occupy the entire graph");
        grid.update(std::log(sampleRate), std::log(sampleRate * 2.0), sampleRate);
        require(grid.count == 0, "A view entirely above Nyquist must not invent a response");
    }
}

void testDigitalResponse()
{
    double maximumError = 0.0;
    for (const auto sampleRate : { 44100.0, 48000.0, 96000.0 })
    {
        adiq::ResponsePlotGrid<512> grid;
        grid.update(std::log(10.0), std::log(30000.0), sampleRate);
        for (int shape = 0; shape <= 10; ++shape)
            for (const auto order : { 1u, 2u, 4u, 8u })
                for (const auto frequency : { 20.0, 19170.0, sampleRate * 0.475 })
                    for (const auto quality : { 0.707, 3.04, 40.0 })
                    {
                        const auto type = static_cast<zldsp::filter::FilterType>(shape);
                        const zldsp::filter::FilterParameters parameters {
                            type, order, frequency, shape % 2 == 0 ? 7.01 : -7.01,
                            quality * ((shape == 2 || shape == 4) ? std::numbers::sqrt2 / 2.0 : 1.0)
                        };
                        zldsp::filter::TDF<double, 32> engine;
                        engine.prepare(sampleRate, 1, 1);
                        engine.forceUpdate(parameters);
                        std::array<float, 512> actual {};
                        adiq::ResponsePlotFilter(parameters, sampleRate, adiq::ResponsePlotFilter::Model::Digital)
                            .calculate(grid, actual);
                        for (std::size_t point = 0; point < grid.count; ++point)
                        {
                            auto magnitude = 1.0;
                            const auto frequencyHz = grid.radians[point] * sampleRate / (2.0 * std::numbers::pi);
                            for (std::size_t section = 0; section < engine.getFilterNum(); ++section)
                                magnitude *= sectionMagnitude(engine.getCoeff()[section], frequencyHz, sampleRate);
                            const auto expected = std::clamp(20.0 * std::log10(std::max(1.0e-6, magnitude)), -120.0, 120.0);
                            require(std::isfinite(actual[point]) && std::isfinite(expected), "Every displayed edge response must be finite");
                            const auto error = std::abs(actual[point] - expected);
                            maximumError = std::max(maximumError, error);
                            require(error < 0.002, "Displayed minimum-phase response must match the processing coefficients");
                        }
                    }
    }
    std::cout << "Response plot digital coefficient maximum error: " << maximumError << " dB\n";
}

void testDesignGrid()
{
    for (const auto sampleRate : { 44100.0, 48000.0, 96000.0 })
    {
        adiq::ResponsePlotGrid<512> grid;
        grid.updateDesign(std::log(10.0), std::log(30000.0), sampleRate);
        require(grid.count == 512 && std::abs(grid.frequencies.back() - 30000.0f) < 0.01f,
            "The design graph must reach the full frequency axis independently of Nyquist");
        require(std::abs(grid.positions.back() - 1.0f) < 1.0e-6f,
            "The design-axis endpoint must not stretch or truncate the curve");
        grid.updateDesign(std::log(10.0), std::log(30000.0), sampleRate, std::log(40000.0));
        require(grid.count == 512 && std::abs(grid.frequencies.back() - 40000.0f) < 0.01f,
            "The design graph must permit explicit continuation beyond the node-travel axis");
        require(std::abs(grid.positions.back() - std::log(4000.0) / std::log(3000.0)) < 1.0e-6,
            "Overscan must use the unchanged frequency axis, with positions beyond one");
        for (std::size_t point = 1; point < grid.count; ++point)
            require(grid.positions[point] > grid.positions[point - 1]
                && grid.frequencies[point] > grid.frequencies[point - 1],
                "The design continuation must never fold or freeze above Nyquist");
        grid.updateDesign(std::log(10.0), std::log(30000.0), sampleRate, std::log(20000.0));
        require(grid.count == 0, "Design overscan must not silently shorten the nominal axis");
        grid.updateDesign(std::log(10.0), std::log(30000.0), 0.0);
        require(grid.count == 0, "Invalid design-grid sample rates must be rejected");
    }
}

double designAt(const zldsp::filter::FilterParameters& parameters, double frequency, double sampleRate)
{
    adiq::ResponsePlotGrid<2> grid;
    grid.count = 1;
    grid.frequencies[0] = static_cast<float>(frequency);
    grid.radians[0] = 2.0 * std::numbers::pi * frequency / sampleRate;
    grid.delays[0] = std::polar(1.0, -grid.radians[0]);
    std::array<float, 2> response {};
    adiq::ResponsePlotFilter(parameters, sampleRate, adiq::ResponsePlotFilter::Model::Design).calculate(grid, response);
    return response[0];
}

void testDesignResponse()
{
    for (const auto sampleRate : { 44100.0, 48000.0, 96000.0 })
        for (const auto centre : { 20.0, 1000.0, 20000.0, 30000.0 })
            for (const auto gain : { -6.0, 0.0, 6.0 })
                for (const auto quality : { 0.025, 1.0, 40.0 })
                {
                    const zldsp::filter::FilterParameters parameters { zldsp::filter::kPeak, 2, centre, gain, quality };
                    require(std::abs(designAt(parameters, centre, sampleRate) - gain) < 0.00001,
                        "A bell design must reach its signed gain at its centre, including above Nyquist");
                    for (const auto frequency : { centre * 0.5, centre * 0.8, centre * 1.2, centre * 2.0 })
                    {
                        const auto ratio = frequency / centre;
                        const auto amplitude = std::pow(10.0, gain / 40.0);
                        const auto realSquared = std::pow(1.0 - ratio * ratio, 2.0);
                        const auto prototypeQuality = quality * std::numbers::sqrt2 / 2.0;
                        const auto bandwidthSquared = ratio * ratio / (prototypeQuality * prototypeQuality);
                        const auto expected = 10.0 * std::log10((realSquared + amplitude * amplitude * bandwidthSquared)
                            / (realSquared + bandwidthSquared / (amplitude * amplitude)));
                        require(std::abs(designAt(parameters, frequency, sampleRate) - expected) < 0.00001,
                            "The displayed bell must retain the analytical prototype without a Nyquist fold");
                    }
                }
    adiq::ResponsePlotGrid<512> grid;
    grid.updateDesign(std::log(10.0), std::log(30000.0), 44100.0, std::log(40000.0));
    for (int shape = 0; shape <= 10; ++shape)
        for (const auto order : { 1u, 2u, 4u, 8u, 16u })
            for (const auto gain : { -12.0, 12.0 })
                for (const auto quality : { 0.025, 1.0, 40.0 })
                {
                    const zldsp::filter::FilterParameters parameters {
                        static_cast<zldsp::filter::FilterType>(shape), order, 30000.0, gain, quality
                    };
                    std::array<float, 512> first {}, second {};
                    adiq::ResponsePlotFilter(parameters, 44100.0, adiq::ResponsePlotFilter::Model::Design).calculate(grid, first);
                    adiq::ResponsePlotFilter(parameters, 96000.0, adiq::ResponsePlotFilter::Model::Design).calculate(grid, second);
                    for (std::size_t point = 0; point < grid.count; ++point)
                        require(std::isfinite(first[point]) && first[point] == second[point],
                            "Every design shape must remain finite and independent of processing rate at the upper edge");
                }
    const zldsp::filter::FilterParameters peak { zldsp::filter::kPeak, 2, 30000.0, 6.0, 1.0 };
    const auto endpoint = designAt(peak, 40000.0, 44100.0);
    require(endpoint > 0.0 && endpoint < designAt(peak, 35000.0, 44100.0)
        && designAt(peak, 35000.0, 44100.0) < designAt(peak, 30000.0, 44100.0),
        "Overscan must show the bell falling away naturally after the rightmost node");
    for (const auto model : { adiq::ResponsePlotFilter::Model::Digital, adiq::ResponsePlotFilter::Model::Parallel })
    {
        std::array<float, 512> response {};
        adiq::ResponsePlotFilter(peak, 44100.0, model).calculate(grid, response);
        for (std::size_t point = 0; point < grid.count; ++point)
            if (grid.frequencies[point] > 22050.0f)
                require(std::isnan(response[point]),
                    "Digital models must mark overscan unavailable instead of evaluating folded frequencies");
    }
}

void testFractionalDesignResponse()
{
    for (const auto cutoff : { 20.0, 1000.0, 30000.0 })
        for (const auto slope : { 0.0, 3.5, 6.0, 9.0, 12.0, 17.5, 24.0, 48.0, 96.0 })
            for (const auto quality : { 0.025, 1.0, 40.0 })
                for (const auto highPass : { false, true })
                    for (const auto ratio : { 0.1, 0.5, 1.0, 2.0, 4.0 })
                    {
                        const auto magnitude = adiq::ResponsePlotFilter::fractionalDesignMagnitude(
                            cutoff * ratio, cutoff, slope, quality, highPass);
                        require(std::isfinite(magnitude) && magnitude >= 0.0,
                            "Fractional design responses must remain finite beyond the audible range");
                        if (slope == 0.0) require(magnitude == 1.0, "Zero-slope designs must remain identity");
                        if (slope >= 6.0)
                            require(std::abs(magnitude - adiq::ResponsePlotFilter::fractionalDesignMagnitude(
                                cutoff / ratio, cutoff, slope, quality, !highPass)) < 1.0e-10,
                                "Fractional analog low/high cut prototypes must retain reciprocal frequency symmetry");
                    }
    for (const auto slope : { 6.0, 12.0, 24.0, 48.0, 96.0 })
        require(std::abs(adiq::ResponsePlotFilter::fractionalDesignMagnitude(30000.0, 30000.0, slope, 1.0, false)
            - std::numbers::sqrt2 / 2.0) < 1.0e-8,
            "Neutral integer-order cuts must retain their analytical cutoff magnitude above Nyquist");
    const auto atEdge = adiq::ResponsePlotFilter::fractionalDesignMagnitude(30000.0, 30000.0, 17.5, 1.0, false);
    const auto beyondEdge = adiq::ResponsePlotFilter::fractionalDesignMagnitude(40000.0, 30000.0, 17.5, 1.0, false);
    require(beyondEdge < atEdge, "Fractional design tails must continue attenuating instead of clamping at Nyquist");
}

void testShelfDesignResponse()
{
    for (const auto sampleRate : { 44100.0, 48000.0, 96000.0 })
        for (const auto centre : { 20.0, 1000.0, 20000.0, 30000.0 })
            for (const auto gain : { -12.0, -6.0, 0.0, 6.0, 12.0 })
                for (const auto quality : { 0.025, 0.25, 1.0, 4.0, 40.0 })
                {
                    const auto amplitude = std::pow(10.0, gain / 40.0);
                    const auto prototypeQuality = std::numbers::sqrt2 / 2.0
                        * std::pow(quality, std::log(32.0) / std::log(1600.0));
                    const zldsp::filter::FilterParameters highShelf {
                        zldsp::filter::kHighShelf, 2, centre, gain, quality
                    };
                    auto lowShelf = highShelf;
                    lowShelf.filter_type = zldsp::filter::kLowShelf;
                    auto inverseShelf = highShelf;
                    inverseShelf.gain = -gain;
                    auto previous = designAt(highShelf, centre * 0.01, sampleRate);
                    for (const auto ratio : { 0.02, 0.05, 0.1, 0.2, 0.35, 0.5, 0.7, 1.0, 1.4, 2.0, 4.0, 20.0, 50.0 })
                    {
                        const auto frequencySquared = ratio * ratio;
                        const auto realNumerator = amplitude - amplitude * amplitude * frequencySquared;
                        const auto imaginaryNumerator = amplitude * std::sqrt(amplitude) * ratio / prototypeQuality;
                        const auto realDenominator = amplitude - frequencySquared;
                        const auto imaginaryDenominator = std::sqrt(amplitude) * ratio / prototypeQuality;
                        const auto expected = 10.0 * std::log10(
                            (realNumerator * realNumerator + imaginaryNumerator * imaginaryNumerator)
                            / (realDenominator * realDenominator + imaginaryDenominator * imaginaryDenominator));
                        const auto actual = designAt(highShelf, centre * ratio, sampleRate);
                        require(std::abs(actual - expected) < 0.00002,
                            "Second-order shelf designs must use logarithmic pole damping without a second Q transformation");
                        require(std::abs(actual - designAt(lowShelf, centre / ratio, sampleRate)) < 0.00002,
                            "Low and high shelf designs must retain reciprocal frequency symmetry");
                        require(std::abs(actual + designAt(inverseShelf, centre * ratio, sampleRate)) < 0.00002,
                            "Shelf boosts and cuts must retain reciprocal gain symmetry");
                        if (quality <= 1.0 && gain >= 0.0)
                        {
                            require(actual >= -0.00001 && actual <= gain + 0.00001 && actual >= previous - 0.00001,
                                "Neutral or overdamped high shelves must rise monotonically without an opposite-sign lobe");
                        }
                        previous = actual;
                    }
                    require(std::abs(designAt(highShelf, centre, sampleRate) - gain * 0.5) < 0.00001,
                        "Shelf centre gain must stay at half the signed plateau gain, including above Nyquist");
                }
    std::cout << "Response plot shelf analytical damping and symmetry tests passed\n";
}

void testShelfAudioDamping()
{
    using namespace zldsp::filter;
    constexpr double sampleRate = 192000.0;
    constexpr double centre = 2000.0;
    for (auto type : { kHighShelf, kLowShelf })
        for (double quality : { 0.025, 0.25, 1.0, 4.0, 40.0 })
        {
            std::array<double, 9> cache {};
            FilterDesign::updateCache<IvantsovCoeff>(type, 2, centre, sampleRate, quality, cache.data());
            for (double gain : { -12.0, -6.0, 6.0, 12.0 })
            {
                std::array<std::array<double, 5>, 1> settled {}, modulated {};
                FilterDesign::updateCoeffs<IvantsovCoeff>(type, 2, centre, sampleRate, gain, quality, settled);
                FilterDesign::updateGainLinear<IvantsovCoeff>(type, 2, std::pow(10.0, gain / 40.0),
                                                             cache.data(), modulated);
                const FilterParameters parameters { type, 2, centre, gain, quality };
                for (double ratio : { 0.4, 0.7, 1.0, 1.4, 2.0 })
                {
                    const auto frequency = centre * ratio;
                    const auto expected = designAt(parameters, frequency, sampleRate);
                    const auto measured = 20.0 * std::log10(sectionMagnitude(settled[0], frequency, sampleRate));
                    const auto dynamic = 20.0 * std::log10(sectionMagnitude(modulated[0], frequency, sampleRate));
                    require(std::abs(measured - expected) < 0.02, "Shelf audio damping must follow the displayed response");
                    require(std::abs(measured - dynamic) < 1.0e-8, "Shelf gain modulation must retain its damping");
                }
            }
        }
}

void testShelfPassbandEdge()
{
    using namespace zldsp::filter;
    for (double rate : { 44100.0, 48000.0, 96000.0 })
        for (double centre : {1000.0, 16000.0, 26000.0})
            for (double gain : {-18.0, -6.0, 6.0, 18.0})
                for (auto type : {kLowShelf, kHighShelf})
                {
                    std::array<std::array<double, 5>, 1> section {};
                    FilterDesign::updateCoeffs<IvantsovCoeff>(type, 2, centre, rate, gain, 1.0, section);
                    const FilterParameters params {type, 2, centre, gain, 1.0};
                    for (double frequency : { 0.5 * centre, 0.5 * rate }) {
                        const double actual = 20 * std::log10(sectionMagnitude(section[0], frequency, rate));
                        require(std::abs(actual - designAt(params, frequency, rate)) < 0.0001,
                                "Neutral shelves must preserve the passband shoulder and the upper endpoint");
                    }
                }
}

void testCorrectedAndParallelModels()
{
    for (const auto sampleRate : { 44100.0, 48000.0, 96000.0 })
    {
        adiq::ResponsePlotGrid<512> grid;
        grid.update(std::log(10.0), std::log(30000.0), sampleRate);
        for (const auto shape : { zldsp::filter::kPeak, zldsp::filter::kLowShelf, zldsp::filter::kHighShelf,
                                  zldsp::filter::kLowPass, zldsp::filter::kHighPass })
            for (const auto gain : { -7.01, 7.01 })
            {
                const zldsp::filter::FilterParameters parameters { shape, 2, 19170.0, gain, 3.04 };
                zldsp::filter::Ideal<double, 32> target;
                target.prepare(sampleRate);
                target.forceUpdate(parameters);
                std::array<double, 512> targetMagnitude {};
                target.updateMagnitudeSquare(grid.radians, targetMagnitude);
                std::array<float, 512> idealDisplay {};
                adiq::ResponsePlotFilter(parameters, sampleRate, adiq::ResponsePlotFilter::Model::Ideal)
                    .calculate(grid, idealDisplay);
                zldsp::filter::Parallel<double, 32> parallel;
                parallel.prepare(sampleRate, 1, 1);
                parallel.forceUpdate(parameters);
                std::array<float, 512> parallelDisplay {};
                adiq::ResponsePlotFilter(parameters, sampleRate, adiq::ResponsePlotFilter::Model::Parallel)
                    .calculate(grid, parallelDisplay);
                for (std::size_t point = 0; point < grid.count; ++point)
                {
                    const auto expectedIdeal = std::clamp(10.0 * std::log10(std::max(1.0e-12, targetMagnitude[point])), -120.0, 120.0);
                    require(std::abs(idealDisplay[point] - expectedIdeal) < 0.00002,
                        "Corrected-mode display must retain its analytical target");
                    std::complex<double> response { 1.0, 0.0 };
                    for (std::size_t section = 0; section < parallel.getFilterNum(); ++section)
                    {
                        const auto& coefficients = parallel.getCoeff()[section];
                        const auto delay = std::exp(std::complex<double>(0.0, -grid.radians[point]));
                        response *= (coefficients[2] + coefficients[3] * delay + coefficients[4] * delay * delay)
                            / (1.0 + coefficients[0] * delay + coefficients[1] * delay * delay);
                    }
                    if (parallel.getShouldBeParallel()) response = 1.0 + parallel.getMultiplier() * response;
                    const auto expectedParallel = std::clamp(20.0 * std::log10(std::max(1.0e-6, std::abs(response))), -120.0, 120.0);
                    require(std::abs(parallelDisplay[point] - expectedParallel) < 0.00002,
                        "Parallel band display must include the dry-path sum");
                }
            }
    }
}
}

void runADIQResponsePlotTests()
{
    testDigitalBellPower();
    testGrid();
    testDesignGrid();
    testDesignResponse();
    testShelfDesignResponse();
    testShelfAudioDamping();
    testShelfPassbandEdge();
    testFractionalDesignResponse();
    testDigitalResponse();
    testCorrectedAndParallelModels();
    std::cout << "Response plot audio-valid and full-range design tests passed\n";
}
