#pragma once

#include "DetectorKernels.h"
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
#define STILL_TEST_MAGNITUDE_MXCSR 1
#else
#define STILL_TEST_MAGNITUDE_MXCSR 0
#endif

namespace stillTests
{
inline std::size_t checkBulkMagnitudes()
{
    struct FloatingMode
    {
#if STILL_TEST_MAGNITUDE_MXCSR
        unsigned int previous = _mm_getcsr();
        ~FloatingMode() { _mm_setcsr(previous); }
        void set(bool flush) const { _mm_setcsr(flush ? previous | 0x8040u : previous & ~0x8040u); }
#else
        void set(bool) const {}
#endif
    } mode;
    std::size_t valuesChecked = 0;
    bool flushing = false;
    const auto bits = [](float value)
    {
        std::uint32_t result = 0;
        std::memcpy(&result, &value, sizeof(result));
        return result;
    };
    const auto evaluate = [&](const std::vector<std::complex<float>>& values)
    {
        const std::complex<float> inputGuard { 12345.5f, -6789.0f };
        std::vector<std::complex<float>> input(values.size() + 8, inputGuard);
        std::vector<float> actual(values.size() + 8, -12345.5f);
        std::copy(values.begin(), values.end(), input.begin() + 1);
        const auto originalInput = input;
        still::DetectorKernels::magnitudes(input.data() + 1, actual.data() + 1, static_cast<int>(values.size()));
        for (std::size_t index = 0; index < values.size(); ++index)
        {
            const auto expected = still::DetectorKernels::magnitudeFromPower(values[index]);
            const auto observed = actual[index + 1];
            if (std::isnan(expected) ? !std::isnan(observed) : bits(expected) != bits(observed))
                throw std::runtime_error("Bulk magnitude differs from scalar, FTZ=" + std::to_string(flushing)
                    + ", index=" + std::to_string(index) + ", realBits=" + std::to_string(bits(values[index].real()))
                    + ", imaginaryBits=" + std::to_string(bits(values[index].imag()))
                    + ", expectedBits=" + std::to_string(bits(expected)) + ", actualBits=" + std::to_string(bits(observed)));
        }
        if (std::memcmp(input.data(), originalInput.data(), input.size() * sizeof(input[0])) != 0
            || actual.front() != -12345.5f
            || !std::all_of(actual.begin() + 1 + values.size(), actual.end(), [](float value) { return value == -12345.5f; }))
            throw std::runtime_error("Bulk magnitude overwrote a sentinel or read-only complex input.");
        valuesChecked += values.size();
    };
    for (const auto flush : { false, true })
    {
        mode.set(flush);
        flushing = flush;
        for (const auto count : { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 15, 16, 17, 31, 2049, 4097, 8193, 16385, 32769, 65537 })
        {
            std::vector<std::complex<float>> values(static_cast<std::size_t>(count));
            std::uint32_t state = 0xcbbb9d5du;
            const auto random = [&]
            {
                state ^= state << 13;
                state ^= state >> 17;
                state ^= state << 5;
                return static_cast<float>(static_cast<double>(state) * (2.0 / 4294967295.0) - 1.0);
            };
            for (auto& value : values) value = { random() * 10000.0f, random() * 10000.0f };
            evaluate(values);
        }
        std::vector<std::complex<float>> range;
        for (int exponent = -149; exponent <= 127; ++exponent)
            for (const auto fraction : { 1.0f, 1.125f, 1.5f, 1.875f })
                for (const auto ratio : { 0.0f, 0.000001f, 0.125f, 0.5f, 0.999999f, 1.0f, 2.0f })
                {
                    const auto real = std::ldexp(fraction, exponent);
                    range.emplace_back(real, real * ratio);
                    range.emplace_back(-real, -real * ratio);
                }
        evaluate(range);
        const auto infinity = std::numeric_limits<float>::infinity();
        const auto nan = std::numeric_limits<float>::quiet_NaN();
        const auto tiny = std::numeric_limits<float>::denorm_min();
        const auto huge = std::numeric_limits<float>::max();
        const std::array<std::complex<float>, 12> special {
            std::complex<float>(0.0f, -0.0f), { -0.0f, 0.0f }, { tiny, -tiny }, { -tiny, tiny },
            { huge, 0.0f }, { huge, -huge }, { infinity, 1.0f }, { -infinity, nan },
            { nan, 1.0f }, { 1.0f, nan }, { 1.0e-30f, 1.0e-30f }, { 1.0e30f, -1.0e30f }
        };
        for (const auto value : special)
            for (int lane = 0; lane < 4; ++lane)
            {
                std::vector<std::complex<float>> group(4, { 0.75f, -0.125f });
                group[static_cast<std::size_t>(lane)] = value;
                evaluate(group);
            }
        std::array<std::complex<float>, 8> input;
        std::array<float, 8> output;
        input.fill({ 0.75f, -0.125f });
        output.fill(-12345.5f);
        const auto originalInput = input;
        const auto originalOutput = output;
        for (const auto count : { 0, -1, std::numeric_limits<int>::min() })
            still::DetectorKernels::magnitudes(input.data(), output.data(), count);
        still::DetectorKernels::magnitudes(nullptr, output.data(), 8);
        still::DetectorKernels::magnitudes(input.data(), nullptr, 8);
        if (input != originalInput || output != originalOutput)
            throw std::runtime_error("Rejected bulk magnitude call modified caller memory.");
    }
    return valuesChecked;
}
}

#undef STILL_TEST_MAGNITUDE_MXCSR
