#pragma once

#include "GainMapping.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <string>

#if defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2) || defined(__SSE2__)
#include <xmmintrin.h>
#define STILL_TEST_GAIN_MXCSR 1
#else
#define STILL_TEST_GAIN_MXCSR 0
#endif

namespace stillTests
{
struct GainMappingResults
{
    std::size_t values = 0;
    std::size_t legacyFloatDifferences = 0;
    std::size_t legacyDoubleDifferences = 0;
    std::uint32_t maximumLegacyFloatUlps = 0;
    std::uint32_t maximumLegacyDoubleUlps = 0;
};

inline GainMappingResults checkGainMappings()
{
    struct FloatingMode
    {
#if STILL_TEST_GAIN_MXCSR
        unsigned int previous = _mm_getcsr();
        ~FloatingMode() { _mm_setcsr(previous); }
        void set(bool flush) const { _mm_setcsr(flush ? previous | 0x8040u : previous & ~0x8040u); }
#else
        void set(bool) const {}
#endif
    } mode;
    const auto rounded = [](float value)
    {
        volatile float stored = value;
        return stored;
    };
    const auto bits = [](float value)
    {
        std::uint32_t stored = 0;
        std::memcpy(&stored, &value, sizeof(stored));
        return stored;
    };
    const auto ulps = [&](float first, float second)
    {
        const auto firstBits = bits(first);
        const auto secondBits = bits(second);
        return firstBits > secondBits ? firstBits - secondBits : secondBits - firstBits;
    };
    const auto scale = static_cast<float>(std::log(10.0) / 20.0);
    GainMappingResults result;
    const auto check = [&](float decibels)
    {
        const auto exponent = rounded(decibels * scale);
        const auto expected = std::exp(exponent);
        const auto actual = still::GainMapping::toLinear(decibels);
        if (!std::isfinite(actual) || actual <= 0.0f || bits(actual) != bits(expected))
            throw std::runtime_error("Equation-derived gain reference differs at " + std::to_string(decibels)
                + " dB, expectedBits=" + std::to_string(bits(expected)) + ", actualBits=" + std::to_string(bits(actual)));
        const auto legacyFloat = std::pow(10.0f, rounded(decibels * 0.05f));
        const auto legacyDouble = static_cast<float>(std::pow(10.0, static_cast<double>(decibels) / 20.0));
        result.legacyFloatDifferences += bits(actual) != bits(legacyFloat) ? 1 : 0;
        result.legacyDoubleDifferences += bits(actual) != bits(legacyDouble) ? 1 : 0;
        result.maximumLegacyFloatUlps = std::max(result.maximumLegacyFloatUlps, ulps(actual, legacyFloat));
        result.maximumLegacyDoubleUlps = std::max(result.maximumLegacyDoubleUlps, ulps(actual, legacyDouble));
        ++result.values;
        return actual;
    };
    const std::array<float, 25> knownDecibels {
        -90.0f, -60.0f, -32.0f, -24.0f, -18.0f, -12.0f, -6.0f, -0.0f, 0.0f,
        0.01f, 0.1f, 3.0f, 4.5f, 6.0f, 9.0f, 12.0f, 18.0f, 24.0f,
        49.0f, 62.5f, 76.0f, 89.5f, 103.0f, 116.5f, 130.0f
    };
    for (const auto flush : { false, true })
    {
        mode.set(flush);
        for (const auto decibels : knownDecibels)
        {
            check(decibels);
            check(std::nextafter(decibels, -std::numeric_limits<float>::infinity()));
            check(std::nextafter(decibels, std::numeric_limits<float>::infinity()));
        }
        if (bits(still::GainMapping::toLinear(0.0f)) != bits(1.0f)
            || bits(still::GainMapping::toLinear(-0.0f)) != bits(1.0f))
            throw std::runtime_error("Zero-decibel gain is not exactly unity.");
        float previous = 0.0f;
        for (int index = 0; index <= 22000; ++index)
        {
            const auto decibels = rounded(-90.0f + rounded(static_cast<float>(index) * 0.01f));
            const auto actual = check(decibels);
            if (actual < previous)
                throw std::runtime_error("Gain mapping is not monotonic over -90..130 dB.");
            previous = actual;
        }
    }
    return result;
}
}

#undef STILL_TEST_GAIN_MXCSR
