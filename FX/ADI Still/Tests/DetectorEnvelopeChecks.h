#pragma once

#include "DetectorEnvelope.h"
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <stdexcept>

#if defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2) || defined(__SSE2__)
#include <xmmintrin.h>
#define STILL_DETECTOR_ENVELOPE_TEST_SSE2 1
#else
#define STILL_DETECTOR_ENVELOPE_TEST_SSE2 0
#endif

namespace stillTests
{
struct DetectorEnvelopeResults
{
    std::size_t coefficients = 0;
    std::size_t updates = 0;
    std::size_t legacyDifferences = 0;
};

inline DetectorEnvelopeResults checkDetectorEnvelope()
{
    struct FloatingMode
    {
#if STILL_DETECTOR_ENVELOPE_TEST_SSE2
        unsigned int previous = _mm_getcsr();
        ~FloatingMode() { _mm_setcsr(previous); }
        void set(bool flush) const { _mm_setcsr(flush ? previous | 0x8040u : previous & ~0x8040u); }
#else
        void set(bool) const {}
#endif
    } floatingMode;
    const auto rounded = [](float value)
    {
        volatile float stored = value;
        return stored;
    };
    const auto same = [](float first, float second)
    {
        return std::memcmp(&first, &second, sizeof(float)) == 0;
    };
    const auto require = [](bool condition, const char* message)
    {
        if (!condition) throw std::runtime_error(message);
    };
    DetectorEnvelopeResults result;
    std::uint32_t randomState = 0x5d21c907u;
    const auto randomMagnitude = [&]()
    {
        randomState ^= randomState << 13;
        randomState ^= randomState >> 17;
        randomState ^= randomState << 5;
        const auto significand = 1.0f + static_cast<float>(randomState & 0xffffu) / 65536.0f;
        const auto exponent = static_cast<int>((randomState >> 16) % 100u) - 70;
        return std::ldexp(significand, exponent);
    };
    for (const auto flush : { false, true })
    {
        floatingMode.set(flush);
        for (const auto sampleRate : { 44100.0, 48000.0, 88200.0, 96000.0,
                                       176400.0, 192000.0, 352800.0, 384000.0 })
        {
            auto frame = 2048;
            while (frame < 16384 && sampleRate >= 44100.0 * (2.0 * frame / 2048)) frame *= 2;
            for (int resolution = 0; resolution < 4; ++resolution)
            {
                const auto ratePerFrame = rounded(static_cast<float>(sampleRate) / static_cast<float>(frame));
                const auto visitsPerSecond = rounded(ratePerFrame * static_cast<float>(2 << resolution));
                const auto exponent = 1.0 / (50.0 * (static_cast<double>(visitsPerSecond) * 0.001));
                const auto expectedPole = static_cast<float>(std::pow(static_cast<double>(0.1f), exponent));
                const auto expectedStep = rounded(1.0f - expectedPole);
                const auto coefficients = still::DetectorEnvelope::prepare(sampleRate, frame, resolution);
                require(same(coefficients.pole, expectedPole) && same(coefficients.step, expectedStep),
                        "Fixed detector envelope coefficient precision differs.");
                require(coefficients.pole > 0.0f && coefficients.pole < 1.0f
                            && coefficients.step > 0.0f && coefficients.step < 1.0f,
                        "Fixed detector envelope coefficient is outside the stable interval.");
                ++result.coefficients;
                for (int index = 0; index < 1024; ++index)
                {
                    const auto previous = randomMagnitude();
                    const auto magnitude = randomMagnitude();
                    const auto scaled = rounded(expectedPole * previous);
                    const auto contribution = rounded(expectedStep * magnitude);
                    const auto expected = rounded(contribution + scaled);
                    const auto actual = still::DetectorEnvelope::apply(previous, magnitude, coefficients);
                    require(same(actual, expected), "Fixed detector envelope multiply/add order differs.");
                    const auto legacy = rounded(magnitude + rounded(expectedPole * rounded(previous - magnitude)));
                    result.legacyDifferences += !same(actual, legacy);
                    ++result.updates;
                }
                constexpr std::array<float, 5> edges { 0.0f, -0.0f, 1.0f,
                    std::numeric_limits<float>::min(), std::numeric_limits<float>::denorm_min() };
                for (const auto previous : edges)
                    for (const auto magnitude : edges)
                    {
                        const auto expected = rounded(rounded(expectedStep * magnitude) + rounded(expectedPole * previous));
                        require(same(still::DetectorEnvelope::apply(previous, magnitude, coefficients), expected),
                                "Fixed detector envelope zero/denormal behavior differs.");
                        ++result.updates;
                    }
            }
        }
    }
    require(result.legacyDifferences > 0, "Detector envelope test does not distinguish the superseded recurrence.");
    return result;
}
}

#undef STILL_DETECTOR_ENVELOPE_TEST_SSE2
