#pragma once

#include "FastMath.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

#if defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2) || defined(__SSE2__)
#include <xmmintrin.h>
#define STILL_TEST_FAST_MATH_MXCSR 1
#else
#define STILL_TEST_FAST_MATH_MXCSR 0
#endif

namespace stillTests
{
struct FastMathResults
{
    std::size_t stableValues = 0;
    std::size_t complexValues = 0;
    std::size_t phaseValues = 0;
    std::array<std::uint32_t, 2> maximumStableUlps {};
    std::array<double, 2> maximumStableRelativeError {};
    double maximumComplexRelativeError = 0.0;
    double maximumComplexRelativeL2 = 0.0;
    double maximumPhaseAbsoluteError = 0.0;
    double maximumPhaseGainRelativeError = 0.0;
};

inline FastMathResults checkFastMath()
{
    const auto requireMath = [](bool passed, const char* message)
    {
        if (!passed) throw std::runtime_error(message);
    };
    const auto orderedBits = [](float value)
    {
        std::uint32_t bits = 0;
        std::memcpy(&bits, &value, sizeof(bits));
        return (bits & 0x80000000u) != 0 ? ~bits : bits | 0x80000000u;
    };
    const auto sameFloat = [&](float actual, float expected)
    {
        return std::isnan(expected) ? std::isnan(actual) : orderedBits(actual) == orderedBits(expected);
    };
    struct FloatingMode
    {
#if STILL_TEST_FAST_MATH_MXCSR
        unsigned int previous = _mm_getcsr();
        ~FloatingMode() { _mm_setcsr(previous); }
        void set(bool flush) const { _mm_setcsr(flush ? previous | 0x8040u : previous & ~0x8040u); }
#else
        void set(bool) const {}
#endif
    } mode;
    FastMathResults results;
    bool flushingDenormals = false;
    const auto stable = [&](const std::vector<float>& input, bool exponential, bool exact)
    {
        std::vector<float> actual(input.size() + 8, 12345.5f);
        std::copy(input.begin(), input.end(), actual.begin() + 1);
        if (exponential) still::fastMath::expm1(actual.data() + 1, static_cast<int>(input.size()));
        else still::fastMath::log1p(actual.data() + 1, static_cast<int>(input.size()));
        for (std::size_t index = 0; index < input.size(); ++index)
        {
            const auto expected = exponential ? std::expm1(input[index]) : std::log1p(input[index]);
            const auto observed = actual[index + 1];
            if (exact || !std::isfinite(expected) || expected == 0.0f)
            {
                if (!sameFloat(observed, expected))
                    throw std::runtime_error(std::string("Fast stable-function scalar fallback or signed zero differs: operation=")
                        + (exponential ? "expm1" : "log1p") + ", FTZ=" + std::to_string(flushingDenormals)
                        + ", index=" + std::to_string(index) + ", input=" + std::to_string(input[index])
                        + ", inputOrderedBits=" + std::to_string(orderedBits(input[index]))
                        + ", expectedOrderedBits=" + std::to_string(orderedBits(expected))
                        + ", actualOrderedBits=" + std::to_string(orderedBits(observed)));
            }
            else
            {
                requireMath(std::isfinite(observed), "Fast stable function produced nonfinite output for a finite reference.");
                const auto difference = std::abs(static_cast<double>(observed) - expected);
                const auto reference = std::abs(static_cast<double>(expected));
                requireMath(difference <= 3.0e-6 * reference + 1.0e-36,
                            "Fast stable function exceeds the accepted relative/near-zero numerical bound.");
                const auto operation = exponential ? 1u : 0u;
                results.maximumStableRelativeError[operation] = std::max(results.maximumStableRelativeError[operation], difference / reference);
                const auto actualBits = orderedBits(observed);
                const auto expectedBits = orderedBits(expected);
                results.maximumStableUlps[operation] = std::max(results.maximumStableUlps[operation],
                    actualBits > expectedBits ? actualBits - expectedBits : expectedBits - actualBits);
            }
        }
        requireMath(actual.front() == 12345.5f
                    && std::all_of(actual.begin() + 1 + input.size(), actual.end(), [](float value) { return value == 12345.5f; }),
                    "Fast stable function overwrote a leading/trailing sentinel.");
        results.stableValues += input.size();
    };
    const auto complex = [&](const std::vector<std::complex<float>>& input, bool exact)
    {
        const std::complex<float> sentinel { 12345.5f, -6789.0f };
        std::vector<std::complex<float>> actual(input.size() + 8, sentinel);
        std::copy(input.begin(), input.end(), actual.begin() + 1);
        still::fastMath::complexExp(actual.data() + 1, static_cast<int>(input.size()));
        double differenceEnergy = 0.0, referenceEnergy = 0.0;
        for (std::size_t index = 0; index < input.size(); ++index)
        {
            const auto expected = std::exp(input[index]);
            const auto observed = actual[index + 1];
            if (exact || !std::isfinite(expected.real()) || !std::isfinite(expected.imag()))
                requireMath(sameFloat(observed.real(), expected.real()) && sameFloat(observed.imag(), expected.imag()),
                            "Fast complex-exp exceptional scalar fallback differs from standard math.");
            else
            {
                requireMath(std::isfinite(observed.real()) && std::isfinite(observed.imag()),
                            "Fast complex exp produced nonfinite output for a finite reference.");
                const auto realDifference = static_cast<double>(observed.real()) - expected.real();
                const auto imaginaryDifference = static_cast<double>(observed.imag()) - expected.imag();
                const auto difference = realDifference * realDifference + imaginaryDifference * imaginaryDifference;
                const auto reference = static_cast<double>(expected.real()) * expected.real()
                    + static_cast<double>(expected.imag()) * expected.imag();
                differenceEnergy += difference;
                referenceEnergy += reference;
                if (reference > 0.0)
                {
                    const auto relative = std::sqrt(difference / reference);
                    requireMath(relative <= 2.0e-6, "Fast complex exp exceeds the accepted pointwise relative bound.");
                    results.maximumComplexRelativeError = std::max(results.maximumComplexRelativeError, relative);
                }
                else requireMath(difference == 0.0, "Fast complex-exp scalar underflow differs from standard math.");
            }
        }
        const auto relativeL2 = referenceEnergy > 0.0 ? std::sqrt(differenceEnergy / referenceEnergy) : 0.0;
        requireMath(relativeL2 <= 1.0e-6, "Fast complex exp exceeds the accepted relative-L2 bound.");
        results.maximumComplexRelativeL2 = std::max(results.maximumComplexRelativeL2, relativeL2);
        requireMath(actual.front() == sentinel
                    && std::all_of(actual.begin() + 1 + input.size(), actual.end(), [&](auto value) { return value == sentinel; }),
                    "Fast complex exp overwrote a leading/trailing sentinel.");
        results.complexValues += input.size();
    };
    const auto phase = [&](const std::vector<float>& input, float effectiveMix, float responseTrim, bool exact)
    {
        const std::complex<float> sentinel { 12345.5f, -6789.0f };
        std::vector<float> source(input.size() + 8, 12345.5f);
        std::copy(input.begin(), input.end(), source.begin() + 1);
        const auto originalSource = source;
        std::vector<std::complex<float>> actual(input.size() + 8, sentinel);
        still::fastMath::phaseLogMask(source.data() + 1, actual.data() + 1, static_cast<int>(input.size()), effectiveMix, responseTrim);
        const auto scale = effectiveMix * responseTrim;
        const auto dry = 1.0f - effectiveMix;
        for (std::size_t index = 0; index < input.size(); ++index)
        {
            const auto mixed = scale * std::exp(input[index]) + dry;
            const auto expected = std::log(std::max(1.0e-12f, mixed));
            const auto observed = actual[index + 1].real();
            requireMath(actual[index + 1].imag() == 0.0f, "Fast phase-log mask must return a real logarithmic response.");
            if (exact || !std::isfinite(expected))
                requireMath(sameFloat(observed, expected), "Fast phase-log-mask scalar fallback differs from standard math.");
            else
            {
                requireMath(std::isfinite(observed), "Fast phase-log mask produced nonfinite output for a finite reference.");
                const auto absolute = std::abs(static_cast<double>(observed) - expected);
                const auto gainRelative = std::abs(std::expm1(static_cast<double>(observed) - expected));
                results.maximumPhaseAbsoluteError = std::max(results.maximumPhaseAbsoluteError, absolute);
                results.maximumPhaseGainRelativeError = std::max(results.maximumPhaseGainRelativeError, gainRelative);
                requireMath(absolute <= 3.0e-6 && gainRelative <= 3.1e-6,
                            "Fast phase-log mask exceeds the accepted logarithmic/response-gain numerical bounds.");
            }
        }
        requireMath(std::memcmp(source.data(), originalSource.data(), source.size() * sizeof(float)) == 0,
                    "Fast phase-log mask modified its read-only input.");
        requireMath(actual.front() == sentinel
                    && std::all_of(actual.begin() + 1 + input.size(), actual.end(), [&](auto value) { return value == sentinel; }),
                    "Fast phase-log mask overwrote a leading/trailing sentinel.");
        results.phaseValues += input.size();
    };
    const auto infinity = std::numeric_limits<float>::infinity();
    const auto nan = std::numeric_limits<float>::quiet_NaN();
    for (const auto flush : { false, true })
    {
        mode.set(flush);
        flushingDenormals = flush;
        std::vector<float> logarithmic, exponential;
        for (int index = 0; index < 65539; ++index)
        {
            logarithmic.push_back(static_cast<float>(std::pow(10.0, -45.0 + 75.0 * index / 65538.0)));
            exponential.push_back(-80.0f + 160.0f * static_cast<float>(index) / 65538.0f);
        }
        stable(logarithmic, false, false);
        stable(exponential, true, false);
        for (const auto exponentialOperation : { false, true })
        {
            std::vector<float> anchors;
            for (const auto value : { -0.0f, 0.0f, std::numeric_limits<float>::denorm_min(), 1.0e-38f, 1.0e-20f,
                                      1.0e-7f, 0.125f, 0.5f, -0.125f, -0.5f, -1.0f, 80.0f, -80.0f, 1.0e30f })
                for (const auto direction : { -infinity, value, infinity })
                    for (int lane = 0; lane < 4; ++lane) anchors.push_back(std::nextafter(value, direction));
            stable(anchors, exponentialOperation, false);
            for (const auto exceptional : { nan, infinity, -infinity, exponentialOperation ? 81.0f : -0.1f,
                                            exponentialOperation ? -81.0f : -2.0f, 1.1e30f })
                for (int selectedLane = 0; selectedLane < 4; ++selectedLane)
                {
                    std::vector<float> values(4, 0.1f);
                    values[static_cast<std::size_t>(selectedLane)] = exceptional;
                    stable(values, exponentialOperation, true);
                }
        }
        std::vector<std::complex<float>> complexGrid;
        for (int realIndex = 0; realIndex <= 32; ++realIndex)
            for (int phaseIndex = 0; phaseIndex <= 2048; ++phaseIndex)
                complexGrid.emplace_back(std::min(2.2f, -28.0f + 30.2f * static_cast<float>(realIndex) / 32.0f),
                                         -8192.0f + 8.0f * static_cast<float>(phaseIndex));
        complex(complexGrid, false);
        const std::array<std::complex<float>, 12> complexExceptions {{
            { -29.0f, 0.5f }, { 2.3f, 0.5f }, { -100.0f, 0.5f }, { 100.0f, 0.5f },
            { -1.0f, 8193.0f }, { -1.0f, -8193.0f }, { nan, 0.0f }, { 0.0f, nan },
            { infinity, 0.0f }, { -infinity, 0.5f }, { 0.0f, infinity }, { 0.0f, -infinity } }};
        for (const auto exceptional : complexExceptions)
            for (int selectedLane = 0; selectedLane < 4; ++selectedLane)
            {
                std::vector<std::complex<float>> values(4, { -1.0f, 0.25f });
                values[static_cast<std::size_t>(selectedLane)] = exceptional;
                complex(values, true);
            }
        std::vector<float> phaseGrid;
        for (int index = 0; index < 8195; ++index)
            phaseGrid.push_back(std::min(2.2f, -28.0f + 30.2f * static_cast<float>(index) / 8194.0f));
        for (const auto mix : { -0.001f, 0.0f, 0.25f, 0.999f, 1.0f })
            for (const auto trim : { 1.0f, 2.0f, 7.943282f }) phase(phaseGrid, mix, trim, false);
        for (const auto exceptional : { -100.0f, 100.0f, nan, infinity, -infinity })
            for (int selectedLane = 0; selectedLane < 4; ++selectedLane)
            {
                std::vector<float> values(4, -1.0f);
                values[static_cast<std::size_t>(selectedLane)] = exceptional;
                phase(values, 0.999f, 1.0f, true);
            }
        for (const auto scale : { nan, infinity, -infinity })
        {
            phase({ -2.0f, -1.0f, 0.0f, 1.0f }, scale, 1.0f, true);
            phase({ -2.0f, -1.0f, 0.0f, 1.0f }, 0.999f, scale, true);
        }
        for (int count = 0; count <= 19; ++count)
        {
            stable(std::vector<float>(static_cast<std::size_t>(count), 0.03125f), false, count < 4);
            stable(std::vector<float>(static_cast<std::size_t>(count), -0.03125f), true, count < 4);
            complex(std::vector<std::complex<float>>(static_cast<std::size_t>(count), { -1.0f, 0.25f }), count < 4);
            phase(std::vector<float>(static_cast<std::size_t>(count), -1.0f), 0.999f, 1.0f, count < 4);
        }
        std::array<float, 8> scalarGuard;
        scalarGuard.fill(0.25f);
        std::array<std::complex<float>, 8> complexGuard;
        complexGuard.fill({ 0.25f, -0.5f });
        const auto originalScalar = scalarGuard;
        const auto originalComplex = complexGuard;
        for (const auto count : { 0, -1, std::numeric_limits<int>::min() })
        {
            still::fastMath::log1p(scalarGuard.data(), count);
            still::fastMath::expm1(scalarGuard.data(), count);
            still::fastMath::complexExp(complexGuard.data(), count);
            still::fastMath::phaseLogMask(scalarGuard.data(), complexGuard.data(), count, 0.999f, 1.0f);
        }
        still::fastMath::log1p(nullptr, 9);
        still::fastMath::expm1(nullptr, 9);
        still::fastMath::complexExp(nullptr, 9);
        still::fastMath::phaseLogMask(nullptr, complexGuard.data(), 8, 0.999f, 1.0f);
        still::fastMath::phaseLogMask(scalarGuard.data(), nullptr, 8, 0.999f, 1.0f);
        requireMath(scalarGuard == originalScalar && complexGuard == originalComplex,
                    "Rejected fast-math call must leave all caller memory unchanged.");
    }
    return results;
}
}

#undef STILL_TEST_FAST_MATH_MXCSR
