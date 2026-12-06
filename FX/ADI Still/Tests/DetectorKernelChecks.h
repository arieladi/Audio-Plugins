#pragma once

#include "DetectorKernels.h"
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <vector>

namespace stillTests
{
struct DetectorKernelResults
{
    int averagingCases = 0;
    int magnitudeCases = 0;
    std::uint32_t maximumMagnitudeUlps = 0;
    double maximumMagnitudeRelativeError = 0.0;
};

inline DetectorKernelResults checkDetectorKernels()
{
    DetectorKernelResults results;
    for (const auto count : { 0, 1, 2, 3, 4, 5, 7, 8, 9, 15, 16, 17, 31, 32, 33, 2049, 4097, 8193, 16385, 32769, 65537 })
        for (const auto passes : { 0, 1, 2, 4, 8 })
            for (int pattern = 0; pattern < 4; ++pattern)
            {
                std::vector<float> actual(static_cast<size_t>(count + 8), 12345.5f);
                std::uint32_t state = 0x1f83d9abu;
                for (int index = 0; index < count; ++index)
                {
                    state ^= state << 13;
                    state ^= state >> 17;
                    state ^= state << 5;
                    const auto random = static_cast<float>(static_cast<double>(state) * (2.0 / 4294967295.0) - 1.0);
                    actual[static_cast<size_t>(index + 4)] = pattern == 0 ? std::abs(random) * 1000.0f
                        : pattern == 1 ? random : pattern == 2 ? std::ldexp(random, -140)
                        : (index % 4 == 0 ? 0.0f : index % 4 == 1 ? 1.0e30f : index % 4 == 2 ? 1.0e-30f : -1.0e30f);
                }
                auto expected = actual;
                still::DetectorKernels::averageNeighbors(actual.data() + 4, count, passes);
                still::DetectorKernels::averageNeighborsScalar(expected.data() + 4, count, passes);
                if (std::memcmp(actual.data(), expected.data(), actual.size() * sizeof(float)) != 0)
                    throw std::runtime_error("Detector neighbor SIMD differs from scalar or overwrote a guard.");
                ++results.averagingCases;
            }
    still::DetectorKernels::averageNeighbors(nullptr, 4097, 8);
    const auto checkMagnitude = [&](std::complex<float> value)
    {
        const auto reference = std::abs(value);
        const auto actual = still::DetectorKernels::magnitudeFromPower(value);
        if (std::isnan(reference))
        {
            if (!std::isnan(actual)) throw std::runtime_error("Guarded magnitude did not preserve NaN behavior.");
        }
        else if (!std::isfinite(reference))
        {
            if (actual != reference) throw std::runtime_error("Guarded magnitude did not preserve infinity behavior.");
        }
        else
        {
            if (!std::isfinite(actual)) throw std::runtime_error("Guarded magnitude overflowed a finite result.");
            std::uint32_t actualBits = 0, referenceBits = 0;
            std::memcpy(&actualBits, &actual, sizeof(float));
            std::memcpy(&referenceBits, &reference, sizeof(float));
            const auto ulps = actualBits > referenceBits ? actualBits - referenceBits : referenceBits - actualBits;
            results.maximumMagnitudeUlps = std::max(results.maximumMagnitudeUlps, ulps);
            if (reference > 0.0f)
                results.maximumMagnitudeRelativeError = std::max(results.maximumMagnitudeRelativeError,
                    std::abs(static_cast<double>(actual) - reference) / reference);
        }
        ++results.magnitudeCases;
    };
    for (int exponent = -149; exponent <= 127; ++exponent)
        for (const auto fraction : { 1.0f, 1.125f, 1.5f, 1.875f })
            for (const auto ratio : { 0.0f, 0.000001f, 0.125f, 0.5f, 0.999999f, 1.0f, 2.0f })
            {
                const auto real = std::ldexp(fraction, exponent);
                checkMagnitude({ real, real * ratio });
                checkMagnitude({ -real, -real * ratio });
            }
    checkMagnitude({ 0.0f, -0.0f });
    checkMagnitude({ std::numeric_limits<float>::infinity(), 1.0f });
    checkMagnitude({ std::numeric_limits<float>::quiet_NaN(), 1.0f });
    if (results.maximumMagnitudeUlps > 2 || results.maximumMagnitudeRelativeError > 0.00000024)
        throw std::runtime_error("Guarded square-root magnitude exceeds its two-ULP numerical bound.");
    return results;
}
}
