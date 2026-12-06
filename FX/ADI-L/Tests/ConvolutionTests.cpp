#include "Dsp/RealTransform.h"
#include "Dsp/FloatRealTransform.h"
#include "Dsp/UpdatingConvolver.h"
#include "Dsp/PartitionedConvolver.h"
#include <cstdint>
#include <iostream>
#include <random>
#include <stdexcept>

namespace
{
void require(bool condition, const char* message)
{
    if (!condition) throw std::runtime_error(message);
}

template<std::size_t length>
void testTransform()
{
    adil::RealTransform<length> transform;
    typename adil::RealTransform<length>::Samples input{}, output{};
    typename adil::RealTransform<length>::Spectrum spectrum{};
    std::mt19937 random(173);
    for (auto& sample : input) sample = static_cast<double>(static_cast<int>(random() % 20001) - 10000) / 7000.0;
    transform.forward(input, spectrum);
    for (std::size_t bin = 0; bin < spectrum.size(); ++bin)
    {
        std::complex<double> expected{};
        for (std::size_t sample = 0; sample < length; ++sample)
        {
            const auto phase = -2.0 * std::numbers::pi * static_cast<double>(bin * sample) / length;
            expected += input[sample] * std::complex<double>{std::cos(phase), std::sin(phase)};
        }
        require(std::abs(spectrum[bin] - expected) < 1.0e-10, "Real transform matches independent DFT");
    }
    transform.inverse(spectrum, output);
    for (std::size_t sample = 0; sample < length; ++sample)
        require(std::abs(output[sample] - input[sample]) < 1.0e-12, "Real transform inverse is normalized");
}

template<std::size_t length>
void testFloatTransform()
{
    using Transform = adil::FloatRealTransform<length>;
    Transform transform;
    typename Transform::Samples input{}, restored{};
    typename Transform::Spectrum spectrum{};
    std::mt19937 random(907);
    for (auto& value : input)
        value = static_cast<float>(static_cast<int>(random() % 20001) - 10000) / 10000.0f;
    transform.forward(input, spectrum);
    for (std::size_t bin = 0; bin <= length / 2; ++bin)
    {
        std::complex<double> expected{};
        for (std::size_t frame = 0; frame < length; ++frame)
        {
            const double phase = -2.0 * std::numbers::pi * static_cast<double>(bin * frame) / length;
            expected += static_cast<double>(input[frame]) * std::complex<double>{std::cos(phase), std::sin(phase)};
        }
        const std::complex<double> actual = bin == 0 ? std::complex<double>{spectrum[0].real(), 0.0}
            : bin == length / 2 ? std::complex<double>{spectrum[0].imag(), 0.0}
            : std::complex<double>{spectrum[bin].real(), spectrum[bin].imag()};
        require(std::abs(actual - expected) < 2.0e-6 * std::sqrt(static_cast<double>(length)),
                "Packed float transform matches an independent double DFT, including DC and Nyquist");
    }
    transform.inverse(spectrum, restored);
    for (std::size_t frame = 0; frame < length; ++frame)
        require(std::abs(restored[frame] - input[frame]) < 1.0e-6f, "Float inverse retains normalization");

    typename Transform::Samples kernel{};
    kernel[0] = 0.5f;
    kernel[1] = 0.25f;
    typename Transform::Spectrum response{}, product{};
    transform.forward(kernel, response);
    Transform::accumulateProduct(spectrum, response, product);
    Transform::accumulateProduct(spectrum, response, product);
    transform.inverse(product, restored);
    for (std::size_t frame = 0; frame < length; ++frame)
    {
        const double expected = input[frame] + 0.5 * input[(frame + length - 1) % length];
        require(std::abs(restored[frame] - expected) < 1.0e-6,
                "Accumulated packed spectra preserve circular convolution and both real endpoint bins");
    }
}

void testSpectrumProducts()
{
    using Transform = adil::RealTransform<256>;
    std::mt19937 random(271828);
    Transform::Spectrum first{}, second{}, result{}, expected{};
    for (int iteration = 0; iteration < 1000; ++iteration)
    {
        const auto sample = [&] { return static_cast<double>(static_cast<int>(random() % 20001) - 10000) / 6000.0; };
        for (std::size_t bin = 0; bin < first.size(); ++bin)
        {
            first[bin] = {sample(), sample()};
            second[bin] = {sample(), sample()};
            expected[bin] += first[bin] * second[bin];
        }
        Transform::accumulateProduct(first, second, result);
        for (std::size_t bin = 0; bin < first.size(); ++bin)
        {
            require(std::bit_cast<std::uint64_t>(result[bin].real()) == std::bit_cast<std::uint64_t>(expected[bin].real()),
                    "Spectral real accumulation retains scalar operation order");
            require(std::bit_cast<std::uint64_t>(result[bin].imag()) == std::bit_cast<std::uint64_t>(expected[bin].imag()),
                    "Spectral imaginary accumulation retains scalar operation order");
        }
    }
}

// A real DC/Nyquist pair has different accumulation semantics from bin products.
void testLongSpectrumProducts()
{
#if defined(ADIL_STEREO_AVX_OBJECT) && !defined(ADI_DSP_FORCE_SCALAR) && !defined(ADI_DISABLE_MULTIRATE_AVX)
    if (!adil::multirate_detail::avxAvailable()) return;
    using Transform = adil::FloatRealTransform<256>;
    constexpr std::size_t capacity = 29;
    std::vector<Transform::Spectrum> inputs(capacity), kernels(capacity);
    std::array<unsigned char, capacity> endpoints{};
    std::mt19937 random(9028);
    auto sample = [&] { return static_cast<float>(static_cast<int>(random() % 50001) - 25000) / 7000.0f; };
    for (std::size_t partition = 0; partition < capacity; ++partition)
    {
        endpoints[partition] = static_cast<unsigned char>(partition % 5 < 2);
        for (std::size_t bin = 0; bin < inputs[partition].size(); ++bin)
        {
            inputs[partition][bin] = (bin == 0 || !endpoints[partition])
                ? std::complex<float>{sample(), sample()} : std::complex<float>{0.0f, -0.0f};
            kernels[partition][bin] = {sample(), sample()};
        }
    }
    for (const auto newest : {0u, 8u, 28u})
        for (const auto length : {1u, 7u, 8u, 17u, 25u, 29u})
        {
            Transform::Spectrum expected{}, actual{};
            auto source = static_cast<std::size_t>(newest);
            for (std::size_t partition = 0; partition < length; ++partition)
            {
                Transform::accumulateProduct(inputs[source], kernels[partition], expected);
                source = source == 0 ? capacity - 1 : source - 1;
            }
            adil::multirate_detail::accumulateLongSpectrumAvx(inputs.data(), capacity, newest, kernels.data(),
                                                               endpoints.data(), length, actual);
            for (std::size_t bin = 0; bin < actual.size(); ++bin)
                require(std::bit_cast<std::uint64_t>(actual[bin]) == std::bit_cast<std::uint64_t>(expected[bin]),
                        "Long spectrum accumulation preserves every bin through wrapped histories");
        }
#endif
}

template<typename Filter>
void compareDirect(Filter& filter, std::span<const float> coefficients)
{
    std::mt19937 random(1771);
    std::vector<float> input(16384);
    for (auto& sample : input) sample = static_cast<float>(static_cast<int>(random() % 20001) - 10000) / 6000.0f;
    for (std::size_t frame = 0; frame < input.size(); ++frame)
    {
        double expected = 0.0;
        if (frame >= Filter::latency)
        {
            const auto delayed = frame - Filter::latency;
            for (std::size_t tap = 0; tap < coefficients.size() && tap <= delayed; ++tap)
                expected += static_cast<double>(coefficients[tap]) * input[delayed - tap];
        }
        require(std::abs(static_cast<double>(filter.process(input[frame])) - expected) < 2.0e-7,
            "Convolution retains FIR response and advertised latency");
    }
    filter.reset();
    for (std::size_t frame = 0; frame < input.size(); ++frame)
        require(filter.process(0.0f) == 0.0f, "Convolution reset removes all prior audio");
}

void testIndependentLinkedConvolution()
{
    using Filter = adil::UpdatingConvolver<>;
    Filter left, right, expectedLeft, expectedRight;
    std::array<float, 257> first{}, second{};
    for (std::size_t index = 0; index < first.size(); ++index)
    {
        first[index] = static_cast<float>(std::cos(static_cast<double>(index) * 0.075) * 0.001);
        second[index] = static_cast<float>(std::sin(static_cast<double>(index) * 0.41) * 0.001);
    }
    for (auto* filter : {&left, &right, &expectedLeft, &expectedRight})
    {
        filter->prepare(48000, 8192);
        filter->setCrossfadeSamples(171);
        require(filter->setKernel(first), "Publish initial bank");
    }
    std::mt19937 random(3626);
    std::array<float, 128> a{}, b{}, scratch{}, control{};
    for (std::size_t n = 0; n < 64; ++n)
    {
        if (n == 17 || n == 41)
            require(right.setKernel(second) && expectedRight.setKernel(second), "Publish independent right bank");
        if (n == 26 || n == 50)
            require(right.setKernel(first) && expectedRight.setKernel(first), "Restore matching coefficient bank");
        if (n == 31)
            for (auto* filter : {&left, &right, &expectedLeft, &expectedRight}) filter->reset();
        for (std::size_t i = 0; i < a.size(); ++i)
        {
            a[i] = static_cast<float>(static_cast<int>(random() % 801) - 400) / 350.0f;
            b[i] = ((n == 8 || n == 39) && i == 61) || (n > 53 && n < 59) ? -a[i] : a[i];
        }
        left.process(a, scratch);
        expectedLeft.process(a, control);
        require(scratch == control, "Independent left history");
        right.processBlock(b.size(), [&](std::size_t i) { return b[i]; }, scratch.data(), 1, &left);
        expectedRight.process(b, control);
        require(scratch == control, "A changed right sample, reset, and bank reuse retain an independent history");
    }
}

void testColdControlKernel()
{
    using Filter = adil::UpdatingConvolver<>;
    constexpr double rate = 2000000.0;
    constexpr std::size_t start = 9216, duration = 40000;
    std::vector<float> kernel(16385);
    kernel[0] = 0.2f;
    kernel[2048] = 0.3f;
    kernel[16384] = 0.5f;
    Filter filter;
    filter.prepare(rate, 65536, Filter::Startup::stagedControlKernel);
    require(filter.setKernel(kernel), "Long initial control kernel publishes");
    // A subsequent replacement's duration is independent of the initial transfer.
    filter.setCrossfadeSamples(0);
    for (std::size_t frame = 0; frame <= start + duration + Filter::latency; ++frame)
    {
        const auto weight = std::clamp((double(frame) - double(start)) / double(duration), 0.0, 1.0);
        const auto expected = (frame >= Filter::latency ? 0.2 * weight : 0.0)
                            + (frame >= Filter::latency + 2048 ? 0.3 * weight : 0.0)
                            + (frame >= Filter::latency + 16384 ? 0.5 : 0.0);
        require(std::abs(filter.process(1.0f) - expected) < 2.0e-5,
                "Initial control transfer ramps early and middle taps while the late response retains its gain");
    }
    filter.reset();
    for (std::size_t frame = 0; frame < Filter::latency; ++frame)
        require(filter.process(1.0f) == 0.0f, "Reset clears delay history");
    require(std::abs(filter.process(1.0f) - 0.2f) < 1.0e-6f, "Reset retains a settled control kernel");

    const std::array<float, 1> unity{1.0f};
    for (const auto capacity : {65535u, 65536u})
    {
        const auto startup = capacity == 65535 ? Filter::Startup::stagedControlKernel : Filter::Startup::immediate;
        filter.prepare(rate, capacity, startup);
        require(filter.setKernel(unity), "Immediate kernel publishes");
        for (std::size_t frame = 0; frame <= Filter::latency; ++frame)
            require(filter.process(1.0f) == (frame == Filter::latency ? 1.0f : 0.0f),
                    "Smaller control and ordinary large kernels are available immediately after latency");
    }
}
}

