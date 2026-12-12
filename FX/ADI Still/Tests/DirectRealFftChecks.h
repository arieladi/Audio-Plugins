#pragma once

#include "RealFftPlan.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <stdexcept>
#include <utility>
#include <vector>

#if defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2) || defined(__SSE2__)
#include <xmmintrin.h>
#define STILL_TEST_DIRECT_FFT_MXCSR 1
#else
#define STILL_TEST_DIRECT_FFT_MXCSR 0
#endif

namespace stillTests
{
template<typename Plan> int checkDirectRealFft(const Plan& plan)
{
    struct FloatingMode
    {
#if STILL_TEST_DIRECT_FFT_MXCSR
        unsigned int previous = _mm_getcsr();
        ~FloatingMode() { _mm_setcsr(previous); }
        void set(bool flush) const { _mm_setcsr(flush ? previous | 0x8040u : previous & ~0x8040u); }
#else
        void set(bool) const {}
#endif
    } mode;
    struct alignas(16) Workspace
    {
        std::array<float, still::RealFftPlan::maximumSize + 16> values {};
    };
    auto workspace = std::make_unique<Workspace>();
    auto scratch = std::make_unique<Workspace>();
    auto alignedReal = std::make_unique<Workspace>();
    struct alignas(16) Spectrum
    {
        std::array<std::complex<float>, still::RealFftPlan::maximumSize / 2 + 18> values {};
    };
    auto alignedSpectrum = std::make_unique<Spectrum>();
    const auto& referencePlan = still::RealFftPlan::shared();
    const auto check = [](bool condition, const char* message)
    {
        if (!condition) throw std::runtime_error(message);
    };
    const auto equal = [](const void* actual, const void* expected, std::size_t bytes)
    {
        return std::memcmp(actual, expected, bytes) == 0;
    };
    const std::complex<float> spectrumGuard { 12345.5f, -6789.0f };
    int cases = 0;
    for (const auto flush : { false, true })
    {
        mode.set(flush);
        for (int size = still::RealFftPlan::minimumSize; size <= still::RealFftPlan::maximumSize; size *= 2)
            for (int stimulus = 0; stimulus < 5; ++stimulus)
            {
                const auto count = static_cast<std::size_t>(size);
                const auto bins = count / 2 + 1;
                std::vector<float> input(count + 8, 0.375f);
                std::vector<std::complex<float>> expected(count + 8, spectrumGuard);
                std::uint32_t state = 0x9b05688cu;
                for (std::size_t index = 0; index < count; ++index)
                {
                    state ^= state << 13;
                    state ^= state >> 17;
                    state ^= state << 5;
                    const auto noise = static_cast<float>(static_cast<double>(state) * (2.0 / 4294967295.0) - 1.0);
                    const auto value = stimulus == 0 ? (index == 0 ? 1.0f : 0.0f)
                        : stimulus == 1 ? 1.0f : stimulus == 2 ? (index % 2 == 0 ? 1.0f : -1.0f)
                        : stimulus == 3 ? noise
                        : static_cast<float>(0.5 * std::sin(6.283185307179586 * 37.0 * index / count)) + 0.125f * noise;
                    input[index + 1] = value;
                    expected[index] = { value, 0.0f };
                }
                const auto originalInput = input;
                workspace->values.fill(0.125f);
                scratch->values.fill(-0.25f);
                check(referencePlan.perform(expected.data(), size, false, workspace->values.data(), scratch->values.data(), false),
                      "Reference real FFT rejected supported forward geometry.");
                std::vector<std::complex<float>> actual(bins + 8, spectrumGuard);
                check(plan.forwardReal(input.data() + 1, actual.data() + 1, size, workspace->values.data(), scratch->values.data()),
                      "Direct real FFT rejected supported unaligned input/output.");
                check(equal(actual.data() + 1, expected.data(), bins * sizeof(actual[0])),
                      "Direct real FFT positive bins differ from the previous transform path.");
                check(actual.front() == spectrumGuard
                      && std::all_of(actual.begin() + 1 + bins, actual.end(), [&](auto value) { return value == spectrumGuard; })
                      && equal(input.data(), originalInput.data(), input.size() * sizeof(float)),
                      "Direct forward FFT overwrote a sentinel or read-only input.");
                const auto originalSpectrum = actual;
                alignedReal->values.fill(0.375f);
                alignedSpectrum->values.fill(spectrumGuard);
                std::copy(input.begin() + 1, input.begin() + 1 + count, alignedReal->values.begin());
                check(plan.forwardReal(alignedReal->values.data(), alignedSpectrum->values.data(), size,
                                       workspace->values.data(), scratch->values.data())
                      && equal(alignedSpectrum->values.data(), originalSpectrum.data() + 1, bins * sizeof(actual[0]))
                      && equal(alignedReal->values.data(), input.data() + 1, count * sizeof(float)),
                      "Aligned out-of-place forward FFT differs from the previous path or modified input.");
                check(referencePlan.perform(expected.data(), size, true, workspace->values.data(), scratch->values.data()),
                      "Reference real FFT rejected supported inverse geometry.");
                std::vector<float> inverse(count + 8, -0.375f), expectedReal(count);
                for (std::size_t index = 0; index < count; ++index) expectedReal[index] = expected[index].real();
                check(plan.inverseReal(alignedSpectrum->values.data(), alignedReal->values.data(), size,
                                       workspace->values.data(), scratch->values.data())
                      && equal(alignedReal->values.data(), expectedReal.data(), count * sizeof(float))
                      && equal(alignedSpectrum->values.data(), originalSpectrum.data() + 1, bins * sizeof(actual[0]))
                      && std::all_of(alignedReal->values.begin() + count, alignedReal->values.end(), [](float value) { return value == 0.375f; })
                      && std::all_of(alignedSpectrum->values.begin() + bins, alignedSpectrum->values.end(), [&](auto value) { return value == spectrumGuard; }),
                      "Aligned out-of-place inverse FFT differs from the previous path or overwrote bounds/input.");
                check(plan.inverseReal(actual.data() + 1, inverse.data() + 1, size, workspace->values.data(), scratch->values.data()),
                      "Direct real FFT rejected supported inverse geometry.");
                check(equal(inverse.data() + 1, expectedReal.data(), count * sizeof(float)),
                      "Direct real FFT inverse differs from the previous transform path.");
                check(inverse.front() == -0.375f
                      && std::all_of(inverse.begin() + 1 + count, inverse.end(), [](float value) { return value == -0.375f; })
                      && equal(actual.data(), originalSpectrum.data(), actual.size() * sizeof(actual[0])),
                      "Direct inverse FFT overwrote a sentinel or read-only spectrum.");
                std::copy(input.begin() + 1, input.begin() + 1 + count, workspace->values.begin());
                check(plan.forwardReal(workspace->values.data(), actual.data() + 1, size, workspace->values.data(), scratch->values.data())
                      && equal(actual.data(), originalSpectrum.data(), actual.size() * sizeof(actual[0])),
                      "Direct real FFT input/workspace alias differs from disjoint operation.");
                check(plan.inverseReal(actual.data() + 1, workspace->values.data(), size, workspace->values.data(), scratch->values.data())
                      && equal(workspace->values.data(), expectedReal.data(), count * sizeof(float)),
                      "Direct real FFT output/workspace alias differs from disjoint operation.");
                for (const auto offset : { 0, 3 })
                {
                    std::vector<std::complex<float>> alias(count + 16, spectrumGuard);
                    auto* realAlias = reinterpret_cast<float*>(alias.data());
                    std::copy(input.begin() + 1, input.begin() + 1 + count, realAlias);
                    check(plan.forwardReal(realAlias, alias.data() + offset, size, workspace->values.data(), scratch->values.data())
                          && equal(alias.data() + offset, originalSpectrum.data() + 1, bins * sizeof(alias[0])),
                          "Direct forward FFT overlapping input/output differs from disjoint operation.");
                    std::copy(originalSpectrum.begin() + 1, originalSpectrum.begin() + 1 + bins, alias.begin());
                    check(plan.inverseReal(alias.data(), realAlias + offset, size, workspace->values.data(), scratch->values.data())
                          && equal(realAlias + offset, expectedReal.data(), count * sizeof(float)),
                          "Direct inverse FFT overlapping input/output differs from disjoint operation.");
                }
                check(std::all_of(workspace->values.begin() + count, workspace->values.end(), [](float value) { return value == 0.125f; })
                      && std::all_of(scratch->values.begin() + count, scratch->values.end(), [](float value) { return value == -0.25f; }),
                      "Direct real FFT overwrote aligned workspace bounds.");
                ++cases;
            }
    }
    constexpr auto size = still::RealFftPlan::minimumSize;
    std::vector<float> input(static_cast<std::size_t>(size + 16), 0.375f);
    std::vector<std::complex<float>> output(static_cast<std::size_t>(size + 16), spectrumGuard);
    const auto originalInput = input;
    const auto originalOutput = output;
    workspace->values.fill(0.125f);
    scratch->values.fill(-0.25f);
    auto* work = workspace->values.data();
    auto* temporary = scratch->values.data();
    const auto rejectForward = [&](const float* source, std::complex<float>* destination, int length, float* working, float* transient)
    {
        check(!plan.forwardReal(source, destination, length, working, transient), "Direct forward FFT accepted invalid geometry or overlap.");
    };
    const auto rejectInverse = [&](const std::complex<float>* source, float* destination, int length, float* working, float* transient)
    {
        check(!plan.inverseReal(source, destination, length, working, transient), "Direct inverse FFT accepted invalid geometry or overlap.");
    };
    for (const auto length : { std::numeric_limits<int>::min(), -1, 0, 1, 2048, 4097, still::RealFftPlan::maximumSize * 2 })
    {
        rejectForward(input.data(), output.data(), length, work, temporary);
        rejectInverse(output.data(), input.data(), length, work, temporary);
    }
    rejectForward(nullptr, output.data(), size, work, temporary);
    rejectForward(input.data(), nullptr, size, work, temporary);
    rejectInverse(nullptr, input.data(), size, work, temporary);
    rejectInverse(output.data(), nullptr, size, work, temporary);
    for (const auto& pair : { std::pair<float*, float*>(nullptr, temporary), { work, nullptr }, { work, work },
                            { work + 1, temporary }, { work, temporary + 1 }, { work, work + 4 }, { work + 4, work } })
    {
        rejectForward(input.data(), output.data(), size, pair.first, pair.second);
        rejectInverse(output.data(), input.data(), size, pair.first, pair.second);
    }
    rejectForward(temporary, output.data(), size, work, temporary);
    rejectForward(input.data(), reinterpret_cast<std::complex<float>*>(temporary), size, work, temporary);
    rejectForward(work + 4, output.data(), size, work, temporary);
    rejectForward(input.data(), reinterpret_cast<std::complex<float>*>(work), size, work, temporary);
    rejectForward(input.data(), reinterpret_cast<std::complex<float>*>(work + 4), size, work, temporary);
    rejectInverse(reinterpret_cast<std::complex<float>*>(temporary), input.data(), size, work, temporary);
    rejectInverse(output.data(), temporary, size, work, temporary);
    rejectInverse(reinterpret_cast<std::complex<float>*>(work), input.data(), size, work, temporary);
    rejectInverse(reinterpret_cast<std::complex<float>*>(work + 4), input.data(), size, work, temporary);
    rejectInverse(output.data(), work + 4, size, work, temporary);
    check(equal(input.data(), originalInput.data(), input.size() * sizeof(float))
          && equal(output.data(), originalOutput.data(), output.size() * sizeof(output[0]))
          && std::all_of(workspace->values.begin(), workspace->values.end(), [](float value) { return value == 0.125f; })
          && std::all_of(scratch->values.begin(), scratch->values.end(), [](float value) { return value == -0.25f; }),
          "Rejected direct real FFT call modified caller memory.");
    return cases;
}

inline int checkDirectRealFft()
{
    return checkDirectRealFft(still::RealFftPlan::shared());
}
}

#undef STILL_TEST_DIRECT_FFT_MXCSR
