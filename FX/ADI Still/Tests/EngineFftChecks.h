#pragma once

#include "EngineFftPlan.h"
#include "DirectRealFftChecks.h"
#include <future>

namespace stillTests
{
struct EngineFftResults
{
    int cases = 0;
    int fallbackCases = 0;
    int exactStagedInverseCases = 0;
    bool avxBackend = false;
    double maximumForwardRelative = 0.0;
    double maximumInverseRelative = 0.0;
    double maximumRoundtripAbsolute = 0.0;
};

inline EngineFftResults checkEngineFft()
{
    struct FloatingMode
    {
#if defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2) || defined(__SSE2__)
        unsigned int previous = _mm_getcsr();
        ~FloatingMode() { _mm_setcsr(previous); }
        void set(bool flush) const { _mm_setcsr(flush ? previous | 0x8040u : previous & ~0x8040u); }
#else
        void set(bool) const {}
#endif
    } mode;
    struct alignas(64) RealBuffer { std::array<float, still::RealFftPlan::maximumSize + 32> values {}; };
    struct alignas(64) ComplexBuffer { std::array<std::complex<float>, still::RealFftPlan::maximumSize / 2 + 40> values {}; };
    auto input = std::make_unique<RealBuffer>();
    auto output = std::make_unique<RealBuffer>();
    auto expected = std::make_unique<RealBuffer>();
    auto stagedExpected = std::make_unique<RealBuffer>();
    auto workspace = std::make_unique<RealBuffer>();
    auto scratch = std::make_unique<RealBuffer>();
    auto spectrum = std::make_unique<ComplexBuffer>();
    auto referenceSpectrum = std::make_unique<ComplexBuffer>();
    auto alias = std::make_unique<ComplexBuffer>();
    const std::complex<float> complexGuard { 12345.5f, -6789.0f };
    constexpr auto realGuard = -0.375f;
    const auto check = [](bool condition, const char* message)
    {
        if (!condition) throw std::runtime_error(message);
    };
    const auto equal = [](const void* first, const void* second, std::size_t bytes)
    {
        return std::memcmp(first, second, bytes) == 0;
    };
    still::EngineFftPlan plan, fallback(true);
    EngineFftResults result;
    result.fallbackCases = checkDirectRealFft(fallback);
    result.avxBackend = plan.usesMufftForSize(16384);
    for (const auto* backend : { &plan, &fallback })
    {
        for (int size = still::RealFftPlan::minimumSize; size <= still::RealFftPlan::maximumSize; size *= 2)
        {
            for (const int populated : { 0, size / 8, size / 2 })
            {
                std::fill_n(input->values.data(), size, 0.0f);
                for (int i = 0; i < populated; ++i)
                    input->values[static_cast<std::size_t>(i)] = static_cast<float>((i * 13) % 1231 - 615) * 0.001f;
                for (const int offset : { 0, 1 })
                {
                    auto* target = alias->values.data() + offset;
                    auto* reference = referenceSpectrum->values.data() + offset;
                    const auto binCount = size / 2 + 1;
                    std::fill_n(target + binCount, 8, complexGuard);
                    check(backend->forwardReal(input->values.data(), reference, size,
                                               workspace->values.data(), scratch->values.data()),
                          "Explicit zero-padding reference failed.");
                    auto* aliasedInput = reinterpret_cast<float*>(target);
                    std::copy_n(input->values.data(), populated, aliasedInput);
                    std::fill(aliasedInput + populated, aliasedInput + size, std::numeric_limits<float>::quiet_NaN());
                    check(backend->forwardPadded(aliasedInput, populated, target, size,
                                                 workspace->values.data(), scratch->values.data()),
                          "Padded forward FFT rejected valid aliased input.");
                    check(std::equal(target, target + size / 2 + 1, reference),
                          "Padded FFT differs from an explicit zero tail.");
                    check(std::all_of(target + binCount, target + binCount + 8,
                                      [&](auto value) { return value == complexGuard; }),
                          "Padded FFT wrote past the Nyquist bin.");
                    std::copy_n(target, binCount, spectrum->values.data());
                    auto* detectorFrame = workspace->values.data();
                    std::copy_n(input->values.data(), populated, detectorFrame);
                    std::fill(detectorFrame + populated, detectorFrame + size,
                              std::numeric_limits<float>::quiet_NaN());
                    std::fill_n(detectorFrame + size, 8, realGuard);
                    check(backend->forwardPadded(detectorFrame, populated, target, size,
                                                 detectorFrame, scratch->values.data()),
                          "Padded FFT rejected workspace input.");
                    check(equal(target, spectrum->values.data(), static_cast<std::size_t>(binCount) * sizeof(*target))
                              && std::all_of(detectorFrame + size, detectorFrame + size + 8,
                                             [&](float value) { return value == realGuard; })
                              && std::all_of(target + binCount, target + binCount + 8,
                                             [&](auto value) { return value == complexGuard; }),
                          "Workspace-input padded FFT changed the transform or exceeded its bounds.");
                }
            }
        }
    }
    for (const auto flush : { false, true })
    {
        mode.set(flush);
        for (int size = still::RealFftPlan::minimumSize; size <= still::RealFftPlan::maximumSize; size *= 2)
        {
            check(!fallback.usesMufftForSize(size), "Forced PFFFT adapter selected the AVX backend.");
            const auto count = static_cast<std::size_t>(size);
            const auto bins = count / 2 + 1;
            const auto realBytes = count * sizeof(float);
            const auto spectrumBytes = bins * sizeof(std::complex<float>);
            for (int stimulus = 0; stimulus < 7; ++stimulus)
            {
                input->values.fill(realGuard);
                output->values.fill(realGuard);
                expected->values.fill(realGuard);
                workspace->values.fill(0.125f);
                scratch->values.fill(-0.25f);
                spectrum->values.fill(complexGuard);
                referenceSpectrum->values.fill(complexGuard);
                std::uint32_t noise = 0x3c6ef372u;
                const auto random = [&]
                {
                    noise ^= noise << 13;
                    noise ^= noise >> 17;
                    noise ^= noise << 5;
                    return static_cast<float>(static_cast<double>(noise) * (2.0 / 4294967295.0) - 1.0);
                };
                for (int index = 0; index < size; ++index)
                    input->values[static_cast<std::size_t>(index)] = stimulus == 0 ? (index == 0 ? 1.0f : 0.0f)
                        : stimulus == 1 ? 0.25f : stimulus == 2 ? ((index & 1) == 0 ? 0.25f : -0.25f)
                        : stimulus == 3 ? static_cast<float>(0.1 * std::sin(index * 0.137))
                        : stimulus == 6 ? 0.0f : random() * 0.1f;
                const std::vector<float> originalInput(input->values.begin(), input->values.begin() + count);
                check(fallback.forwardReal(input->values.data(), referenceSpectrum->values.data(), size,
                                           workspace->values.data(), scratch->values.data())
                    && plan.forwardReal(input->values.data(), spectrum->values.data(), size,
                                        workspace->values.data(), scratch->values.data()),
                    "Engine FFT rejected supported forward geometry.");
                double forwardEnergy = 0.0, forwardDifference = 0.0;
                for (std::size_t bin = 0; bin < bins; ++bin)
                {
                    const auto reference = std::complex<double>(referenceSpectrum->values[bin]);
                    const auto actual = std::complex<double>(spectrum->values[bin]);
                    check(std::isfinite(actual.real()) && std::isfinite(actual.imag()), "Engine FFT forward produced nonfinite output.");
                    forwardEnergy += std::norm(reference);
                    forwardDifference += std::norm(actual - reference);
                }
                const auto forwardRelative = std::sqrt(forwardDifference / std::max(1.0e-60, forwardEnergy));
                check(forwardRelative < 2.0e-6, "Engine FFT forward relative error exceeds the existing FFT bound.");
                result.maximumForwardRelative = std::max(result.maximumForwardRelative, forwardRelative);
                check(equal(input->values.data(), originalInput.data(), realBytes)
                    && std::all_of(spectrum->values.begin() + bins, spectrum->values.end(), [&](auto value) { return value == complexGuard; }),
                    "Engine FFT forward overwrote input or positive-spectrum bounds.");
                for (const auto offset : { 0, 4 })
                {
                    alias->values.fill(complexGuard);
                    std::memcpy(static_cast<void*>(alias->values.data()), originalInput.data(), realBytes);
                    check(plan.forwardReal(reinterpret_cast<const float*>(alias->values.data()), alias->values.data() + offset,
                                           size, workspace->values.data(), scratch->values.data())
                        && equal(alias->values.data() + offset, spectrum->values.data(), spectrumBytes),
                        "Engine FFT aligned forward alias differs from disjoint operation.");
                }
                std::vector<float> unalignedInput(count + 1);
                std::copy(originalInput.begin(), originalInput.end(), unalignedInput.begin() + 1);
                check(plan.forwardReal(unalignedInput.data() + 1, alias->values.data(), size,
                                       workspace->values.data(), scratch->values.data())
                    && equal(alias->values.data(), spectrum->values.data(), spectrumBytes),
                    "Engine FFT staged unaligned input differs from aligned operation.");
                check(plan.forwardReal(input->values.data(), alias->values.data() + 1, size,
                                       workspace->values.data(), scratch->values.data())
                    && equal(alias->values.data() + 1, referenceSpectrum->values.data(), spectrumBytes),
                    "Engine FFT unaligned output fallback is not byte-identical to PFFFT.");
                std::copy(originalInput.begin(), originalInput.end(), workspace->values.begin());
                check(plan.forwardReal(workspace->values.data(), alias->values.data(), size,
                                       workspace->values.data(), scratch->values.data())
                    && equal(alias->values.data(), spectrum->values.data(), spectrumBytes),
                    "Engine FFT workspace input alias differs from disjoint operation.");
                if (stimulus == 5)
                    for (std::size_t bin = 0; bin < bins; ++bin) spectrum->values[bin] = { random(), random() };
                const std::array<std::array<float, 2>, 4> endpointImaginaries {{
                    { 0.0f, 0.0f }, { -0.0f, -0.0f }, { 0.25f, -0.5f },
                    { std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity() }
                }};
                for (const auto& endpoints : endpointImaginaries)
                {
                    spectrum->values[0].imag(endpoints[0]);
                    spectrum->values[bins - 1].imag(endpoints[1]);
                    const auto poisoned = std::vector<std::complex<float>>(spectrum->values.begin(), spectrum->values.begin() + bins);
                    check(fallback.inverseReal(spectrum->values.data(), expected->values.data(), size,
                                               workspace->values.data(), scratch->values.data())
                        && plan.inverseReal(spectrum->values.data(), output->values.data(), size,
                                            workspace->values.data(), scratch->values.data()),
                        "Engine FFT rejected supported inverse geometry.");
                    alias->values.fill(complexGuard);
                    stagedExpected->values.fill(realGuard);
                    std::copy(poisoned.begin(), poisoned.end(), alias->values.begin() + 1);
                    check(plan.inverseReal(alias->values.data() + 1, stagedExpected->values.data(), size,
                                           workspace->values.data(), scratch->values.data())
                        && equal(stagedExpected->values.data(), output->values.data(), realBytes)
                        && equal(alias->values.data() + 1, poisoned.data(), spectrumBytes)
                        && alias->values[0] == complexGuard
                        && std::all_of(alias->values.begin() + bins + 1, alias->values.end(), [&](auto value) { return value == complexGuard; })
                        && std::all_of(stagedExpected->values.begin() + count, stagedExpected->values.end(), [=](float value) { return value == realGuard; }),
                        "Engine FFT inverse direct input differs from forced unaligned staging or alters caller bounds.");
                    ++result.exactStagedInverseCases;
                    double inverseEnergy = 0.0, inverseDifference = 0.0;
                    for (std::size_t index = 0; index < count; ++index)
                    {
                        const auto actual = static_cast<double>(output->values[index]);
                        const auto reference = static_cast<double>(expected->values[index]);
                        check(std::isfinite(actual), "Engine FFT inverse did not ignore nonfinite endpoint imaginaries.");
                        inverseEnergy += reference * reference;
                        inverseDifference += (actual - reference) * (actual - reference);
                        if (stimulus != 5)
                            result.maximumRoundtripAbsolute = std::max(result.maximumRoundtripAbsolute, std::abs(actual - originalInput[index]));
                    }
                    const auto inverseRelative = std::sqrt(inverseDifference / std::max(1.0e-60, inverseEnergy));
                    check(inverseRelative < 2.0e-6, "Engine FFT inverse relative error exceeds the existing FFT bound.");
                    result.maximumInverseRelative = std::max(result.maximumInverseRelative, inverseRelative);
                    if (!plan.usesMufftForSize(size))
                        check(equal(output->values.data(), expected->values.data(), realBytes),
                              "Engine FFT small-size inverse fallback is not byte-identical to forced PFFFT.");
                    check(equal(spectrum->values.data(), poisoned.data(), spectrumBytes)
                        && std::all_of(output->values.begin() + count, output->values.end(), [=](float value) { return value == realGuard; }),
                        "Engine FFT inverse modified const input or output bounds.");
                    for (const auto offset : { 0, 8 })
                    {
                        std::copy(poisoned.begin(), poisoned.end(), alias->values.begin());
                        auto* realAlias = reinterpret_cast<float*>(alias->values.data()) + offset;
                        check(plan.inverseReal(alias->values.data(), realAlias, size, workspace->values.data(), scratch->values.data())
                            && equal(realAlias, output->values.data(), realBytes),
                            "Engine FFT aligned inverse alias differs from disjoint operation.");
                    }
                    check(plan.inverseReal(spectrum->values.data(), input->values.data() + 1, size,
                                           workspace->values.data(), scratch->values.data())
                        && equal(input->values.data() + 1, expected->values.data(), realBytes),
                        "Engine FFT unaligned inverse output fallback is not byte-identical to PFFFT.");
                    check(plan.inverseReal(spectrum->values.data(), workspace->values.data(), size,
                                           workspace->values.data(), scratch->values.data())
                        && equal(workspace->values.data(), output->values.data(), realBytes),
                        "Engine FFT workspace output alias differs from disjoint operation.");
                    std::vector<std::complex<float>> unalignedSpectrum(bins + 1);
                    std::copy(poisoned.begin(), poisoned.end(), unalignedSpectrum.begin() + 1);
                    check(plan.inverseReal(unalignedSpectrum.data() + 1, workspace->values.data(), size,
                                           workspace->values.data(), scratch->values.data())
                        && equal(workspace->values.data(), output->values.data(), realBytes),
                        "Engine FFT unaligned spectrum staging differs from aligned operation.");
                }
                check(std::all_of(workspace->values.begin() + count, workspace->values.end(), [](float value) { return value == 0.125f; })
                    && std::all_of(scratch->values.begin() + count, scratch->values.end(), [](float value) { return value == -0.25f; }),
                    "Engine FFT wrote beyond caller workspace bounds.");
                ++result.cases;
            }
        }
    }
    check(result.maximumRoundtripAbsolute < 4.0e-6, "Engine FFT roundtrip exceeds the existing FFT bound.");
    constexpr auto guardedSize = 16384;
    input->values.fill(0.375f);
    output->values.fill(-0.375f);
    spectrum->values.fill(complexGuard);
    workspace->values.fill(0.125f);
    scratch->values.fill(-0.25f);
    auto* work = workspace->values.data();
    auto* transient = scratch->values.data();
    const auto rejectForward = [&](float* source, std::complex<float>* destination, int length, float* working, float* temporary)
    {
        check(!plan.forwardReal(source, destination, length, working, temporary), "Engine FFT accepted invalid forward geometry/overlap.");
        check(!plan.forwardPadded(source, 0, destination, length, working, temporary), "Padded FFT accepted invalid forward geometry/overlap.");
    };
    const auto rejectInverse = [&](const std::complex<float>* source, float* destination, int length, float* working, float* temporary)
    {
        check(!plan.inverseReal(source, destination, length, working, temporary), "Engine FFT accepted invalid inverse geometry/overlap.");
    };
    for (const auto length : { std::numeric_limits<int>::min(), -1, 0, 1, 2048, 16385, still::RealFftPlan::maximumSize * 2 })
    {
        rejectForward(input->values.data(), spectrum->values.data(), length, work, transient);
        rejectInverse(spectrum->values.data(), output->values.data(), length, work, transient);
    }
    rejectForward(nullptr, spectrum->values.data(), guardedSize, work, transient);
    for (const int populated : { -1, guardedSize / 2 + 1 })
        check(!plan.forwardPadded(input->values.data(), populated, spectrum->values.data(), guardedSize, work, transient),
              "Padded FFT accepted an invalid input extent.");
    rejectForward(input->values.data(), nullptr, guardedSize, work, transient);
    rejectInverse(nullptr, output->values.data(), guardedSize, work, transient);
    rejectInverse(spectrum->values.data(), nullptr, guardedSize, work, transient);
    for (const auto& pair : { std::pair<float*, float*>(nullptr, transient), { work, nullptr }, { work, work },
                            { work + 1, transient }, { work, transient + 1 }, { work, work + 4 }, { work + 4, work } })
    {
        rejectForward(input->values.data(), spectrum->values.data(), guardedSize, pair.first, pair.second);
        rejectInverse(spectrum->values.data(), output->values.data(), guardedSize, pair.first, pair.second);
    }
    rejectForward(transient, spectrum->values.data(), guardedSize, work, transient);
    rejectForward(input->values.data(), reinterpret_cast<std::complex<float>*>(transient), guardedSize, work, transient);
    rejectForward(work + 4, spectrum->values.data(), guardedSize, work, transient);
    rejectForward(input->values.data(), reinterpret_cast<std::complex<float>*>(work), guardedSize, work, transient);
    rejectInverse(reinterpret_cast<std::complex<float>*>(transient), output->values.data(), guardedSize, work, transient);
    rejectInverse(spectrum->values.data(), transient, guardedSize, work, transient);
    rejectInverse(reinterpret_cast<std::complex<float>*>(work), output->values.data(), guardedSize, work, transient);
    rejectInverse(spectrum->values.data(), work + 4, guardedSize, work, transient);
    check(std::all_of(input->values.begin(), input->values.end(), [](float value) { return value == 0.375f; })
        && std::all_of(output->values.begin(), output->values.end(), [](float value) { return value == -0.375f; })
        && std::all_of(spectrum->values.begin(), spectrum->values.end(), [&](auto value) { return value == complexGuard; })
        && std::all_of(workspace->values.begin(), workspace->values.end(), [](float value) { return value == 0.125f; })
        && std::all_of(scratch->values.begin(), scratch->values.end(), [](float value) { return value == -0.25f; }),
        "Rejected Engine FFT call modified caller data.");
    const auto concurrentRender = [] (std::uint32_t seed)
    {
        FloatingMode threadMode;
        threadMode.set(true);
        still::EngineFftPlan privatePlan;
        auto real = std::make_unique<RealBuffer>();
        auto transformed = std::make_unique<ComplexBuffer>();
        auto working = std::make_unique<RealBuffer>();
        auto temporary = std::make_unique<RealBuffer>();
        std::vector<float> rendered;
        for (const auto size : { 32768, 131072 })
        {
            for (int sample = 0; sample < size; ++sample)
            {
                seed ^= seed << 13;
                seed ^= seed >> 17;
                seed ^= seed << 5;
                real->values[static_cast<std::size_t>(sample)] = static_cast<float>(0.1 * (static_cast<double>(seed) * (2.0 / 4294967295.0) - 1.0));
            }
            if (!privatePlan.forwardReal(real->values.data(), transformed->values.data(), size, working->values.data(), temporary->values.data())
                || !privatePlan.inverseReal(transformed->values.data(), real->values.data(), size, working->values.data(), temporary->values.data()))
                throw std::runtime_error("Concurrent private Engine FFT rejected valid buffers.");
            rendered.insert(rendered.end(), real->values.begin(), real->values.begin() + size);
        }
        return rendered;
    };
    const auto firstReference = concurrentRender(0x12345678u);
    const auto secondReference = concurrentRender(0x87654321u);
    auto firstTask = std::async(std::launch::async, concurrentRender, 0x12345678u);
    auto secondTask = std::async(std::launch::async, concurrentRender, 0x87654321u);
    const auto firstActual = firstTask.get();
    const auto secondActual = secondTask.get();
    check(equal(firstActual.data(), firstReference.data(), firstReference.size() * sizeof(float))
        && equal(secondActual.data(), secondReference.data(), secondReference.size() * sizeof(float)),
        "Concurrent private Engine FFT differs from sequential execution.");
    return result;
}
}