void runConvolutionTests()
{
    testColdControlKernel();
    for (const std::size_t taps : {1, 64, 65, 257})
    {
        adil::UniformPartitionedConvolver<64, adil::FloatRealTransform> reference;
        adil::UniformPartitionedConvolver<64, adil::FloatRealTransform, true> sparse;
        reference.prepare(taps);
        sparse.prepare(taps);
        std::vector<float> coefficients(taps);
        for (std::size_t tap = 0; tap < taps; ++tap)
            coefficients[tap] = static_cast<float>(std::sin(tap * 0.07) / taps);
        reference.setKernel(coefficients);
        sparse.setKernel(coefficients);
        for (std::size_t frame = 0; frame < 40000; ++frame)
        {
            if (frame == 12347) { reference.reset(); sparse.reset(); }
            if (frame == 26000) { reference.setKernel(coefficients); sparse.setKernel(coefficients); }
            const float input = frame % 9000 < 400 ? static_cast<float>(std::sin(frame * 0.17)) : 0.0f;
            require(std::bit_cast<std::uint32_t>(reference.process(input)) == std::bit_cast<std::uint32_t>(sparse.process(input)),
                    "Zero-block shortcut preserves convolution samples, silence tails, reset and kernel reload exactly");
        }
    }
    testIndependentLinkedConvolution();
    testLongSpectrumProducts();
    testFloatTransform<4>();
    testFloatTransform<8>();
    testFloatTransform<128>();
    testFloatTransform<256>();
    testFloatTransform<1024>();
    testSpectrumProducts();
    testTransform<8>();
    testTransform<128>();
    testTransform<256>();
    for (const auto length : {1, 7, 16, 17, 63, 128, 257, 1025})
    {
        std::vector<float> coefficients(static_cast<std::size_t>(length));
        for (int tap = 0; tap < length; ++tap) coefficients[tap] = static_cast<float>(std::exp(-double(tap) / length) / length);
        adil::UpdatingConvolver<128> changing;
        changing.prepare(48000.0, 2048);
        require(changing.setKernel(coefficients), "Initial kernel publishes");
        compareDirect(changing, coefficients);
        adil::UniformPartitionedConvolver<64> fixed;
        fixed.prepare(2048);
        fixed.setKernel(coefficients);
        compareDirect(fixed, coefficients);
    }
    {
        adil::UpdatingConvolver<> single, blocked;
        single.prepare(48000.0, 2048);
        blocked.prepare(48000.0, 2048);
        std::array<float, 15> first{};
        std::array<float, 177> second{};
        for (std::size_t tap = 0; tap < first.size(); ++tap)
            first[tap] = static_cast<float>(std::cos(static_cast<double>(tap) * 0.3) * 0.03);
        for (std::size_t tap = 0; tap < second.size(); ++tap)
            second[tap] = static_cast<float>(std::sin(static_cast<double>(tap) * 0.51) * 0.012);
        require(single.setKernel(first) && blocked.setKernel(first), "Short kernels publish together");
        constexpr std::array<std::size_t, 6> lengths{1, 7, 128, 291, 89, 19};
        std::size_t clock = 0;
        for (std::size_t block = 0; block < 64; ++block)
        {
            if (block == 21)
                require(single.setKernel(second) && blocked.setKernel(second), "Long kernels publish together");
            if (block == 43) { single.reset(); blocked.reset(); }
            const auto count = lengths[block % lengths.size()];
            std::array<float, 2 * 291> inPlace{};
            std::array<float, 291> expected{};
            for (std::size_t i = 0; i < count; ++i, ++clock)
            {
                const auto value = clock % 577 == 0 ? std::numeric_limits<float>::quiet_NaN()
                    : static_cast<float>(std::sin(static_cast<double>(clock) * 0.37));
                inPlace[2 * i] = value;
                inPlace[2 * i + 1] = 17.0f;
                expected[i] = single.process(value);
            }
            blocked.processBlock(count, [&](std::size_t i) { return inPlace[2 * i]; }, inPlace.data(), 2);
            for (std::size_t i = 0; i < count; ++i)
                require(std::bit_cast<std::uint32_t>(expected[i]) == std::bit_cast<std::uint32_t>(inPlace[2 * i])
                         && inPlace[2 * i + 1] == 17.0f, "Strided in-place convolution matches sample processing");
        }
    }
    std::cout << "PASS real transforms, short and partitioned convolution, latency and resets\n";
}
