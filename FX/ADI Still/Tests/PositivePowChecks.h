#pragma once

#include "FastMath.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

#if defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2) || defined(__SSE2__)
#include <xmmintrin.h>
#define STILL_TEST_POWER_MXCSR 1
#else
#define STILL_TEST_POWER_MXCSR 0
#endif

namespace stillTests
{
struct PositivePowResults
{
    std::size_t values = 0;
    std::uint32_t maximumUlps = 0;
    double maximumRelativeError = 0.0;
};

inline PositivePowResults checkPositivePow()
{
    struct FloatingMode
    {
#if STILL_TEST_POWER_MXCSR
        unsigned int previous = _mm_getcsr();
        ~FloatingMode() { _mm_setcsr(previous); }
        void set(bool flush) const { _mm_setcsr(flush ? previous | 0x8040u : previous & ~0x8040u); }
#else
        void set(bool) const {}
#endif
    } mode;
    const auto bits = [](float value)
    {
        std::uint32_t result = 0;
        std::memcpy(&result, &value, sizeof(result));
        return result;
    };
    const auto same = [&](float actual, float expected)
    {
        return std::isnan(expected) ? std::isnan(actual) : bits(actual) == bits(expected);
    };
    PositivePowResults result;
    bool flushing = false;
    const auto evaluate = [&](const std::vector<float>& input, const std::vector<float>& powers, bool exact)
    {
        if (input.size() != powers.size()) throw std::runtime_error("Power-test input lengths differ.");
        std::vector<float> actual(input.size() + 8, 12345.5f);
        std::vector<float> exponents(input.size() + 8, -6789.0f);
        std::copy(input.begin(), input.end(), actual.begin() + 1);
        std::copy(powers.begin(), powers.end(), exponents.begin() + 1);
        const auto originalExponents = exponents;
        still::fastMath::positivePow(actual.data() + 1, exponents.data() + 1, static_cast<int>(input.size()));
        for (std::size_t index = 0; index < input.size(); ++index)
        {
            const auto expected = std::pow(input[index], powers[index]);
            const auto observed = actual[index + 1];
            if (exact || !std::isfinite(expected) || expected == 0.0f)
            {
                if (!same(observed, expected))
                    throw std::runtime_error("Positive power fallback differs, FTZ=" + std::to_string(flushing)
                        + ", index=" + std::to_string(index) + ", inputBits=" + std::to_string(bits(input[index]))
                        + ", exponentBits=" + std::to_string(bits(powers[index]))
                        + ", expectedBits=" + std::to_string(bits(expected)) + ", actualBits=" + std::to_string(bits(observed)));
            }
            else
            {
                const auto relative = std::abs(static_cast<double>(observed) - expected) / std::abs(static_cast<double>(expected));
                if (!std::isfinite(observed) || relative > 4.0e-6)
                    throw std::runtime_error("Positive power exceeds its fixed four-parts-per-million relative bound.");
                result.maximumRelativeError = std::max(result.maximumRelativeError, relative);
                const auto actualBits = bits(observed), expectedBits = bits(expected);
                result.maximumUlps = std::max(result.maximumUlps,
                    actualBits > expectedBits ? actualBits - expectedBits : expectedBits - actualBits);
            }
        }
        if (actual.front() != 12345.5f
            || !std::all_of(actual.begin() + 1 + input.size(), actual.end(), [](float value) { return value == 12345.5f; })
            || std::memcmp(exponents.data(), originalExponents.data(), exponents.size() * sizeof(float)) != 0)
            throw std::runtime_error("Positive power modified an output sentinel or read-only exponent.");
        result.values += input.size();
    };
    const auto infinity = std::numeric_limits<float>::infinity();
    const auto nan = std::numeric_limits<float>::quiet_NaN();
    for (const auto flush : { false, true })
    {
        mode.set(flush);
        flushing = flush;
        std::vector<float> logarithmic, powers, linear;
        for (int index = 0; index < 65539; ++index)
        {
            logarithmic.push_back(static_cast<float>(std::exp2(-24.0 + 48.0 * index / 65538.0)));
            linear.push_back(std::ldexp(1.0f, -24) + static_cast<float>(index) / 65538.0f * 16.0f);
            powers.push_back(std::min(0.8f, 0.5f + 0.3f * static_cast<float>(index % 257) / 256.0f));
        }
        evaluate(logarithmic, powers, false);
        evaluate(linear, powers, false);
        for (const auto anchor : { std::ldexp(1.0f, -24), 0.5f, 1.0f, 2.0f, std::ldexp(1.0f, 24) })
            for (const auto exponent : { 0.5f, 0.65f, 0.8f })
                for (const auto direction : { -infinity, anchor, infinity })
                    evaluate(std::vector<float>(4, std::nextafter(anchor, direction)), std::vector<float>(4, exponent), false);
        for (const auto zero : { -0.0f, 0.0f })
            for (int lane = 0; lane < 4; ++lane)
            {
                std::vector<float> values(4, 1.125f), exponents(4, 0.65f);
                values[static_cast<std::size_t>(lane)] = zero;
                evaluate(values, exponents, false);
            }
        evaluate({ -0.0f, 0.0f, -0.0f, 0.0f }, { 0.5f, 0.65f, 0.8f, 0.5f }, false);
        for (const auto invalidBase : { std::numeric_limits<float>::denorm_min(), -std::numeric_limits<float>::denorm_min(),
                                       std::ldexp(1.0f, -25), std::ldexp(1.0f, 25), -0.5f, infinity, -infinity, nan })
            for (int lane = 0; lane < 4; ++lane)
            {
                std::vector<float> values(4, 1.125f), exponents(4, 0.65f);
                values[static_cast<std::size_t>(lane)] = invalidBase;
                evaluate(values, exponents, true);
            }
        for (const auto invalidExponent : { 0.49f, 0.81f, 0.0f, -1.0f, 1.0f, 3.0f, infinity, -infinity, nan })
            for (int lane = 0; lane < 4; ++lane)
            {
                std::vector<float> values(4, 1.125f), exponents(4, 0.65f);
                exponents[static_cast<std::size_t>(lane)] = invalidExponent;
                evaluate(values, exponents, true);
            }
        for (const auto exponent : { 0.5f, 0.8f, 1.0f, 3.0f })
            evaluate({ -0.0f, 0.0f, -std::numeric_limits<float>::denorm_min(), std::numeric_limits<float>::denorm_min() },
                     std::vector<float>(4, exponent), true);
        for (int count = 0; count <= 19; ++count)
            evaluate(std::vector<float>(static_cast<std::size_t>(count), 1.125f),
                     std::vector<float>(static_cast<std::size_t>(count), 0.65f), count < 4);
        std::array<float, 8> guard, exponentGuard;
        guard.fill(1.125f);
        exponentGuard.fill(0.65f);
        const auto originalGuard = guard, originalExponents = exponentGuard;
        for (const auto count : { 0, -1, std::numeric_limits<int>::min() })
            still::fastMath::positivePow(guard.data(), exponentGuard.data(), count);
        still::fastMath::positivePow(nullptr, exponentGuard.data(), 8);
        still::fastMath::positivePow(guard.data(), nullptr, 8);
        if (guard != originalGuard || exponentGuard != originalExponents)
            throw std::runtime_error("Rejected positive power call modified caller memory.");
    }
    return result;
}
}

#undef STILL_TEST_POWER_MXCSR
