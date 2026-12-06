#pragma once

#include "SpectralKernels.h"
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
#define STILL_TEST_SPECTRAL_MXCSR 1
#else
#define STILL_TEST_SPECTRAL_MXCSR 0
#endif

namespace stillTests
{
inline std::size_t checkSpectralKernels()
{
    struct FloatingMode
    {
#if STILL_TEST_SPECTRAL_MXCSR
        unsigned int previous = _mm_getcsr();
        ~FloatingMode() { _mm_setcsr(previous); }
        void set(bool flush) const { _mm_setcsr(flush ? previous | 0x8040u : previous & ~0x8040u); }
#else
        void set(bool) const {}
#endif
    } mode;
    std::size_t cases = 0;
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
    const auto complexSame = [&](std::complex<float> actual, std::complex<float> expected)
    {
        return same(actual.real(), expected.real()) && same(actual.imag(), expected.imag());
    };
    const auto verify = [](bool condition, const char* message)
    {
        if (!condition) throw std::runtime_error(message);
    };
    const std::complex<float> complexGuard { 12345.5f, -6789.25f };
    constexpr auto floatGuard = -12345.5f;
    const auto evaluate = [&](const std::vector<std::complex<float>>& firstValues,
                              const std::vector<std::complex<float>>& secondValues)
    {
        const auto count = firstValues.size();
        for (const auto decode : { false, true })
        {
            std::vector<std::complex<float>> first(count + 8, complexGuard), second(count + 8, complexGuard);
            std::copy(firstValues.begin(), firstValues.end(), first.begin() + 1);
            std::copy(secondValues.begin(), secondValues.end(), second.begin() + 1);
            auto expectedFirst = first;
            auto expectedSecond = second;
            for (std::size_t index = 1; index <= count; ++index)
            {
                const auto left = expectedFirst[index];
                const auto right = expectedSecond[index];
                expectedFirst[index] = decode ? (left + right) * 0.5f : left + right;
                expectedSecond[index] = decode ? (left - right) * 0.5f : left - right;
            }
            if (decode)
                still::SpectralKernels::decodeMidSide(first.data() + 1, second.data() + 1, static_cast<int>(count));
            else
                still::SpectralKernels::encodeMidSide(first.data() + 1, second.data() + 1, static_cast<int>(count));
            for (std::size_t index = 0; index < first.size(); ++index)
                verify(complexSame(first[index], expectedFirst[index]) && complexSame(second[index], expectedSecond[index]),
                       "Spectral M/S differs from scalar arithmetic or overwrites a sentinel.");
            ++cases;
        }
        std::vector<std::complex<float>> input(count + 8, complexGuard);
        std::copy(firstValues.begin(), firstValues.end(), input.begin() + 1);
        const auto originalInput = input;
        std::vector<float> actual(count + 8, floatGuard), expected(count + 8, floatGuard);
        auto expectedMinimum = 1.0f;
        for (std::size_t index = 1; index <= count; ++index)
        {
            expected[index] = std::norm(input[index]);
            expectedMinimum = std::min(expectedMinimum, expected[index]);
        }
        const auto actualMinimum = still::SpectralKernels::powersAndMinimum(input.data() + 1, actual.data() + 1,
                                                                          static_cast<int>(count));
        verify(same(actualMinimum, expectedMinimum), "Spectral minimum differs from scalar NaN-ignoring reduction.");
        for (std::size_t index = 0; index < actual.size(); ++index)
            verify(same(actual[index], expected[index]), "Spectral powers differ from scalar arithmetic or overwrite a sentinel.");
        verify(std::memcmp(input.data(), originalInput.data(), input.size() * sizeof(input[0])) == 0,
               "Spectral power evaluation modifies read-only input.");
        ++cases;
    };
    const auto infinity = std::numeric_limits<float>::infinity();
    const auto nan = std::numeric_limits<float>::quiet_NaN();
    const auto tiny = std::numeric_limits<float>::denorm_min();
    const auto huge = std::numeric_limits<float>::max();
    const std::array<float, 14> special { 0.0f, -0.0f, tiny, -tiny, std::numeric_limits<float>::min(),
        -std::numeric_limits<float>::min(), 0.25f, -0.5f, 1.0e-20f, huge, -huge, infinity, -infinity, nan };
    for (const auto flush : { false, true })
    {
        mode.set(flush);
        for (const auto count : { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 15, 16, 17, 31, 2049, 4097, 8193, 16385, 32769, 65537 })
        {
            std::vector<std::complex<float>> first(static_cast<std::size_t>(count)), second(first.size());
            std::uint32_t state = 0x243f6a88u;
            const auto random = [&]
            {
                state ^= state << 13;
                state ^= state >> 17;
                state ^= state << 5;
                return static_cast<float>(static_cast<double>(state) * (2.0 / 4294967295.0) - 1.0);
            };
            for (std::size_t index = 0; index < first.size(); ++index)
            {
                first[index] = { random() * 10000.0f, random() * 10000.0f };
                second[index] = { random() * 10000.0f, random() * 10000.0f };
            }
            evaluate(first, second);
        }
        std::vector<std::complex<float>> first, second;
        for (const auto real : special)
            for (const auto imaginary : special)
            {
                first.emplace_back(real, imaginary);
                second.emplace_back(imaginary, real);
            }
        evaluate(first, second);
        for (const auto value : { nan, infinity, 2.0f, -0.0f })
            evaluate(std::vector<std::complex<float>>(17, { value, value }),
                     std::vector<std::complex<float>>(17, { -value, value }));
        for (const auto capacity : { 1, 3, 16, 129, 2048, 131072 })
            for (const auto position : { 0, capacity / 2, capacity - 1 })
                for (const auto count : { 0, 1, capacity / 2, capacity })
                {
                    std::vector<float> ring(static_cast<std::size_t>(capacity) + 8, floatGuard);
                    std::vector<float> input(static_cast<std::size_t>(capacity) + 8, floatGuard);
                    for (int index = 0; index < capacity; ++index)
                    {
                        ring[static_cast<std::size_t>(index) + 1] = special[static_cast<std::size_t>(index) % special.size()];
                        input[static_cast<std::size_t>(index) + 1] = special[(static_cast<std::size_t>(index) + 3) % special.size()];
                    }
                    const auto originalInput = input;
                    auto expected = ring;
                    for (int index = 0; index < count; ++index)
                        expected[static_cast<std::size_t>((position + index) % capacity) + 1] += input[static_cast<std::size_t>(index) + 1];
                    still::SpectralKernels::overlapAdd(ring.data() + 1, input.data() + 1, capacity, position, count);
                    for (std::size_t index = 0; index < ring.size(); ++index)
                        verify(same(ring[index], expected[index]), "Split overlap-add differs from scalar wrap or overwrites a sentinel.");
                    verify(std::memcmp(input.data(), originalInput.data(), input.size() * sizeof(input[0])) == 0,
                           "Split overlap-add modifies read-only input.");
                    ++cases;
                }
        std::array<std::complex<float>, 8> complexValues;
        complexValues.fill(complexGuard);
        const auto originalComplex = complexValues;
        for (const auto count : { -1, 0, 8 })
        {
            still::SpectralKernels::encodeMidSide(complexValues.data(), nullptr, count);
            still::SpectralKernels::decodeMidSide(nullptr, complexValues.data(), count);
            still::SpectralKernels::encodeMidSide(complexValues.data(), complexValues.data(), count);
            still::SpectralKernels::decodeMidSide(complexValues.data(), complexValues.data(), count);
        }
        still::SpectralKernels::encodeMidSide(complexValues.data(), complexValues.data() + 4, 0);
        still::SpectralKernels::decodeMidSide(complexValues.data(), complexValues.data() + 4, -1);
        verify(std::memcmp(complexValues.data(), originalComplex.data(), sizeof(complexValues)) == 0,
               "Spectral M/S null, count or same-pointer guard writes data.");
        std::array<float, 16> guarded;
        guarded.fill(floatGuard);
        const auto originalGuarded = guarded;
        verify(still::SpectralKernels::powersAndMinimum(nullptr, guarded.data(), 8) == 1.0f
            && still::SpectralKernels::powersAndMinimum(complexValues.data(), nullptr, 8) == 1.0f
            && still::SpectralKernels::powersAndMinimum(complexValues.data(), guarded.data(), 0) == 1.0f
            && still::SpectralKernels::powersAndMinimum(complexValues.data(), guarded.data(), -1) == 1.0f,
            "Spectral power no-op does not return initial minimum.");
        still::SpectralKernels::overlapAdd(nullptr, guarded.data(), 8, 0, 8);
        still::SpectralKernels::overlapAdd(guarded.data(), nullptr, 8, 0, 8);
        for (const auto dimensions : { std::array<int, 3> { 0, 0, 1 }, { -1, 0, 1 }, { 8, -1, 1 },
                                      { 8, 8, 1 }, { 8, 0, 9 }, { 8, 0, 0 }, { 8, 0, -1 } })
            still::SpectralKernels::overlapAdd(guarded.data(), guarded.data() + 8,
                                              dimensions[0], dimensions[1], dimensions[2]);
        verify(std::memcmp(guarded.data(), originalGuarded.data(), sizeof(guarded)) == 0,
               "Spectral power or overlap-add invalid-argument guard writes data.");
        cases += 3;
    }
    return cases;
}
}

#undef STILL_TEST_SPECTRAL_MXCSR
