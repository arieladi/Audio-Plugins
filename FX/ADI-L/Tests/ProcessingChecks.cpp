#include "Dsp/ProcessingChain.h"
#include <iostream>
#include <memory>
#include <stdexcept>

namespace
{
void requireProcessing(bool condition, const char* message)
{
    if (!condition) throw std::runtime_error(message);
}

std::vector<float> render(adil::Style style, int block)
{
    adil::ChainSettings settings;
    settings.style = style;
    auto chain = std::make_unique<adil::ProcessingChain>();
    chain->prepare(48000.0, 2, block, settings);
    requireProcessing(chain->getLatencySamples() == adil::processingLatency(style, 48000.0, 1, false),
                      "Processing latency must follow the selected topology");
    std::array<std::vector<float>, 2> samples{std::vector<float>(block), std::vector<float>(block)};
    std::array<float*, 2> pointers{samples[0].data(), samples[1].data()};
    constexpr int signalLength = 96000;
    std::vector<float> result(signalLength);
    for (int start = 0; start < signalLength; start += block)
    {
        const auto count = std::min(block, signalLength - start);
        for (int frame = 0; frame < count; ++frame)
        {
            const auto position = start + frame;
            const auto sample = position < 12000 ? 0.05f : position < 72000 ? 2.0f : 0.05f;
            samples[0][frame] = samples[1][frame] = sample;
        }
        requireProcessing(chain->process(pointers.data(), pointers.data(), count), "Prepared processing must accept valid blocks");
        for (int frame = 0; frame < count; ++frame)
        {
            requireProcessing(std::isfinite(samples[0][frame]) && samples[0][frame] == samples[1][frame],
                              "Identical channels must remain finite and identical");
            result[start + frame] = samples[0][frame];
        }
    }
    requireProcessing(result[70000] > 0.5f && result[70000] <= 1.001f,
                      "Sustained overload must settle below the ceiling without muting the signal");
    chain->reset();
    for (auto& channel : samples) std::fill(channel.begin(), channel.end(), 0.0f);
    requireProcessing(chain->process(pointers.data(), pointers.data(), block), "Reset chain must accept silence");
    for (const auto& channel : samples)
        requireProcessing(std::all_of(channel.begin(), channel.end(), [](float sample) { return sample == 0.0f; }),
                          "Reset must not retain pre-reset output history");
    return result;
}
}

