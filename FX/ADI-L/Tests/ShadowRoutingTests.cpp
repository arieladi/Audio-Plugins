#include "Dsp/ProcessingChain.h"
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <memory>
#include <limits>
#include <stdexcept>
#include <vector>

namespace
{
void requireRouting(bool condition)
{
    if (!condition) throw std::runtime_error("Prepared audio routing regression");
}

bool equalRoutingFloat(float first, float second)
{
    return std::bit_cast<std::uint32_t>(first) == std::bit_cast<std::uint32_t>(second);
}

void testHistoryClone()
{
    for (const auto capacity : {0, 1, 31, 240, 7680})
    {
        adil::SampleHistory first, second, reference;
        first.prepare(capacity);
        second.prepare(capacity);
        reference.prepare(capacity);
        for (int sample = 0; sample < capacity + 257; ++sample)
        {
            const auto value = std::sin(static_cast<float>(sample) * 0.071f);
            first.push(value);
            reference.push(value);
        }
        requireRouting(second.synchronizeStateFrom(first));
        for (int sample = 0; sample < capacity + 513; ++sample)
        {
            const auto value = sample % 7 == 0 ? -0.0f : std::cos(static_cast<float>(sample) * 0.029f);
            const auto age = static_cast<std::size_t>(sample % (capacity + 1));
            requireRouting(equalRoutingFloat(second.process(value, age), reference.process(value, age)));
        }
        second.reset();
        reference.reset();
        for (int sample = 0; sample < 257; ++sample)
            requireRouting(equalRoutingFloat(second.process(0.0f, capacity), reference.process(0.0f, capacity)));
    }
    adil::SampleHistory first, second;
    first.prepare(7);
    second.prepare(31);
    requireRouting(!second.synchronizeStateFrom(first));
}

void testConverterClone()
{
    constexpr int frames = 31;
    for (const auto factor : {1, 2, 4, 8, 16, 32})
    {
        adil::Multirate first, second;
        first.prepare(48000.0, 2, frames, factor);
        second.prepare(48000.0, 2, frames, factor);
        std::array<std::array<float, frames>, 2> input{}, firstOutput{}, secondOutput{};
        std::array<const float*, 2> inputPointers{input[0].data(), input[1].data()};
        std::array<float*, 2> firstPointers{firstOutput[0].data(), firstOutput[1].data()};
        std::array<float*, 2> secondPointers{secondOutput[0].data(), secondOutput[1].data()};
        for (int block = 0; block < 37; ++block)
        {
            constexpr std::array lengths{1, 2, 3, 4, 7, frames};
            const auto actualFrames = lengths[static_cast<std::size_t>(block) % lengths.size()];
            if (block == 20)
            {
                first.reset();
                second.reset();
            }
            const auto bytes = first.synchronizationBytes();
            requireRouting(first.upsample(inputPointers.data(), 0) != nullptr);
            requireRouting(first.downsample(firstPointers.data(), 0));
            requireRouting(second.upsample(inputPointers.data(), 0) != nullptr);
            requireRouting(second.downsample(secondPointers.data(), 0));
            requireRouting(first.synchronizationBytes() == bytes);
            for (int channel = 0; channel < 2; ++channel)
                for (int frame = 0; frame < frames; ++frame)
                    input[channel][frame] = std::sin((block * frames + frame) * (0.021f + channel * 0.017f));
            auto firstInternal = first.upsample(inputPointers.data(), actualFrames);
            requireRouting(firstInternal != nullptr);
            if (block == 12) requireRouting(!second.synchronizeStateFrom(first));
            for (int channel = 0; channel < 2; ++channel)
                for (int frame = 0; frame < actualFrames * factor; ++frame)
                    firstInternal[channel][frame] *= 0.73f;
            requireRouting(first.downsample(firstPointers.data(), actualFrames));
            if (block == 12) requireRouting(second.synchronizeStateFrom(first));
            if (block <= 12) continue;
            auto secondInternal = second.upsample(inputPointers.data(), actualFrames);
            requireRouting(secondInternal != nullptr);
            for (int channel = 0; channel < 2; ++channel)
                for (int frame = 0; frame < actualFrames * factor; ++frame)
                    secondInternal[channel][frame] *= 0.73f;
            requireRouting(second.downsample(secondPointers.data(), actualFrames));
            for (int channel = 0; channel < 2; ++channel)
                for (int frame = 0; frame < actualFrames; ++frame)
                    requireRouting(equalRoutingFloat(firstOutput[channel][frame], secondOutput[channel][frame]));
        }
    }
    adil::Multirate first, second;
    first.prepare(48000.0, 2, frames, 4);
    second.prepare(96000.0, 2, frames, 4);
    requireRouting(!second.synchronizeStateFrom(first));
}

void testHotSidechainFork(adil::Style style, int factor)
{
    constexpr int frames = 127;
    adil::ChainSettings configuration;
    configuration.style = style;
    configuration.oversampling = factor;
    configuration.truePeak = true;
    configuration.inputGainDb = 6.0f;
    configuration.outputGainDb = -0.71f;
    auto selected = std::make_unique<adil::ProcessingChain>();
    auto dual = std::make_unique<adil::ProcessingChain>();
    selected->prepare(48000.0, 2, frames, configuration);
    auto dualConfiguration = configuration;
    dualConfiguration.externalSidechain = true;
    dual->prepare(48000.0, 2, frames, dualConfiguration);
    dual->update(configuration);
    std::array<std::array<float, frames>, 2> input{}, key{}, firstOutput{}, secondOutput{};
    std::array<const float*, 2> inputPointers{input[0].data(), input[1].data()};
    std::array<const float*, 2> keyPointers{key[0].data(), key[1].data()};
    std::array<float*, 2> firstPointers{firstOutput[0].data(), firstOutput[1].data()};
    std::array<float*, 2> secondPointers{secondOutput[0].data(), secondOutput[1].data()};
    for (int block = 0; block < 96; ++block)
    {
        if (block == 20 || block == 65) configuration.dcRemoval = !configuration.dcRemoval;
        if (block == 24 || block == 72) configuration.externalSidechain = true;
        if (block == 36 || block == 84) configuration.externalSidechain = false;
        if (block == 48)
        {
            selected->reset();
            dualConfiguration = configuration;
            dualConfiguration.externalSidechain = true;
            dual->update(dualConfiguration);
            dual->reset();
        }
        selected->update(configuration);
        dual->update(configuration);
        for (int channel = 0; channel < 2; ++channel)
            for (int frame = 0; frame < frames; ++frame)
            {
                const auto position = block * frames + frame;
                input[channel][frame] = 1.7f * std::sin(position * (0.029f + channel * 0.012f)) + 0.08f;
                key[channel][frame] = block < 16 || (block >= 48 && block < 64) ? input[channel][frame]
                    : 0.71f * std::cos(position * (0.071f + channel * 0.019f));
            }
        const auto* external = block == 31 ? nullptr : keyPointers.data();
        if (block % 11 == 0 || block == 24 || block == 72)
        {
            const auto previousForks = selected->getForkCount();
            requireRouting(selected->process(inputPointers.data(), firstPointers.data(), 0, external));
            requireRouting(dual->process(inputPointers.data(), secondPointers.data(), 0, external));
            requireRouting(selected->getForkCount() == previousForks);
        }
        const auto actualFrames = block == 24 || block == 72 ? 1 : frames;
        requireRouting(selected->process(inputPointers.data(), firstPointers.data(), actualFrames, external));
        requireRouting(dual->process(inputPointers.data(), secondPointers.data(), actualFrames, external));
        requireRouting(selected->getLatencySamples() == dual->getLatencySamples());
        requireRouting(equalRoutingFloat(selected->getGainReductionDb(), dual->getGainReductionDb()));
        for (int channel = 0; channel < 2; ++channel)
            for (int frame = 0; frame < actualFrames; ++frame)
                requireRouting(equalRoutingFloat(firstOutput[channel][frame], secondOutput[channel][frame]));
        selected->serviceKernelUpdates();
        dual->serviceKernelUpdates();
    }
    requireRouting(selected->getForkCount() == (selected->isShadowAliasEligible() ? 2 : 0));
}

void testNominalByteBudget()
{
    using Chain = adil::ProcessingChain;
    requireRouting(Chain::shadowCopyByteBudget(48000.0, 256) == 357913);
    requireRouting(Chain::shadowCopyByteBudget(96000.0, 128) == 89478);
    requireRouting(Chain::shadowCopyByteBudget(48000.0, 1) == 1398);
    requireRouting(Chain::shadowCopyByteBudget(192000.0, 1) == 349);
    requireRouting(Chain::shadowCopyByteBudget(1.0, 2048) == 2 * 1024 * 1024);
    requireRouting(Chain::shadowCopyByteBudget(67108864.0, 1) == 1);
    requireRouting(Chain::shadowCopyByteBudget(67108865.0, 1) == 0);
    requireRouting(Chain::shadowCopyByteBudget(0.0, 256) == 0);
    requireRouting(Chain::shadowCopyByteBudget(-48000.0, 256) == 0);
    requireRouting(Chain::shadowCopyByteBudget(std::numeric_limits<double>::infinity(), 256) == 0);
    requireRouting(Chain::shadowCopyByteBudget(std::numeric_limits<double>::quiet_NaN(), 256) == 0);
    requireRouting(Chain::shadowCopyByteBudget(48000.0, 0) == 0);
    requireRouting(Chain::shadowCopyByteBudget(48000.0, -1) == 0);
    for (const auto factor : {4, 32})
    {
        adil::ChainSettings configuration;
        configuration.style = adil::Style::modern;
        configuration.oversampling = factor;
        configuration.truePeak = true;
        auto selected = std::make_unique<Chain>();
        selected->prepare(48000.0, 2, 1, configuration);
        const auto bytes = selected->getShadowSynchronizationBytes();
        const auto minimumFrames = static_cast<int>((bytes * 48000 + 67108863) / 67108864);
        requireRouting(minimumFrames > 1 && minimumFrames < 2048);
        selected->prepare(48000.0, 2, minimumFrames - 1, configuration);
        requireRouting(selected->getShadowSynchronizationBytes() == bytes);
        requireRouting(!selected->isShadowAliasEligible());
        selected->prepare(48000.0, 2, minimumFrames, configuration);
        requireRouting(selected->getShadowSynchronizationBytes() == bytes);
        requireRouting(selected->isShadowAliasEligible());
        requireRouting(selected->getShadowSynchronizationBudget() >= bytes);
        selected->reset();
        requireRouting(selected->isShadowAliasEligible());
    }
}

void testForkBudget()
{
    adil::ChainSettings configuration;
    configuration.style = adil::Style::modern;
    configuration.oversampling = 32;
    configuration.truePeak = true;
    auto selected = std::make_unique<adil::ProcessingChain>();
    selected->prepare(192000.0, 16, 31, configuration);
    requireRouting(!selected->isShadowAliasEligible());
    requireRouting(selected->getShadowSynchronizationBytes() > 2 * 1024 * 1024);
    std::array<std::array<float, 31>, 16> input{}, output{};
    std::array<const float*, 16> inputPointers{};
    std::array<float*, 16> outputPointers{};
    for (std::size_t channel = 0; channel < input.size(); ++channel)
    {
        inputPointers[channel] = input[channel].data();
        outputPointers[channel] = output[channel].data();
    }
    configuration.externalSidechain = true;
    selected->update(configuration);
    requireRouting(selected->process(inputPointers.data(), outputPointers.data(), 31, inputPointers.data()));
    requireRouting(selected->getForkCount() == 0);
}
}

void runShadowRoutingTests()
{
    testNominalByteBudget();
    testHistoryClone();
    testConverterClone();
    for (const auto factor : {1, 4, 32}) testHotSidechainFork(adil::Style::modern, factor);
    testHotSidechainFork(adil::Style::dynamic, 4);
    testHotSidechainFork(adil::Style::transparent, 4);
    testForkBudget();
}
