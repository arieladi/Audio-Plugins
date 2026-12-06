#include "FractionalSlope.h"
#include "MatchedCutReference.h"
#include "dsp/filter/filter_design/filter_design.hpp"
#include "dsp/filter/iir_filter/coeff/ivantsov_svf_coeff.hpp"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <limits>
#include <numbers>
#include <stdexcept>
#include <string>
#include <vector>

namespace
{
void requireFractional(bool condition, const std::string& message)
{
    if (!condition)
        throw std::runtime_error(message);
}

double decibels(double magnitude)
{
    return 20.0 * std::log10(std::max(1.0e-30, magnitude));
}

std::complex<double> sectionResponse(const std::array<double, 5>& coefficients, double normalizedFrequency)
{
    const auto delay = std::polar(1.0, -2.0 * std::numbers::pi * normalizedFrequency);
    return (coefficients[2] + coefficients[3] * delay + coefficients[4] * delay * delay)
        / (1.0 + coefficients[0] * delay + coefficients[1] * delay * delay);
}

void testMatchedCutPowerAndPhase()
{
    using zldsp::filter::MatchedCutCoeff;
    std::size_t validDesigns = 0;
    std::size_t rejectedDesigns = 0;
    for (const auto sampleRate : { 44100.0, 48000.0, 96000.0, 192000.0, 384000.0 })
        for (const auto cutoff : { 20.0, 250.0, 1000.0, 4000.0, 10000.0, 20000.0 })
            for (const auto quality : { 0.025, 0.3535533905932738, 0.7071067811865476, 1.4142135623730951, 4.0, 25.0 })
                for (const auto zero : { 0.0, 0.5, 1.0 })
                {
                    std::array<double, 5> coefficients {};
                    const auto normalizedCutoff = cutoff / sampleRate;
                    if (!MatchedCutCoeff::lowPass(normalizedCutoff, quality, zero, coefficients))
                    {
                        ++rejectedDesigns;
                        const auto fallback = zldsp::filter::IvantsovCoeff::get2LowPass(normalizedCutoff, quality);
                        for (const auto value : fallback)
                            requireFractional(std::isfinite(value), "Rejected power fit did not retain finite fallback");
                        continue;
                    }
                    ++validDesigns;
                    requireFractional(coefficients[2] > std::abs(coefficients[4])
                                      && coefficients[2] + coefficients[4] > std::abs(coefficients[3]),
                                      "Matched cut numerator is not minimum phase");
                    for (const auto frequency : { 0.0, cutoff * 0.25, cutoff * 0.5, cutoff, sampleRate * 0.5 })
                    {
                        const auto ratioSquared = std::pow(frequency / cutoff, 2.0);
                        const auto expectedPower = (1.0 + zero * zero * ratioSquared)
                            / (std::pow(1.0 - ratioSquared, 2.0) + ratioSquared / (quality * quality));
                        const auto actualPower = std::norm(sectionResponse(coefficients, frequency / sampleRate));
                        if (std::abs(actualPower / expectedPower - 1.0) >= 2.0e-5)
                            std::cerr << "Matched anchor mismatch: rate=" << sampleRate << ", cutoff=" << cutoff
                                      << ", Q=" << quality << ", zero=" << zero << ", frequency=" << frequency
                                      << ", relative=" << actualPower / expectedPower - 1.0 << '\n';
                        requireFractional(std::abs(actualPower / expectedPower - 1.0) < 2.0e-5,
                                          "Matched cut does not satisfy its analytical power anchors");
                    }
                    const auto stateCoefficients = MatchedCutCoeff::toSVF(coefficients);
                    std::array<double, 2> directState {}, variableState {};
                    for (std::size_t sample = 0; sample < 2048; ++sample)
                    {
                        const auto input = sample == 0 ? 0.1 : 0.01 * std::sin(0.317 * static_cast<double>(sample));
                        const auto expected = coefficients[2] * input + directState[0];
                        directState[0] = coefficients[3] * input - coefficients[0] * expected + directState[1];
                        directState[1] = coefficients[4] * input - coefficients[1] * expected;
                        const auto intermediate = stateCoefficients[1]
                            * (input - variableState[0] - stateCoefficients[2] * variableState[1]);
                        const auto actual = stateCoefficients[0] * intermediate
                            + stateCoefficients[3] * variableState[1] + stateCoefficients[4] * variableState[0];
                        variableState[0] += intermediate;
                        variableState[1] = -variableState[1] - stateCoefficients[2] * intermediate;
                        requireFractional(std::isfinite(actual) && std::abs(actual - expected) < 2.0e-9,
                                          "Matched cut SVF and direct realizations differ in magnitude or phase");
                    }
                }
    requireFractional(validDesigns > 100 && rejectedDesigns > 0, "Matched cut test did not exercise design and fallback");
    std::array<double, 5> untouched { 0.0, 0.0, 1.0, 0.0, 0.0 };
    const auto identity = untouched;
    requireFractional(!MatchedCutCoeff::lowPass(0.0, 1.0, 0.0, untouched) && untouched == identity,
                      "Rejected matched cut changes the caller's fallback");
    std::cout << "Matched cut analytical/minimum-phase designs: " << validDesigns
              << ", safe fallbacks: " << rejectedDesigns << '\n';
}

void testMatchedCutSolverEquivalence()
{
    double maximumCoefficientError = 0.0, maximumRelativeResponseError = 0.0, maximumAudioError = 0.0;
    for (const auto rate : { 44100.0, 48000.0, 96000.0, 192000.0, 384000.0 })
        for (std::size_t step = 0; step < 128; ++step)
            for (const auto quality : { 0.025, 0.3535533905932738, 0.5, 0.7071067811865476,
                                        1.0, 1.4142135623730951, 4.0, 25.0 })
                for (const auto zero : { 0.0, 0.5, 1.0 })
                {
                    const auto cutoff = 20.0 * std::pow(rate * 0.475 / 20.0, static_cast<double>(step) / 127.0);
                    std::array<double, 5> expected {}, actual {};
                    const auto expectedValid = adiq_test::PivotedCutReference::lowPass(cutoff / rate, quality, zero, expected);
                    const auto actualValid = zldsp::filter::MatchedCutCoeff::lowPass(cutoff / rate, quality, zero, actual);
                    requireFractional(expectedValid == actualValid, "Fast matched-cut solver changes fallback decisions");
                    if (!expectedValid)
                        continue;
                    for (std::size_t index = 0; index < expected.size(); ++index)
                        maximumCoefficientError = std::max(maximumCoefficientError, std::abs(expected[index] - actual[index]));
                    for (const auto frequency : { 0.0, cutoff * 0.25 / rate, cutoff * 0.5 / rate, cutoff / rate, 0.5 })
                    {
                        const auto reference = sectionResponse(expected, frequency);
                        maximumRelativeResponseError = std::max(maximumRelativeResponseError,
                            std::abs(sectionResponse(actual, frequency) - reference) / (1.0 + std::abs(reference)));
                    }
                    std::array<double, 2> expectedState {}, actualState {};
                    for (std::size_t sample = 0; sample < 256; ++sample)
                    {
                        const auto input = sample == 0 ? 0.1 : 0.01 * std::sin(0.317 * static_cast<double>(sample));
                        const auto expectedOutput = expected[2] * input + expectedState[0];
                        expectedState[0] = expected[3] * input - expected[0] * expectedOutput + expectedState[1];
                        expectedState[1] = expected[4] * input - expected[1] * expectedOutput;
                        const auto actualOutput = actual[2] * input + actualState[0];
                        actualState[0] = actual[3] * input - actual[0] * actualOutput + actualState[1];
                        actualState[1] = actual[4] * input - actual[1] * actualOutput;
                        maximumAudioError = std::max(maximumAudioError, std::abs(actualOutput - expectedOutput));
                    }
                }
    requireFractional(maximumCoefficientError < 1.0e-8, "Fast matched-cut solver changes coefficients near cancellation");
    requireFractional(maximumRelativeResponseError < 3.0e-6, "Fast matched-cut solver changes analytical response");
    requireFractional(maximumAudioError < 1.0e-8, "Fast matched-cut solver changes reference audio");
    std::cout << "Matched-cut pivoted/fast maximum errors: coefficient=" << maximumCoefficientError
              << ", relative response=" << maximumRelativeResponseError << ", audio=" << maximumAudioError << '\n';
}

void testMonotonicCutPowerAndPhase()
{
    using zldsp::filter::MatchedCutCoeff;
    std::size_t accepted = 0, rejected = 0;
    for (const auto rate : { 44100.0, 48000.0, 96000.0, 192000.0, 384000.0 })
        for (std::size_t step = 0; step < 48; ++step)
            for (const auto quality : { 0.025, 0.1, 0.25, 0.3535533905932738, 0.5, 0.7071067811865476 })
                for (const auto zero : { 0.0, 0.5, 1.0 })
                {
                    const auto cutoff = 20.0 * std::pow(rate * 0.499 / 20.0, static_cast<double>(step) / 47.0);
                    const auto normalized = cutoff / rate;
                    std::array<double, 5> coefficients {};
                    if (!MatchedCutCoeff::lowPassMonotonic(normalized, quality, zero, coefficients))
                    {
                        ++rejected;
                        continue;
                    }
                    ++accepted;
                    requireFractional(coefficients[2] > std::abs(coefficients[4])
                                      && coefficients[2] + coefficients[4] > std::abs(coefficients[3]),
                                      "Hermite cut numerator is not minimum phase");
                    for (const auto ratio : { 0.0, 0.25, 0.5, 1.0 })
                    {
                        const auto squared = ratio * ratio;
                        const auto expected = (1.0 + zero * zero * squared)
                            / ((1.0 - squared) * (1.0 - squared) + squared / (quality * quality));
                        const auto actual = std::norm(sectionResponse(coefficients, normalized * ratio));
                        requireFractional(std::abs(actual / expected - 1.0) < 2.0e-5,
                                          "Hermite cut changes its analytical magnitude anchors");
                    }
                    const auto powerDerivative = [](const std::array<double, 3>& polynomial) {
                        const auto sum = polynomial[0] + polynomial[1] + polynomial[2];
                        return -4.0 * (polynomial[0] * polynomial[1] + polynomial[1] * polynomial[2]
                                       + 4.0 * polynomial[0] * polynomial[2]) / (sum * sum);
                    };
                    const auto actualCurvature = powerDerivative({ coefficients[2], coefficients[3], coefficients[4] })
                        - powerDerivative({ 1.0, coefficients[0], coefficients[1] });
                    const auto expectedCurvature = (zero * zero + 2.0 - 1.0 / (quality * quality))
                        / std::pow(std::numbers::pi * normalized, 2.0);
                    requireFractional(std::abs(actualCurvature - expectedCurvature)
                                      / (1.0 + std::abs(expectedCurvature)) < 2.0e-5,
                                      "Hermite cut changes the analytical DC curvature");
                    auto previousPower = 1.0;
                    for (std::size_t frequency = 1; frequency <= 128; ++frequency)
                    {
                        const auto power = std::norm(sectionResponse(coefficients, 0.5 * static_cast<double>(frequency) / 128.0));
                        requireFractional(std::isfinite(power) && power <= previousPower + 1.0e-8,
                                          "Hermite cut introduces an unintended resonance");
                        previousPower = power;
                    }
                    const auto stateCoefficients = MatchedCutCoeff::toSVF(coefficients);
                    std::array<double, 2> directState {}, variableState {};
                    for (std::size_t sample = 0; sample < 512; ++sample)
                    {
                        const auto input = sample == 0 ? 0.1 : 0.01 * std::sin(0.317 * static_cast<double>(sample));
                        const auto expected = coefficients[2] * input + directState[0];
                        directState[0] = coefficients[3] * input - coefficients[0] * expected + directState[1];
                        directState[1] = coefficients[4] * input - coefficients[1] * expected;
                        const auto intermediate = stateCoefficients[1]
                            * (input - variableState[0] - stateCoefficients[2] * variableState[1]);
                        const auto actual = stateCoefficients[0] * intermediate
                            + stateCoefficients[3] * variableState[1] + stateCoefficients[4] * variableState[0];
                        variableState[0] += intermediate;
                        variableState[1] = -variableState[1] - stateCoefficients[2] * intermediate;
                        requireFractional(std::isfinite(actual) && std::abs(actual - expected) < 2.0e-9,
                                          "Hermite direct and SVF realizations differ in magnitude or phase");
                    }
                }
    std::array<double, 5> untouched { 0.0, 0.0, 1.0, 0.0, 0.0 };
    const auto identity = untouched;
    requireFractional(!MatchedCutCoeff::lowPassMonotonic(0.2, 1.0, 0.0, untouched) && untouched == identity,
                      "Hermite fallback changes a resonant prototype or its rejected output");
    requireFractional(accepted > 100 && rejected > 0, "Hermite cut test misses accepted and rejected domains");
    std::cout << "Monotonic Hermite analytical/minimum-phase designs: " << accepted
              << ", safe rejections: " << rejected << '\n';
}

template <typename Generator, zldsp::filter::FilterType type>
void checkPassDesignSpecialization()
{
    for (const auto rate : { 44100.0, 48000.0, 96000.0, 384000.0 })
        for (const auto cutoff : { 200.0, 1000.0, 12000.0 })
            for (const auto quality : { 0.025, 0.3535533905932738, 0.7071067811865476, 1.4142135623730951, 25.0 })
                for (const auto order : { std::size_t { 1 }, std::size_t { 2 }, std::size_t { 4 },
                                          std::size_t { 8 }, std::size_t { 16 } })
                {
                    std::array<std::array<double, 5>, 10> actual {}, expected {};
                    const auto frequency = cutoff / rate;
                    const auto count = zldsp::filter::FilterDesign::updatePassCoeffs<Generator, type>(
                        order, 1, frequency, quality, actual);
                    const auto expectedCount = std::max<std::size_t>(1, order / 2);
                    requireFractional(count == expectedCount, "Pass specialization changes section count");
                    if (order == 1)
                    {
                        if constexpr (type == zldsp::filter::kLowPass)
                            expected[1] = Generator::pack1stOrder(Generator::get1LowPass(frequency));
                        else if constexpr (type == zldsp::filter::kHighPass)
                            expected[1] = Generator::pack1stOrder(Generator::get1HighPass(frequency));
                        else
                            expected[1] = Generator::pack1stOrder(Generator::get1AllPass(frequency));
                    }
                    else
                    {
                        const auto sectionCount = order / 2;
                        const auto angleStep = std::numbers::pi / static_cast<double>(sectionCount) / 4.0;
                        const auto scale = std::pow(std::numbers::sqrt2 * quality, 1.0 / static_cast<double>(sectionCount));
                        const auto rescaleBase = std::log10(std::numbers::sqrt2 * quality)
                            / std::pow(static_cast<double>(order), 1.5) * 12.0;
                        for (std::size_t section = 0; section < sectionCount; ++section)
                        {
                            const auto angle = angleStep * static_cast<double>(2 * section + 1);
                            auto sectionQ = 0.5 / std::cos(angle);
                            if constexpr (type == zldsp::filter::kAllPass)
                                sectionQ *= scale * std::pow(2.0,
                                    (static_cast<double>(section) - static_cast<double>(sectionCount) / 2.0 + 0.5) * rescaleBase);
                            else
                                sectionQ *= section + 1 == sectionCount ? std::numbers::sqrt2 * quality : 1.0;
                            if constexpr (type == zldsp::filter::kLowPass)
                                expected[section + 1] = Generator::get2LowPass(frequency, sectionQ);
                            else if constexpr (type == zldsp::filter::kHighPass)
                                expected[section + 1] = Generator::get2HighPass(frequency, sectionQ);
                            else
                                expected[section + 1] = Generator::get2AllPass(frequency, sectionQ);
                        }
                    }
                    for (std::size_t section = 0; section < actual.size(); ++section)
                        for (std::size_t coefficient = 0; coefficient < actual[section].size(); ++coefficient)
                            requireFractional(std::abs(actual[section][coefficient] - expected[section][coefficient]) < 1.0e-10,
                                              "Pass specialization changes the prior section equations or writes outside its span");
                }
}

void testSecondOrderHighPass()
{
    using namespace zldsp::filter;
    for (const double rate : {22050.0, 44100.0, 48000.0, 96000.0, 384000.0})
        for (const double cutoff : {10.0, 200.0, 10000.0, 20000.0, 30000.0})
            for (const double displayedQ : {0.025, 0.5, 1.0, 2.0, 8.0, 20.0, 40.0}) {
                std::array<std::array<double, 5>, 1> direct{}, variable{};
                const double quality = displayedQ / std::numbers::sqrt2;
                FilterDesign::updateCoeffs<IvantsovCoeff>(kHighPass, 2, cutoff, rate, 0.0, quality, direct);
                FilterDesign::updateCoeffs<IvantsovSVFCoeff>(kHighPass, 2, cutoff, rate, 0.0, quality, variable);
                const auto& d = direct[0];
                const auto& v = variable[0];
                requireFractional(std::abs(d[1]) < 1.0 && std::abs(d[0]) < 1.0 + d[1],
                                  "Low-cut poles must stay inside the unit circle");
                requireFractional(std::abs(d[2] + d[3] + d[4]) < 1.e-13, "Low cut must reject DC");
                if (displayedQ == 1.0 && cutoff < rate * 0.34)
                    requireFractional(std::abs(std::abs(sectionResponse(d, cutoff / rate)) - quality) < 1.e-7,
                                      "The half-power corner must follow its frequency control");
                double s1{}, s2{}, v1{}, v2{};
                for (int i = 0; i < 512; ++i) {
                    const double input = i == 0 ? 0.5 : 0.02 * std::sin(i * 0.31);
                    const double output = d[2] * input + s1;
                    s1 = d[3] * input - d[0] * output + s2;
                    s2 = d[4] * input - d[1] * output;
                    const double step = v[1] * (input - v1 - v[2] * v2);
                    const double other = v[0] * step + v[3] * v2 + v[4] * v1;
                    v1 += step;
                    v2 = -v2 - v[2] * step;
                    requireFractional(std::isfinite(other) && std::abs(output - other) < 1.e-8,
                                      "Direct and state-variable low cuts must have the same impulse response");
                }
            }
}

void testPassDesignSpecialization()
{
    checkPassDesignSpecialization<zldsp::filter::IvantsovCoeff, zldsp::filter::kLowPass>();
    checkPassDesignSpecialization<zldsp::filter::IvantsovCoeff, zldsp::filter::kHighPass>();
    checkPassDesignSpecialization<zldsp::filter::IvantsovCoeff, zldsp::filter::kAllPass>();
    checkPassDesignSpecialization<zldsp::filter::IvantsovSVFCoeff, zldsp::filter::kLowPass>();
    checkPassDesignSpecialization<zldsp::filter::IvantsovSVFCoeff, zldsp::filter::kHighPass>();
    checkPassDesignSpecialization<zldsp::filter::IvantsovSVFCoeff, zldsp::filter::kAllPass>();
}

void testShallowMath()
{
    double maximumPackingError = 0.0;
    for (const auto sampleRate : { 44100.0, 48000.0, 96000.0, 192000.0, 384000.0 })
        for (const auto cutoff : { 20.0, 1000.0, 1023.0, 1025.0, 4000.0, 10000.0, 20000.0 })
        {
            for (const auto slope : { 0.01, 1.5, 3.0, 4.5, 5.9 })
                for (const auto highPass : { false, true })
                {
                    const auto design = ADIQFractionalSlope::design(sampleRate, cutoff, slope, 1.0, highPass);
                    const auto shelfCount = highPass
                        ? std::max<std::size_t>(4, 2 * static_cast<std::size_t>(std::ceil(std::log2(cutoff) / 5.0)))
                        : std::size_t { 4 };
                    requireFractional(design.count == shelfCount / 2,
                                      "Shallow cut does not cover its finite frequency range");
                    const auto gainDb = -2.5 * slope;
                    const auto midpointRatio = std::pow(10.0, gainDb / 40.0);
                    for (const auto frequency : { 0.0, 20.0, cutoff, sampleRate * 0.5 })
                    {
                        std::complex<double> expected { 1.0, 0.0 };
                        for (std::size_t shelf = 0; shelf < shelfCount; ++shelf)
                        {
                            const auto offset = 2.5 * static_cast<double>(shelf);
                            const auto center = highPass ? cutoff * std::exp2(-offset) * midpointRatio
                                                        : cutoff * std::exp2(offset) / midpointRatio;
                            const auto coefficients = highPass
                                ? zldsp::filter::IvantsovCoeff::get1LowShelf(center / sampleRate, gainDb)
                                : zldsp::filter::IvantsovCoeff::get1HighShelf(center / sampleRate, gainDb);
                            const auto delay = std::polar(1.0, -2.0 * std::numbers::pi * frequency / sampleRate);
                            expected *= (coefficients[1] + coefficients[2] * delay) / (1.0 + coefficients[0] * delay);
                        }
                        const auto actual = ADIQFractionalSlope::response(design, frequency);
                        maximumPackingError = std::max(maximumPackingError, std::abs(actual - expected));
                        if (std::abs(actual - expected) >= 1.0e-6)
                            std::cerr << "Shallow packing mismatch: rate=" << sampleRate << ", cutoff=" << cutoff
                                      << ", slope=" << slope << ", highPass=" << highPass << ", frequency=" << frequency
                                      << ", actual=" << actual << ", expected=" << expected
                                      << ", error=" << std::abs(actual - expected) << '\n';
                        requireFractional(std::abs(actual - expected) < 1.0e-6,
                                          "Shallow shelf packing changes analytical gain or phase");
                    }
                }
        }
    std::cout << "Shallow packed-section maximum complex error: " << maximumPackingError << '\n';
}

void testCutDesignBoundaryAutomation()
{
    for (const auto sampleRate : { 48000.0, 384000.0 })
    {
        std::array<double, 2> state {};
        std::size_t matched = 0, fallback = 0;
        for (std::size_t sample = 0; sample < 16384; ++sample)
        {
            const auto position = static_cast<double>(sample) / 16383.0;
            const auto frequency = 0.15 + 0.30 * std::pow(std::sin(std::numbers::pi * position), 2.0);
            std::array<double, 5> coefficients {};
            if (zldsp::filter::MatchedCutCoeff::lowPass(frequency, 0.3535533905932738, 0.0, coefficients))
                ++matched;
            else
            {
                ++fallback;
                coefficients = zldsp::filter::IvantsovCoeff::get2LowPassLegacy(frequency, 0.3535533905932738);
            }
            const auto input = 0.02 * std::sin(2.0 * std::numbers::pi * 997.0 * static_cast<double>(sample) / sampleRate);
            const auto output = coefficients[2] * input + state[0];
            state[0] = coefficients[3] * input - coefficients[0] * output + state[1];
            state[1] = coefficients[4] * input - coefficients[1] * output;
            requireFractional(std::isfinite(output) && std::abs(output) < 0.25,
                              "Matched-cut fallback boundary destabilizes parameter automation");
        }
        requireFractional(matched > 0 && fallback > 0, "Automation did not cross matched-cut fallback boundary");

        ADIQFractionalSlope shallow;
        shallow.prepare(sampleRate);
        for (int block = 0; block < 64; ++block)
        {
            std::array<double, 257> audio {};
            for (std::size_t sample = 0; sample < audio.size(); ++sample)
                audio[sample] = 0.02 * std::sin(2.0 * std::numbers::pi * 97.0
                    * (257.0 * block + static_cast<double>(sample)) / sampleRate);
            shallow.set(ADIQFractionalSlope::design(sampleRate, block % 2 == 0 ? 1000.0 : 1050.0,
                                                   3.0, 1.0, true));
            auto* pointer = audio.data();
            shallow.process({ &pointer, 1 }, audio.size());
            for (const auto value : audio)
                requireFractional(std::isfinite(value) && std::abs(value) < 0.25,
                                  "Shallow shelf-count transition destabilizes coefficient automation");
        }
    }
}

void testIntegerCutMath()
{
    double maximumError = 0.0;
    for (const auto sampleRate : { 44100.0, 48000.0, 96000.0 })
        for (const auto slope : { 6.0, 12.0, 18.0, 24.0, 30.0, 48.0, 96.0 })
            for (const auto highPass : { false, true })
            {
                const auto design = ADIQFractionalSlope::design(sampleRate, 250.0, slope,
                                                                1.0, highPass);
                requireFractional(design.count <= ADIQFractionalSlope::maximumSections,
                                  "Fractional cut exceeds bounded section count");
                for (const auto ratio : { 0.25, 0.5, 1.0, 2.0, 4.0 })
                {
                    const auto analogRatio = highPass ? 1.0 / ratio : ratio;
                    const auto expected = 1.0 / std::sqrt(1.0 + std::pow(analogRatio, slope / 3.0));
                    const auto actual = ADIQFractionalSlope::magnitude(design, 250.0 * ratio);
                    const auto error = std::abs(decibels(actual) - decibels(expected));
                    maximumError = std::max(maximumError, error);
                    requireFractional(error < 0.2, "Integer cut disagrees with analytical Butterworth magnitude");
                }
            }
    std::cout << "Fractional integer-cut maximum analytical error: " << maximumError << " dB\n";
}

void testFractionalAnalyticalSections()
{
    double maximumError = 0.0;
    for (const auto sampleRate : { 44100.0, 48000.0, 96000.0 })
        for (const auto slope : { 7.5, 9.0, 10.5, 15.0, 21.0, 33.0, 63.0, 93.0 })
            for (const auto highPass : { false, true })
            {
                const auto order = slope / 6.0;
                const auto degree = static_cast<int>(std::ceil(order));
                const auto design = ADIQFractionalSlope::design(sampleRate, 250.0, slope,
                                                                1.0, highPass);
                std::complex<double> cutoffDenominator { 1.0, 0.0 };
                for (int pole = 0; pole < degree / 2; ++pole)
                {
                    const auto angle = std::numbers::pi * static_cast<double>(pole * 2 + 1) / (2.0 * order);
                    cutoffDenominator *= std::complex<double> { 0.0, 2.0 * std::sin(angle) };
                }
                if (degree % 2 != 0)
                    cutoffDenominator *= std::complex<double> { 1.0, 1.0 };
                const auto zero = std::sqrt(std::max(0.0, std::norm(cutoffDenominator) * 0.5 - 1.0));
                for (const auto ratio : { 0.25, 0.5, 1.0, 2.0, 4.0 })
                {
                    const std::complex<double> argument { 0.0, ratio };
                    std::complex<double> denominator { 1.0, 0.0 };
                    for (int pole = 0; pole < degree / 2; ++pole)
                    {
                        const auto angle = std::numbers::pi * static_cast<double>(pole * 2 + 1) / (2.0 * order);
                        denominator *= argument * argument + 2.0 * std::sin(angle) * argument + 1.0;
                    }
                    if (degree % 2 != 0)
                        denominator *= argument + 1.0;
                    const auto numerator = highPass ? std::pow(argument, degree - 1) * (argument + zero)
                                                    : 1.0 + zero * argument;
                    const auto expected = std::abs(numerator / denominator);
                    const auto actual = ADIQFractionalSlope::magnitude(design, ratio * 250.0);
                    const auto error = std::abs(decibels(expected) - decibels(actual));
                    maximumError = std::max(maximumError, error);
                    requireFractional(error < 0.2, "Fractional cut disagrees with analytical pole/zero response");
                }
            }
    std::cout << "Fractional noninteger-cut maximum analytical error: " << maximumError << " dB\n";
}

std::vector<double> renderFractional(double rate, double slope, bool highPass, int blockSize)
{
    ADIQFractionalSlope filter;
    filter.prepare(rate);
    filter.set(ADIQFractionalSlope::design(rate, 1100.0, slope, 1.0, highPass), true);
    std::vector<double> output(16384);
    for (std::size_t sample = 0; sample < output.size(); ++sample)
        output[sample] = 0.1 * std::sin(2.0 * std::numbers::pi * 735.0 * static_cast<double>(sample) / rate)
            + (sample == 0 ? 0.1 : 0.0);
    for (std::size_t offset = 0; offset < output.size(); offset += static_cast<std::size_t>(blockSize))
    {
        auto* pointer = output.data() + offset;
        filter.process({ &pointer, 1 }, std::min(output.size() - offset, static_cast<std::size_t>(blockSize)));
    }
    return output;
}

void testFractionalBlockInvariance()
{
    for (const auto sampleRate : { 44100.0, 48000.0, 96000.0 })
        for (const auto slope : { 0.0, 1.5, 3.0, 4.5, 7.5, 15.0, 21.0, 33.5, 95.5 })
            for (const auto highPass : { false, true })
            {
                const auto expected = renderFractional(sampleRate, slope, highPass, 128);
                for (const auto blockSize : { 256, 512, 1024, 2048, 4096 })
                {
                    const auto actual = renderFractional(sampleRate, slope, highPass, blockSize);
                    for (std::size_t sample = 0; sample < actual.size(); ++sample)
                        requireFractional(std::isfinite(actual[sample])
                                          && std::abs(actual[sample] - expected[sample]) < 1.0e-12,
                                          "Fractional cut changes with callback size");
                }
            }
}

void testCutResonanceConvention()
{
    for (const auto sampleRate : { 44100.0, 48000.0, 96000.0 })
        for (const auto slope : { 7.5, 9.0, 10.5, 12.0, 15.0, 24.0, 48.0 })
            for (const auto resonance : { 0.5, 0.7071067811865476, 1.0, 2.0, 4.0 })
                for (const auto highPass : { false, true })
                {
                    const auto order = slope / 6.0;
                    auto expected = resonance / std::numbers::sqrt2;
                    if (order < 2.0)
                    {
                        const auto damping = 2.0 * std::sin(std::numbers::pi / (2.0 * order));
                        const auto zero = std::sqrt(damping * damping * 0.5 - 1.0);
                        const auto effectiveResonance = 1.0 + (resonance - 1.0) * (order - 1.0);
                        expected = std::sqrt(effectiveResonance * effectiveResonance + zero * zero) / damping;
                    }
                    const auto design = ADIQFractionalSlope::design(sampleRate, 500.0, slope, resonance, highPass);
                    const auto actual = ADIQFractionalSlope::magnitude(design, 500.0);
                    requireFractional(std::abs(decibels(actual) - decibels(expected)) < 0.2,
                                      "Cut Q convention disagrees with its analytical cutoff gain");
                }
}

void testCutPassbandAndResonantPair()
{
    for (const auto sampleRate : { 44100.0, 48000.0, 96000.0 })
        for (const auto slope : { 7.5, 9.0, 10.5, 15.0, 21.0, 24.0, 33.0, 48.0 })
        {
            const auto lowPass = ADIQFractionalSlope::design(sampleRate, 500.0, slope, 1.0, false);
            const auto highPass = ADIQFractionalSlope::design(sampleRate, 500.0, slope, 1.0, true);
            requireFractional(std::abs(ADIQFractionalSlope::magnitude(lowPass, 0.0) - 1.0) < 1.0e-9,
                              "Fractional low-pass changed its DC passband gain");
            requireFractional(std::abs(decibels(ADIQFractionalSlope::magnitude(highPass, sampleRate * 0.5))) < 0.02,
                              "Fractional high-pass changed its Nyquist passband gain");
        }
    for (const auto resonance : { 0.5, 0.7071067811865476, 2.0, 4.0, 40.0 })
        for (const auto highPass : { false, true })
        {
            const auto design = ADIQFractionalSlope::design(48000.0, 250.0, 24.0, resonance, highPass);
            for (const auto ratio : { 0.25, 0.5, 1.0, 2.0, 4.0 })
            {
                const std::complex<double> argument { 0.0, ratio };
                const auto firstDamping = 2.0 * std::sin(std::numbers::pi / 8.0) / resonance;
                const auto secondDamping = 2.0 * std::sin(3.0 * std::numbers::pi / 8.0);
                const auto denominator = (argument * argument + firstDamping * argument + 1.0)
                    * (argument * argument + secondDamping * argument + 1.0);
                const auto numerator = highPass ? std::pow(argument, 4) : std::complex<double> { 1.0, 0.0 };
                const auto expected = std::abs(numerator / denominator);
                const auto actual = ADIQFractionalSlope::magnitude(design, 250.0 * ratio);
                requireFractional(std::abs(decibels(actual) - decibels(expected)) < 0.2,
                                  "High-order cut Q is not confined to its resonant pole pair");
            }
        }
}

void testFractionalAutomation()
{
    for (const auto sampleRate : { 44100.0, 48000.0, 96000.0 })
        for (const auto highPass : { false, true })
        {
            ADIQFractionalSlope filter;
            filter.prepare(sampleRate);
            std::array<double, 257> left {};
            std::array<double, 257> right {};
            std::array<double*, 2> pointers { left.data(), right.data() };
            std::size_t absoluteSample = 0;
            for (int step = 0; step < 384; ++step)
            {
                const auto slope = std::fmod(static_cast<double>(step) * 0.75, 96.0);
                filter.set(ADIQFractionalSlope::design(sampleRate, 300.0 + 15.0 * step,
                                                       slope, 1.0, highPass));
                for (std::size_t sample = 0; sample < left.size(); ++sample, ++absoluteSample)
                {
                    left[sample] = 0.02 * std::sin(2.0 * std::numbers::pi * 997.0
                                                 * static_cast<double>(absoluteSample) / sampleRate);
                    right[sample] = -left[sample];
                }
                filter.process(pointers, left.size());
                for (std::size_t sample = 0; sample < left.size(); ++sample)
                    requireFractional(std::isfinite(left[sample]) && std::isfinite(right[sample])
                                      && std::abs(left[sample]) < 1.0
                                      && std::abs(left[sample] + right[sample]) < 1.0e-10,
                                      "Fractional automation is unstable or breaks channel symmetry");
            }
        }
}

void testFractionalEdgeCases()
{
    for (const auto sampleRate : { 44100.0, 48000.0, 96000.0 })
        for (const auto cutoff : { 5.0, 20.0, 1000.0, 20000.0, 160000.0 })
            for (const auto slope : { 0.0, 0.01, 3.0, 5.99, 6.0, 6.01, 11.99, 12.0, 12.01, 95.99, 96.0 })
                for (const auto resonance : { 0.025, 1.0, 4.0, 25.0, 40.0 })
                    for (const auto highPass : { false, true })
                    {
                        const auto design = ADIQFractionalSlope::design(sampleRate, cutoff, slope, resonance, highPass);
                        for (std::size_t section = 0; section < design.count; ++section)
                        {
                            const auto& coefficients = design.sections[section];
                            for (const auto coefficient : coefficients)
                                requireFractional(std::isfinite(coefficient), "Fractional coefficient is not finite");
                            requireFractional(std::abs(coefficients[1]) < 1.0
                                              && coefficients[0] < 1.0 + coefficients[1]
                                              && -coefficients[0] < 1.0 + coefficients[1],
                                              "Fractional section has a nonstable denominator");
                        }
                        for (const auto frequency : { 20.0, 1000.0, 16000.0 })
                            requireFractional(std::isfinite(ADIQFractionalSlope::magnitude(design, frequency)),
                                              "Fractional response is not finite");
                    }
}

void testFractionalWarmBypass()
{
    ADIQFractionalSlope reference;
    ADIQFractionalSlope candidate;
    reference.prepare(48000.0);
    candidate.prepare(48000.0);
    const auto initial = ADIQFractionalSlope::design(48000.0, 900.0, 15.0, 2.0, true);
    reference.set(initial, true);
    candidate.set(initial, true);
    for (int block = 0; block < 40; ++block)
    {
        if (block == 12)
        {
            const auto changed = ADIQFractionalSlope::design(48000.0, 1400.0, 21.0, 1.5, true);
            reference.set(changed);
            candidate.set(changed);
        }
        const auto bypass = block >= 8 && block < 28;
        std::array<double, 256> input {};
        for (std::size_t sample = 0; sample < input.size(); ++sample)
            input[sample] = 0.1 * std::sin(2.0 * std::numbers::pi * 997.0
                * (static_cast<double>(block) * 256.0 + static_cast<double>(sample)) / 48000.0);
        auto expected = input;
        auto actual = input;
        auto* expectedPointer = expected.data();
        auto* actualPointer = actual.data();
        reference.process({ &expectedPointer, 1 }, expected.size());
        candidate.process({ &actualPointer, 1 }, actual.size(), bypass);
        for (std::size_t sample = 0; sample < input.size(); ++sample)
            requireFractional(std::abs(actual[sample] - (bypass ? input[sample] : expected[sample])) < 1.0e-12,
                              "Fractional bypass changes dry audio or restores stale filter history");
    }
}
}

void runADIQFractionalSlopeTests()
{
    testMatchedCutPowerAndPhase();
    testMatchedCutSolverEquivalence();
    testMonotonicCutPowerAndPhase();
    testPassDesignSpecialization();
    testSecondOrderHighPass();
    testShallowMath();
    testCutDesignBoundaryAutomation();
    testIntegerCutMath();
    testFractionalAnalyticalSections();
    testFractionalBlockInvariance();
    testCutResonanceConvention();
    testCutPassbandAndResonantPair();
    testFractionalAutomation();
    testFractionalEdgeCases();
    testFractionalWarmBypass();
    std::cout << "ADI-Q fractional-slope checks passed\n";
}

#if defined(ADI_Q_FRACTIONAL_TEST_MAIN)
int main()
{
    try
    {
        runADIQFractionalSlopeTests();
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
#endif
