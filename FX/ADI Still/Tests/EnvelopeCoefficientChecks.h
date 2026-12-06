#pragma once

#include "EnvelopeCoefficients.h"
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
#define STILL_TEST_ENVELOPE_MXCSR 1
#else
#define STILL_TEST_ENVELOPE_MXCSR 0
#endif

namespace stillTests
{
struct EnvelopeCoefficientResults
{
    std::size_t maps = 0;
    std::size_t tables = 0;
    std::size_t updates = 0;
    std::size_t separatelyRoundedComplements = 0;
    std::size_t legacyRecurrenceDifferences = 0;
};

inline EnvelopeCoefficientResults checkEnvelopeCoefficients()
{
    struct FloatingMode
    {
#if STILL_TEST_ENVELOPE_MXCSR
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
    const auto requireSame = [&](float actual, float expected, const std::string& context)
    {
        if (bits(actual) != bits(expected))
            throw std::runtime_error("Equation-derived envelope reference differs: " + context
                + ", expectedBits=" + std::to_string(bits(expected)) + ", actualBits=" + std::to_string(bits(actual)));
    };
    const auto attackMap = [&](float control)
    {
        const auto lowerLog = std::log(25.0f);
        const auto logarithmicRange = rounded(std::log(60000.0f) - lowerLog);
        const auto position = rounded(control * 0.1f);
        return std::exp(rounded(rounded(logarithmicRange * position) + lowerLog));
    };
    const auto releaseMap = [&](float control)
    {
        const auto lowerLog = std::log(10.0f);
        const auto logarithmicRange = rounded(std::log(30000.0f) - lowerLog);
        const auto position = std::pow(rounded(control * 0.1f), 1.2f);
        return std::exp(rounded(rounded(position * logarithmicRange) + lowerLog));
    };
    const auto referenceUpdate = [&](float state, float target, float attackStep, float releaseStep)
    {
        const auto difference = rounded(target - state);
        const auto positive = difference > 0.0f ? difference : 0.0f;
        const auto negative = difference < 0.0f ? difference : 0.0f;
        const auto attacked = rounded(rounded(positive * attackStep) + state);
        return rounded(rounded(negative * releaseStep) + attacked);
    };
    struct ReferencePole { float pole; float complement; };
    const auto referencePole = [&](float milliseconds, double ratePerMs)
    {
        const auto coefficient = std::pow(static_cast<double>(0.1f),
            1.0 / (std::max(static_cast<double>(milliseconds), 1.0e-9) * ratePerMs));
        return ReferencePole { static_cast<float>(coefficient), static_cast<float>(1.0 - coefficient) };
    };
    EnvelopeCoefficientResults result;
    for (const auto flush : { false, true })
    {
        mode.set(flush);
        for (int index = 0; index <= 1000; ++index)
        {
            const auto control = static_cast<float>(index) * 0.01f;
            const auto prepared = still::EnvelopeCoefficients::prepare(control, control, 48000.0, 2048, 1, 4097, false);
            requireSame(prepared.attackMs, attackMap(control), "attack map " + std::to_string(index));
            requireSame(prepared.releaseMs, releaseMap(control), "release map " + std::to_string(index));
            result.maps += 2;
        }
        const std::array<std::array<float, 2>, 9> controls {{
            { 0.0f, 0.0f }, { 0.01f, 0.01f }, { 1.0f, 0.0f }, { 1.4f, 2.2f }, { 8.7f, 7.9f },
            { 0.6f, 1.1f }, { 4.4f, 8.8f }, { 9.99f, 9.99f }, { 10.0f, 10.0f }
        }};
        for (const auto sampleRate : { 44100.0, 48000.0, 96000.0, 192000.0, 384000.0 })
        {
            int frameSize = 2048;
            while (sampleRate >= 44100.0 * (2.0 * frameSize / 2048)) frameSize *= 2;
            for (int resolution = 0; resolution < 4; ++resolution)
                for (int oversampling = 0; oversampling < 3; ++oversampling)
                    for (const auto hard : { false, true })
                        for (const auto& controlsPair : controls)
                        {
                            const auto binCount = (frameSize << oversampling) + 1;
                            const auto rate = static_cast<float>(sampleRate);
                            const auto pivot = rounded(rounded(2000.0f / rounded(rate * 0.5f)) * static_cast<float>(binCount));
                            const auto ratePerMs = static_cast<double>(rounded(rounded(rate / static_cast<float>(frameSize))
                                * static_cast<float>(2 << resolution))) * 0.001;
                            const auto attackMs = attackMap(controlsPair[0]);
                            const auto releaseMs = releaseMap(controlsPair[1]);
                            const auto prepared = still::EnvelopeCoefficients::prepare(controlsPair[0], controlsPair[1],
                                sampleRate, frameSize, resolution, binCount, hard);
                            requireSame(prepared.pivot, pivot, "pivot");
                            if (prepared.ratePerMs != ratePerMs)
                                throw std::runtime_error("Equation-derived envelope effective hop-rate rounding differs.");
                            const std::array<int, 9> bins { 0, 1, 2, binCount / 32, binCount / 8,
                                binCount / 4, binCount / 2, binCount - 2, binCount - 1 };
                            for (const auto bin : bins)
                            {
                                const auto frequencyScale = std::pow(rounded(pivot / rounded(static_cast<float>(bin) + 1.0f)), 0.25f);
                                const auto scaled = rounded(frequencyScale * (hard ? 4.0f : 1.0f));
                                const auto attackTime = rounded(rounded(attackMs * 0.25f) * scaled);
                                const auto attackDenominator = rounded(rounded(attackTime / rounded(attackMs * 4.0f)) + 1.0f);
                                const auto attack = referencePole(rounded(std::abs(rounded(1.0f / attackDenominator)) * attackTime), ratePerMs);
                                const auto releaseTime = rounded(rounded(releaseMs * 0.25f) * scaled);
                                const auto releaseDenominator = rounded(rounded(releaseTime / releaseMs) + 1.0f);
                                const auto release = referencePole(rounded(std::abs(rounded(1.0f / releaseDenominator)) * releaseTime), ratePerMs);
                                const auto actual = still::EnvelopeCoefficients::atBin(prepared, bin);
                                const auto context = std::to_string(static_cast<int>(sampleRate)) + "/" + std::to_string(resolution)
                                    + "/" + std::to_string(oversampling) + "/" + std::to_string(hard) + "/" + std::to_string(bin)
                                    + "/" + std::to_string(controlsPair[0]) + "/" + std::to_string(controlsPair[1]);
                                requireSame(actual.attack.pole, attack.pole, "attack pole " + context);
                                requireSame(actual.attack.complement, attack.complement, "attack complement " + context);
                                requireSame(actual.release.pole, release.pole, "release pole " + context);
                                requireSame(actual.release.complement, release.complement, "release complement " + context);
                                for (const auto expected : { attack, release })
                                {
                                    if (!std::isfinite(expected.pole) || !std::isfinite(expected.complement)
                                        || expected.pole < 0.0f || expected.pole > 1.0f || expected.complement <= 0.0f || expected.complement > 1.0f)
                                        throw std::runtime_error("Supported envelope coefficient left its finite unit interval.");
                                    if (bits(expected.complement) != bits(rounded(1.0f - expected.pole)))
                                        ++result.separatelyRoundedComplements;
                                }
                                float observedState = 0.0f;
                                float expectedState = 0.0f;
                                float oldState = 0.0f;
                                for (int update = 0; update < 24; ++update)
                                {
                                    const auto target = update < 8 ? 0.735f : update < 16 ? 0.0f : 0.125f;
                                    expectedState = referenceUpdate(expectedState, target, attack.complement, release.complement);
                                    observedState = still::EnvelopeCoefficients::apply(observedState, target,
                                        actual.attack.complement, actual.release.complement);
                                    requireSame(observedState, expectedState, "split envelope update " + context);
                                    const auto oldPole = target > oldState ? attack.pole : release.pole;
                                    oldState = rounded(target + rounded(oldPole * rounded(oldState - target)));
                                    if (bits(oldState) != bits(expectedState)) ++result.legacyRecurrenceDifferences;
                                    ++result.updates;
                                }
                                ++result.tables;
                            }
                        }
        }
        const std::array<float, 8> states { 0.0f, -0.0f, std::numeric_limits<float>::denorm_min(),
            std::numeric_limits<float>::min(), 0.125f, 0.735f, 1024.0f, 1.0e20f };
        for (const auto state : states)
            for (const auto target : states)
                for (const auto steps : { std::array<float, 2> { 0.0f, 0.0f }, { 1.0f, 1.0f },
                                         { 0.001234567f, 0.987654321f }, { 0.7654321f, 0.0000314159f } })
                {
                    requireSame(still::EnvelopeCoefficients::apply(state, target, steps[0], steps[1]),
                        referenceUpdate(state, target, steps[0], steps[1]), "split signed-zero/FTZ boundary");
                    ++result.updates;
                }
    }
    if (result.separatelyRoundedComplements == 0 || result.legacyRecurrenceDifferences == 0)
        throw std::runtime_error("Envelope precision regression did not exercise separately rounded steps or the replaced recurrence.");
    return result;
}
}

#undef STILL_TEST_ENVELOPE_MXCSR
