#include "Dsp/ProcessingChain.h"
#include <memory>
#include <iostream>

static void require(bool condition, const char* message)
{
    if (!condition) throw std::runtime_error(message);
}

static void delayedOutputAutomation()
{
    adil::ChainSettings settings;
    settings.style = adil::Style::transparent;
    auto chain = std::make_unique<adil::ProcessingChain>();
    chain->prepare(48000, 2, 256, settings);
    std::array<std::array<float, 256>, 2> audio{};
    const std::array<const float*, 2> input{audio[0].data(), audio[1].data()};
    const std::array<float*, 2> output{audio[0].data(), audio[1].data()};
    const auto render = [&]
    {
        for (auto& channel : audio) channel.fill(0.01f);
        require(chain->process(input.data(), output.data(), 256), "Output processing");
    };
    for (int block = 0; block < 40; ++block) render();
    settings.outputGainDb = -6.0f;
    chain->update(settings);
    const auto latency = chain->getLatencySamples();
    auto changed = false;
    for (int block = 0; block < 50; ++block)
    {
        render();
        for (int frame = 0; frame < 256; ++frame)
        {
            const auto time = block * 256 + frame;
            if (time <= latency) require(std::abs(audio[0][frame] - 0.01f) < 1e-7f, "Output automation must share audio latency");
            if (time > latency + 2048 && audio[0][frame] < 0.009f) changed = true;
        }
    }
    require(changed, "Output automation must settle");
}

static void gainTransitionAndSidechain()
{
    adil::ChainSettings settings;
    settings.style = adil::Style::modern;
    settings.inputGainDb = 12.0f;
    auto chain = std::make_unique<adil::ProcessingChain>();
    chain->prepare(48000, 2, 256, settings);
    std::array<std::array<float, 256>, 2> audio{}, key{};
    const std::array<const float*, 2> input{audio[0].data(), audio[1].data()}, sidechain{key[0].data(), key[1].data()};
    const std::array<float*, 2> output{audio[0].data(), audio[1].data()};
    for (int block = 0; block < 500; ++block)
    {
        if (block == 375) { settings.inputGainDb = 0.0f; chain->update(settings); }
        for (int channel = 0; channel < 2; ++channel)
            for (int frame = 0; frame < 256; ++frame)
                audio[channel][frame] = 0.4f * std::sin(static_cast<float>(2.0 * std::numbers::pi * 1000.0 * (block * 256 + frame) / 48000.0));
        require(chain->process(input.data(), output.data(), 256), "Gain processing");
        for (const auto sample : audio[0]) require(std::isfinite(sample) && std::abs(sample) <= 1.000001f, "Gain automation must respect key ceiling");
    }
    settings.externalSidechain = true;
    chain->prepare(48000, 2, 256, settings);
    for (auto& channel : key) channel.fill(0.01f);
    for (int block = 0; block < 30; ++block)
    {
        for (auto& channel : audio) channel.fill(2.0f);
        require(chain->process(input.data(), output.data(), 256, sidechain.data()), "Sidechain processing");
    }
    require(audio[0][255] > 1.9f, "Quiet external key must not indiscriminately clip main audio");
}

void runTopologyTests()
{
    delayedOutputAutomation();
    gainTransitionAndSidechain();
    std::cout << "PASS latency-aligned output automation and detector-key ceiling\n";
}
