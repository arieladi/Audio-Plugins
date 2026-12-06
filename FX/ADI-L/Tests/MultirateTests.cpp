#include "Dsp/Multirate.h"
#include "Dsp/MultirateKernels.h"
#include "Dsp/TruePeakDetector.h"

#include <array>
#include <cstdint>
#include <iostream>

namespace
{
void requireMultirate(bool condition, const char* message)
{
    if (!condition) throw std::runtime_error(message);
}

using Channels = std::array<std::vector<float>, 3>;

Channels makeSignal()
{
    Channels signal;
    std::uint32_t random = 143829u;
    for (auto& channel : signal)
    {
        channel.resize(1031);
        for (auto& sample : channel)
        {
            random = random * 1664525u + 1013904223u;
            sample = static_cast<float>(random >> 8) / 8388608.0f - 1.0f;
        }
    }
    return signal;
}

Channels renderMultirate(double rate, int factor, int block, const Channels& signal, bool roundtrip)
{
    adil::Multirate processor;
    processor.prepare(rate, static_cast<int>(signal.size()), block, factor);
    Channels result;
    for (auto& channel : result) channel.resize(signal[0].size() * (roundtrip ? 1 : factor));
    for (std::size_t start = 0; start < signal[0].size(); start += block)
    {
        const auto frames = std::min(block, static_cast<int>(signal[0].size() - start));
        std::array<const float*, 3> input;
        std::array<float*, 3> output;
        for (std::size_t channel = 0; channel < signal.size(); ++channel)
        {
            input[channel] = signal[channel].data() + start;
            output[channel] = result[channel].data() + start * (roundtrip ? 1 : factor);
        }
        const auto upsampled = processor.upsample(input.data(), frames);
        requireMultirate(upsampled != nullptr, "Multirate must accept a prepared block");
        if (roundtrip)
            requireMultirate(processor.downsample(output.data(), frames), "Multirate must complete its pending block");
        else
        {
            for (std::size_t channel = 0; channel < signal.size(); ++channel)
                std::copy_n(upsampled[channel], frames * factor, output[channel]);
            processor.finishUpsampling();
        }
    }
    processor.reset();
    std::array<float, 3> silence{};
    std::array<float*, 3> pointers{ &silence[0], &silence[1], &silence[2] };
    requireMultirate(processor.upsample(pointers.data(), 1) != nullptr
                    && processor.downsample(pointers.data(), 1), "Multirate must process after reset");
    requireMultirate(silence == std::array<float, 3>{}, "Multirate reset must remove previous filter history");
    return result;
}

template<std::size_t NumChannels>
std::array<std::vector<float>, NumChannels> renderTruePeak(double rate, int block, float margin,
    const std::array<std::vector<float>, NumChannels>& signal, bool inPlace = false)
{
    adil::TruePeakDetector detector;
    detector.prepare(rate, static_cast<int>(signal.size()), block);
    auto result = signal;
    for (std::size_t start = 0; start < signal[0].size(); start += block)
    {
        const auto frames = std::min(block, static_cast<int>(signal[0].size() - start));
        std::array<const float*, NumChannels> input;
        std::array<float*, NumChannels> output;
        for (std::size_t channel = 0; channel < signal.size(); ++channel)
        {
            input[channel] = (inPlace ? result : signal)[channel].data() + start;
            output[channel] = result[channel].data() + start;
        }
        requireMultirate(detector.process(input.data(), output.data(), frames, margin),
                         "True-peak detector must accept a prepared block");
    }
    detector.reset();
    std::array<float, NumChannels> silence{};
    std::array<float*, NumChannels> pointers{};
    for (std::size_t ch = 0; ch < NumChannels; ++ch) pointers[ch] = &silence[ch];
    requireMultirate(detector.process(pointers.data(), pointers.data(), 1, margin),
                     "True-peak detector must process after reset");
    requireMultirate(silence == std::array<float, NumChannels>{}, "True-peak reset must remove previous detector history");
    return result;
}
}

void runMultirateTests()
{
    const auto portable = adil::multirate_detail::selectKernels(false);
    requireMultirate(portable.up == nullptr && portable.down == nullptr,
                     "Disabled multirate dispatch must retain the portable path");
    const auto selected = adil::multirate_detail::selectKernels();
    requireMultirate((selected.up != nullptr) == adil::multirate_detail::avxAvailable()
                     && (selected.down != nullptr) == adil::multirate_detail::avxAvailable(),
                     "Multirate dispatch must respect CPU and operating-system support");
    const auto signal = makeSignal();
    for (const auto rate : { 8000.0, 44100.0, 48000.0, 96000.0, 192000.0 })
        for (const auto factor : { 1, 2, 4, 8, 16, 32 })
            for (const auto roundtrip : { false, true })
            {
                const auto single = renderMultirate(rate, factor, 1, signal, roundtrip);
                requireMultirate(single == renderMultirate(rate, factor, 31, signal, roundtrip)
                                 && single == renderMultirate(rate, factor, 256, signal, roundtrip),
                                 "Paired and scalar multirate tails must be exactly block invariant");
                if (factor == 1)
                    requireMultirate(single == signal, "Disabled oversampling must preserve every input sample");
            }
    for (const auto rate : { 8000.0, 48000.0, 96000.0, 192000.0, 1536000.0 })
        for (const auto margin : { 0.0f, 0.004f })
        {
            const auto single = renderTruePeak(rate, 1, margin, signal);
            requireMultirate(single == renderTruePeak(rate, 31, margin, signal)
                             && single == renderTruePeak(rate, 256, margin, signal),
                             "True-peak phases must be exactly block invariant");
            for (const auto& channel : single)
                requireMultirate(std::all_of(channel.begin(), channel.end(), [](float sample)
                                 { return std::isfinite(sample) && sample >= 0.0f; }),
                                 "True-peak detector must produce finite nonnegative magnitudes");
        }
    std::array<std::vector<float>, 12> surround;
    for (std::size_t channel = 0; channel < surround.size(); ++channel)
    {
        surround[channel] = signal[channel % signal.size()];
        const auto gain = static_cast<float>(channel + 1) / static_cast<float>(surround.size());
        for (auto& value : surround[channel]) value *= gain;
    }
    for (const auto rate : { 44100.0, 768000.0 })
    {
        const auto scalar = renderTruePeak(rate, 1, 0.004f, surround);
        requireMultirate(renderTruePeak(rate, 127, 0.004f, surround) == scalar
                         && renderTruePeak(rate, 256, 0.004f, surround, true) == scalar,
                         "Surround true-peak must preserve each plane and its history with separate or in-place buffers");
    }
    std::cout << "PASS multirate and true-peak paired/scalar tails, odd blocks, unequal channels and reset\n";
}
