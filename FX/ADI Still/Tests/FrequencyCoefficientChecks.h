#pragma once

#include "FrequencyCoefficients.h"
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <stdexcept>

#if defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2) || defined(__SSE2__)
#include <xmmintrin.h>
#define STILL_FREQUENCY_TEST_SSE2 1
#else
#define STILL_FREQUENCY_TEST_SSE2 0
#endif

namespace stillTests
{
struct FrequencyCoefficientResults
{
    std::size_t preparations = 0;
    std::size_t pairs = 0;
    std::size_t maximumGeometryPairs = 0;
};

inline FrequencyCoefficientResults checkFrequencyCoefficients()
{
    struct FloatingMode
    {
#if STILL_FREQUENCY_TEST_SSE2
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
    const auto logMap = [&](float minimum, float maximum, float position)
    {
        const auto lower = std::log(minimum);
        const auto width = rounded(std::log(maximum) - lower);
        return std::exp(rounded(rounded(width * position) + lower));
    };
    struct Reference
    {
        float sharp;
        float broad;
        float exponent;
        float pivot;
        float length;
        float cap;
    };
    const auto referencePreparation = [&](float sharpness, float selectivity, double rate,
                                           int frame, int bins, bool hard)
    {
        const auto sharp = std::pow(rounded(std::clamp(sharpness, 0.0f, 10.0f) * 0.1f), 0.7f);
        const auto broad = std::pow(rounded(std::clamp(selectivity, 0.0f, 10.0f) * 0.1f), 2.0f);
        const auto upper = hard ? 1200.0f : 800.0f;
        const auto nyquist = rounded(static_cast<float>(rate) * 0.5f);
        return Reference { logMap(15.0f, upper, sharp), logMap(9.0f, 180.0f, broad),
            rounded(1.0f - logMap(0.01f, 1.0f, sharp)),
            rounded(rounded(1000.0f / nyquist) * static_cast<float>(bins)),
            rounded(rounded(2048.0f / static_cast<float>(frame)) * static_cast<float>(bins)),
            rounded(upper * 2.0f) };
    };
    const auto referencePole = [&](const Reference& reference, int bin, bool baseline)
    {
        if (bin == 0) return 0.0f;
        const auto position = static_cast<float>(bin);
        const auto fraction = rounded(reference.pivot / position);
        const auto ratio = position <= reference.pivot ? fraction : std::pow(fraction, reference.exponent);
        const auto scaled = rounded(ratio * (baseline ? reference.broad : reference.sharp));
        const auto denominator = rounded(rounded(scaled / (baseline ? 360.0f : reference.cap)) + 1.0f);
        const auto inverse = std::abs(rounded(1.0f / denominator));
        const auto normalized = rounded(rounded(inverse * scaled) / reference.length);
        return static_cast<float>(std::exp(-6.283185307179586 * static_cast<double>(normalized)));
    };
    FrequencyCoefficientResults result;
    for (const auto flush : { false, true })
    {
        floatingMode.set(flush);
        for (const auto hard : { false, true })
            for (int index = 0; index <= 1000; ++index)
            {
                const auto sharpness = static_cast<float>(index) * 0.01f;
                const auto selectivity = static_cast<float>(1000 - index) * 0.01f;
                const auto actual = still::FrequencyCoefficients::prepare(sharpness, selectivity, 48000.0, 2048, 8193, hard);
                const auto reference = referencePreparation(sharpness, selectivity, 48000.0, 2048, 8193, hard);
                require(same(actual.sharpWidth, reference.sharp) && same(actual.baselineWidth, reference.broad)
                            && same(actual.exponent, reference.exponent) && same(actual.pivot, reference.pivot)
                            && same(actual.length, reference.length) && same(actual.sharpCap, reference.cap),
                        "Frequency coefficient preparation precision differs.");
                ++result.preparations;
            }
        for (const auto rate : { 44100.0, 48000.0, 88200.0, 96000.0,
                                176400.0, 192000.0, 352800.0, 384000.0 })
        {
            auto frame = 2048;
            while (frame < 16384 && rate >= 44100.0 * (2.0 * frame / 2048)) frame *= 2;
            for (int factor = 0; factor < 3; ++factor)
                for (const auto hard : { false, true })
                    for (const auto controls : std::array<std::array<float, 2>, 5> {{
                        { 0.0f, 0.0f }, { 4.6f, 3.0f }, { 0.57f * 10.0f, 0.43f * 10.0f },
                        { 6.1f, 3.7f }, { 10.0f, 10.0f } }})
                    {
                        const auto bins = (frame << factor) + 1;
                        const auto actual = still::FrequencyCoefficients::prepare(controls[0], controls[1], rate, frame, bins, hard);
                        const auto reference = referencePreparation(controls[0], controls[1], rate, frame, bins, hard);
                        const auto check = [&](int bin)
                        {
                            const auto values = still::FrequencyCoefficients::atBin(actual, bin);
                            require(same(values.sharp, referencePole(reference, bin, false))
                                        && same(values.baseline, referencePole(reference, bin, true)),
                                    "Frequency coefficient bin precision differs.");
                            require(std::isfinite(values.sharp) && std::isfinite(values.baseline)
                                        && values.sharp >= 0.0f && values.sharp < 1.0f
                                        && values.baseline >= 0.0f && values.baseline < 1.0f,
                                    "Frequency coefficient is outside the stable interval.");
                            ++result.pairs;
                            result.maximumGeometryPairs += bins == 65537;
                        };
                        for (int bin = 0; bin < bins; bin += 127) check(bin);
                        for (const auto bin : { 0, 1, 2, static_cast<int>(actual.pivot),
                                                static_cast<int>(actual.pivot) + 1, bins / 2, bins - 2, bins - 1 })
                            check(bin);
                        const auto dc = still::FrequencyCoefficients::atBin(actual, 0);
                        require(same(dc.sharp, 0.0f) && same(dc.baseline, 0.0f),
                                "Maximum table endpoint must not alias the independent DC coefficient.");
                    }
        }
    }
    require(result.maximumGeometryPairs > 0, "Maximum frequency-table geometry was not tested.");
    return result;
}
}

#undef STILL_FREQUENCY_TEST_SSE2
