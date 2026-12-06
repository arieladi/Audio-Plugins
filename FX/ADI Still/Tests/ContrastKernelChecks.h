#pragma once

#include "ContrastKernels.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <vector>

#if defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2) || defined(__SSE2__)
#include <xmmintrin.h>
#define STILL_TEST_CONTRAST_MXCSR 1
#else
#define STILL_TEST_CONTRAST_MXCSR 0
#endif

namespace stillTests
{
inline int checkContrastKernels()
{
    struct FloatingMode
    {
#if STILL_TEST_CONTRAST_MXCSR
        unsigned int previous = _mm_getcsr();
        ~FloatingMode() { _mm_setcsr(previous); }
        void set(bool flush) const { _mm_setcsr(flush ? previous | 0x8040u : previous & ~0x8040u); }
#else
        void set(bool) const {}
#endif
    } mode;
    const auto originalRecurrence = [](float* values, const float* feedback, int count, int passes)
    {
        for (int pass = 0; pass < passes; ++pass)
        {
            auto state = 0.0;
            for (int bin = 0; bin < count; ++bin)
            {
                state = (1.0 - feedback[bin]) * values[bin] + feedback[bin] * state;
                values[bin] = static_cast<float>(state);
            }
            for (int bin = count - 2; bin > 0; --bin)
            {
                state = (1.0 - feedback[bin]) * values[bin] + feedback[bin] * state;
                values[bin] = static_cast<float>(state);
            }
        }
    };
    const auto equalBytes = [](const auto& actual, const auto& expected)
    {
        return actual.size() == expected.size()
            && std::memcmp(actual.data(), expected.data(), actual.size() * sizeof(float)) == 0;
    };
    int cases = 0;
    for (const auto flush : { false, true })
    {
        mode.set(flush);
        for (const auto count : { 0, 1, 2, 3, 4, 5, 7, 16, 17, 31, 2049, 4097, 8193, 16385, 32769, 65537 })
            for (const auto passes : { 0, 1, 2, 4 })
                for (int pattern = 0; pattern < 4; ++pattern)
                {
                    std::vector<float> left(static_cast<std::size_t>(count + 8), 12345.5f);
                    std::vector<float> right(static_cast<std::size_t>(count + 8), -6789.0f);
                    std::vector<float> feedback(static_cast<std::size_t>(count + 8), 0.625f);
                    std::uint32_t state = 0x3c6ef372u;
                    const auto random = [&]
                    {
                        state ^= state << 13;
                        state ^= state >> 17;
                        state ^= state << 5;
                        return static_cast<float>(static_cast<double>(state) / 4294967295.0);
                    };
                    for (int index = 0; index < count; ++index)
                    {
                        const auto position = static_cast<std::size_t>(index + 3);
                        left[position] = random() * 2.0f - 1.0f;
                        right[position] = random() * 2.0f - 1.0f;
                        feedback[position] = random();
                        if (pattern == 1)
                        {
                            left[position] = std::ldexp(left[position], -140);
                            right[position] = std::ldexp(right[position], -140);
                        }
                        else if (pattern == 2)
                        {
                            left[position] *= index % 2 == 0 ? 1.0e30f : 1.0e-30f;
                            right[position] *= index % 2 == 0 ? 1.0e-30f : 1.0e30f;
                        }
                        else if (pattern == 3)
                        {
                            constexpr std::array<float, 5> endpoints { 0.0f, 1.0f, 0.5f, 0.99999994f, 1.0e-38f };
                            feedback[position] = endpoints[static_cast<std::size_t>(index) % endpoints.size()];
                        }
                    }
                    auto expectedLeft = left;
                    auto expectedRight = right;
                    const auto originalFeedback = feedback;
                    originalRecurrence(expectedLeft.data() + 3, feedback.data() + 3, count, passes);
                    originalRecurrence(expectedRight.data() + 3, feedback.data() + 3, count, passes);
                    auto scalar = left;
                    auto aliased = left;
                    auto nullRight = left;
                    still::ContrastKernels::smoothScalar(scalar.data() + 3, feedback.data() + 3, count, passes);
                    still::ContrastKernels::smoothPair(aliased.data() + 3, aliased.data() + 3, feedback.data() + 3, count, passes);
                    still::ContrastKernels::smoothPair(nullRight.data() + 3, nullptr, feedback.data() + 3, count, passes);
                    still::ContrastKernels::smoothPair(left.data() + 3, right.data() + 3, feedback.data() + 3, count, passes);
                    if (!equalBytes(left, expectedLeft) || !equalBytes(right, expectedRight)
                        || !equalBytes(scalar, expectedLeft) || !equalBytes(aliased, expectedLeft)
                        || !equalBytes(nullRight, expectedLeft) || !equalBytes(feedback, originalFeedback))
                        throw std::runtime_error("Paired/scalar contrast smoothing differs from original recurrence or overwrote a guard.");
                    ++cases;
                }
        std::array<float, 8> guard { 0.0f, 1.0f, 2.0f, 3.0f, 4.0f, 5.0f, 6.0f, 7.0f };
        const auto originalGuard = guard;
        for (const auto count : { 0, -1, std::numeric_limits<int>::min() })
        {
            still::ContrastKernels::smoothScalar(guard.data(), guard.data(), count, 2);
            still::ContrastKernels::smoothPair(guard.data(), guard.data(), guard.data(), count, 2);
        }
        for (const auto passes : { 0, -1, std::numeric_limits<int>::min() })
        {
            still::ContrastKernels::smoothScalar(guard.data(), guard.data(), 8, passes);
            still::ContrastKernels::smoothPair(guard.data(), guard.data(), guard.data(), 8, passes);
        }
        still::ContrastKernels::smoothScalar(nullptr, guard.data(), 8, 2);
        still::ContrastKernels::smoothScalar(guard.data(), nullptr, 8, 2);
        still::ContrastKernels::smoothPair(nullptr, guard.data(), guard.data(), 8, 2);
        still::ContrastKernels::smoothPair(guard.data(), guard.data(), nullptr, 8, 2);
        if (!equalBytes(guard, originalGuard))
            throw std::runtime_error("Rejected contrast smoothing call modified caller memory.");
    }
    return cases;
}
}

#undef STILL_TEST_CONTRAST_MXCSR