void runProcessingChecks()
{
    for (const auto rate : {44100.0f, 48000.0f, 192000.0f})
        for (const auto block : {1u, 7u, 127u, 256u, 1024u})
        {
            adil::FloatTarget ramp, uninterrupted;
            for (auto* target : {&ramp, &uninterrupted})
            {
                target->prepare(rate, -2.0f, 2.0f);
                target->reset(-0.75f);
                target->setTarget(1.25f, true, 20.0f);
            }
            const auto frames = ramp.remaining();
            const auto increment = 2.0f / static_cast<float>(frames);
            for (std::size_t sample = 0; sample < frames + 17; ++sample)
            {
                if (sample % block == 0) ramp.beginBlock();
                const auto expected = sample < frames ? static_cast<float>(sample) * increment - 0.75f : 1.25f;
                requireProcessing(ramp.process() == expected && uninterrupted.process() == expected,
                                  "Linear targets must not accumulate rounding drift or depend on block boundaries");
            }
            ramp.setTarget(-1.5f, true, 11.0f);
            uninterrupted.setTarget(-1.5f, true, 11.0f);
            ramp.skip(23);
            for (int sample = 0; sample < 23; ++sample) uninterrupted.process();
            requireProcessing(ramp.process() == uninterrupted.process(), "Skipping must preserve linear target position");
            ramp.setTarget(0.5f, true, 7.0f);
            uninterrupted.setTarget(0.5f, true, 7.0f);
            while (ramp.remaining() != 0)
                requireProcessing(ramp.process() == uninterrupted.process(), "Mid-ramp retargeting must preserve continuity");
            ramp.reset(-0.25f);
            requireProcessing(ramp.process() == -0.25f && ramp.remaining() == 0, "Target reset must discard prior ramp state");
        }
    adil::PeakWindow peak;
    constexpr std::size_t maximumWindow = 256;
    peak.prepare(maximumWindow);
    std::array<float, maximumWindow + 1> history{};
    std::uint32_t random = 73291;
    for (std::size_t index = 0; index < 100000; ++index)
    {
        random = random * 1664525u + 1013904223u;
        const auto sample = index % 31 == 0 ? 0.0f : static_cast<float>(random & 0xffff) / 16384.0f - 2.0f;
        const auto window = index % 1000 < 500 ? maximumWindow : (random >> 16) % (maximumWindow + 1);
        history[index % history.size()] = std::abs(sample);
        float expected = 0.0f;
        for (std::size_t age = 0; age <= std::min(index, window); ++age)
            expected = std::max(expected, history[(index - age) % history.size()]);
        requireProcessing(peak.process(sample, window) == expected, "Cached variable peak window must equal the inclusive direct maximum");
    }
    peak.reset();
    requireProcessing(peak.process(0.0f, maximumWindow) == 0.0f, "Peak reset must discard its cached query cursor");
    adil::PeakWindow blockPeak;
    blockPeak.prepare(maximumWindow);
    peak.reset();
    std::array<float, 512> inputs{}, actual{};
    for (std::size_t iteration = 0; iteration < 1024; ++iteration)
    {
        const auto frames = iteration % 257;
        const auto window = iteration % 3 == 0 ? maximumWindow : iteration % (maximumWindow + 1);
        for (std::size_t sample = 0; sample < frames; ++sample)
        {
            random = random * 1664525u + 1013904223u;
            inputs[sample] = sample % 29 == 0 ? std::numeric_limits<float>::quiet_NaN()
                : static_cast<float>(random & 0xffffu) / 16384.0f - 2.0f;
        }
        blockPeak.processBlock([&](std::size_t sample) { return inputs[sample]; }, actual.data(), 2, frames, window);
        for (std::size_t sample = 0; sample < frames; ++sample)
            requireProcessing(actual[sample * 2] == peak.process(inputs[sample], window),
                              "Block peak queries must preserve scalar history across changing windows and strides");
        const auto constant = iteration % 4 == 0 ? 8.0f : iteration % 4 == 1 ? 0.0f : 0.25f;
        blockPeak.processConstantBlock(constant, actual.data(), 2, frames, window);
        for (std::size_t sample = 0; sample < frames; ++sample)
            requireProcessing(actual[sample * 2] == peak.process(constant, window),
                              "Constant peak blocks must retain scalar history before and after falling magnitudes");
        requireProcessing(blockPeak.process(0.25f, maximumWindow) == peak.process(0.25f, maximumWindow),
                          "Scalar queries after a peak block must retain all prior samples");
        if (iteration % 127 == 0) { peak.reset(); blockPeak.reset(); }
    }
    std::array<std::vector<float>, 8> responses;
    for (std::size_t index = 0; index < responses.size(); ++index)
    {
        const auto style = static_cast<adil::Style>(index);
        responses[index] = render(style, 256);
        const auto partitioned = render(style, 127);
        // Different block grouping may change the last float bits, but not the response.
        for (std::size_t sample = 0; sample < partitioned.size(); ++sample)
        {
            const auto first = std::bit_cast<std::uint32_t>(responses[index][sample]);
            const auto second = std::bit_cast<std::uint32_t>(partitioned[sample]);
            const auto distance = first > second ? first - second : second - first;
            requireProcessing(distance <= 2, "Block partitioning must remain within two float representable values");
        }
    }
    for (std::size_t first = 0; first < responses.size(); ++first)
        for (std::size_t second = first + 1; second < responses.size(); ++second)
            requireProcessing(responses[first] != responses[second], "Each style must implement a distinct response");
    std::cout << "PASS eight distinct responses, sustained ceiling, partition round-off bound and immediate history reset\n";
}
