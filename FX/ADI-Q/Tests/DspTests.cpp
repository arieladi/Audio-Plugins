#include "PluginProcessor.h"
#include "Parameters.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <vector>

void runADIQEditorTests();
void runADIQPresetStoreTests();
void runADIQSpectralDynamicsTests();
void runADIQShelfFIRTests();
void runADIQFractionalSlopeTests();
void runADIQExtendedDspTests();

namespace
{
void require(bool condition, const std::string& message)
{
    if (!condition)
        throw std::runtime_error(message);
}

void set(ADIQAudioProcessor& processor, const juce::String& identifier, float value)
{
    auto* parameter = processor.parameters.getParameter(identifier);
    require(parameter != nullptr, "Missing parameter " + identifier.toStdString());
    parameter->setValueNotifyingHost(parameter->convertTo0to1(value));
}

void band(ADIQAudioProcessor& processor, const juce::String& base, float value, size_t index = 0)
{
    set(processor, ADIQAudioProcessor::bandParameterId(base, index), value);
}

void configureBell(ADIQAudioProcessor& processor, float gain = 6.0f)
{
    band(processor, zlp::PFilterStatus::kID, 2.0f);
    band(processor, zlp::PFreq::kID, 1000.0f);
    band(processor, zlp::PGain::kID, gain);
    band(processor, zlp::PQ::kID, 1.0f);
}

double energy(const std::vector<double>& values, size_t start)
{
    double result = 0.0;
    for (size_t index = start; index < values.size(); ++index)
        result += values[index] * values[index];
    return result;
}

struct Render
{
    std::array<std::vector<double>, 2> input;
    std::array<std::vector<double>, 2> output;
};

template <typename Sample = float>
Render render(ADIQAudioProcessor& processor, double rate, int preparedBlock,
              const std::vector<int>& partitions, int samples, bool bypass = false,
              double mainAmplitude = 0.1, double detectorAmplitude = 0.0,
              bool antiPhase = false, bool auxiliary = false)
{
    processor.setRateAndBufferSizeDetails(rate, preparedBlock);
    processor.prepareToPlay(rate, preparedBlock);
    const auto channels = processor.getMainBusNumOutputChannels();
    const auto totalChannels = channels + (auxiliary ? processor.getChannelCountOfBus(true, 1) : 0);
    Render result;
    for (auto& values : result.input)
        values.resize(static_cast<size_t>(samples));
    for (auto& values : result.output)
        values.resize(static_cast<size_t>(samples));
    juce::MidiBuffer midi;
    int offset = 0;
    size_t partition = 0;
    while (offset < samples)
    {
        const auto count = std::min(partitions[partition++ % partitions.size()], samples - offset);
        juce::AudioBuffer<Sample> block(totalChannels, count);
        block.clear();
        for (int index = 0; index < count; ++index)
        {
            const auto value = mainAmplitude * std::sin(2.0 * juce::MathConstants<double>::pi
                * 1000.0 * static_cast<double>(offset + index) / rate);
            for (int channel = 0; channel < channels; ++channel)
            {
                const auto sample = static_cast<Sample>(value * (antiPhase && channel == 1 ? -1.0 : 1.0));
                block.setSample(channel, index, sample);
                result.input[static_cast<size_t>(channel)][static_cast<size_t>(offset + index)] = sample;
            }
            for (int channel = channels; channel < totalChannels; ++channel)
                block.setSample(channel, index, static_cast<Sample>(detectorAmplitude
                    * std::sin(2.0 * juce::MathConstants<double>::pi * 1000.0
                        * static_cast<double>(offset + index) / rate)));
        }
        if (bypass)
            processor.processBlockBypassed(block, midi);
        else
            processor.processBlock(block, midi);
        for (int channel = 0; channel < channels; ++channel)
            for (int index = 0; index < count; ++index)
            {
                const auto value = static_cast<double>(block.getSample(channel, index));
                require(std::isfinite(value), "Non-finite output");
                result.output[static_cast<size_t>(channel)][static_cast<size_t>(offset + index)] = value;
            }
        offset += count;
    }
    return result;
}

double gainDb(const Render& result, size_t channel)
{
    const auto start = result.output[channel].size() / 2;
    return 10.0 * std::log10(energy(result.output[channel], start) / energy(result.input[channel], start));
}

void testBellBandwidth()
{
    // The input tone is 1 kHz. Move the bell to either side of it and compare
    // the settled gain against the analogue prototype, including its Q units.
    for (const auto centre : { 500.0f, 2000.0f })
        for (const auto gain : { -6.0f, 6.0f })
            for (const auto quality : { 0.5f, 1.0f, 2.0f })
            {
                auto processor = std::make_unique<ADIQAudioProcessor>();
                configureBell(*processor, gain);
                band(*processor, zlp::PFreq::kID, centre);
                band(*processor, zlp::PQ::kID, quality);
                const double ratio = 1000.0 / centre;
                const double detuning = (1.0 / ratio - ratio) * quality;
                const double stiffness = 0.5 * detuning * detuning;
                const double amplitude = std::pow(10.0, gain / 20.0);
                const double expected = 10.0 * std::log10((stiffness + amplitude) / (stiffness + 1.0 / amplitude));
                const auto result = render(*processor, 96000.0, 256, { 127, 256 }, 48000);
                require(std::abs(gainDb(result, 0) - expected) < 0.02, "Unexpected bell bandwidth in audio");
            }
}

void testInitialBellState()
{
    const auto impulse = [](bool prime, bool changeAfterPrepare) {
        auto processor = std::make_unique<ADIQAudioProcessor>();
        const auto selectBand = [&] {
            configureBell(*processor);
            band(*processor, zlp::PFreq::kID, 16000.0f);
        };
        if (!changeAfterPrepare)
            selectBand();
        processor->setRateAndBufferSizeDetails(48000.0, 128);
        processor->prepareToPlay(48000.0, 128);
        if (changeAfterPrepare)
            selectBand();
        juce::AudioBuffer<float> audio(2, 128);
        juce::MidiBuffer midi;
        audio.clear();
        if (prime)
            for (int block = 0; block < 32; ++block)
                processor->processBlock(audio, midi);
        audio.setSample(0, 0, 0.5f);
        processor->processBlock(audio, midi);
        return std::vector<float>(audio.getReadPointer(0), audio.getReadPointer(0) + audio.getNumSamples());
    };
    const auto settled = impulse(true, false);
    require(std::abs(settled.front() - 0.5f) > 0.1f, "Bell fixture must process the first sample");
    require(impulse(false, false) == settled && impulse(false, true) == settled,
            "Restored bell must begin with its configured response on the first block");
}

void testRunningPresetRecall()
{
    constexpr int frames = 127;
    auto source = std::make_unique<ADIQAudioProcessor>();
    configureBell(*source, 9.0f);
    band(*source, zlp::PFreq::kID, 1800.0f);
    juce::MemoryBlock bellState, combinedState;
    source->getStateInformation(bellState);
    band(*source, zlp::PFilterStatus::kID, 2.0f, 1);
    band(*source, zlp::PFilterType::kID, 4.0f, 1);
    band(*source, zlp::PFreq::kID, 302.0f, 1);
    source->getStateInformation(combinedState);

    const auto restore = [](ADIQAudioProcessor& processor, const juce::MemoryBlock& state) {
        processor.setStateInformation(state.getData(), static_cast<int>(state.getSize()));
    };
    const auto make = [] {
        auto processor = std::make_unique<ADIQAudioProcessor>();
        processor->setRateAndBufferSizeDetails(48000.0, frames);
        processor->prepareToPlay(48000.0, frames);
        return processor;
    };
    const auto run = [](ADIQAudioProcessor& processor, int impulsePosition) {
        juce::AudioBuffer<float> audio(2, frames);
        juce::MidiBuffer midi;
        audio.clear();
        if (impulsePosition >= 0)
            audio.setSample(0, impulsePosition, 0.5f);
        processor.processBlock(audio, midi);
        return std::vector<float>(audio.getReadPointer(0), audio.getReadPointer(0) + frames);
    };
    for (const auto* state : { &bellState, &combinedState })
    {
        auto settled = make();
        restore(*settled, *state);
        for (int i = 0; i < 96; ++i)
            run(*settled, -1);
        for (const bool running : { false, true })
        {
            auto processor = make();
            if (running)
            {
                configureBell(*processor, -5.0f);
                run(*processor, -1);
                band(*processor, zlp::PGain::kID, 3.0f);
                run(*processor, -1);
            }
            // Two loads before a callback resolve to the last committed preset.
            restore(*processor, combinedState);
            restore(*processor, *state);
            const auto actual = run(*processor, frames - 1);
            const auto expected = run(*settled, frames - 1);
            require(actual == expected, "Preset recall must take effect at the first sample after load");
            restore(*processor, *state);
            const auto tail = run(*settled, -1);
            require(std::any_of(tail.begin(), tail.end(), [](float value) { return std::abs(value) > 0.001f; })
                    && run(*processor, -1) == tail,
                    "Reapplying the current preset must preserve the sounding filter tail");
            for (int i = 0; i < 96; ++i)
                run(*settled, -1);
        }
    }
}

void testIdentityAndBlocks()
{
    for (const auto rate : { 44100.0, 48000.0, 96000.0 })
        for (const auto capacity : { 128, 256, 512, 1024, 2048, 4096 })
        {
            auto processor = std::make_unique<ADIQAudioProcessor>();
            require(processor->getParameters().size() == adiq::parameterCount, "Parameter schema count");
            const auto result = render(*processor, rate, capacity, { 0, 1, 31, 128, 256, 257, 512, 1024, 2048, 4096 },
                std::max(10000, static_cast<int>(rate / 10.0)));
            for (size_t channel = 0; channel < 2; ++channel)
                for (size_t index = 0; index < result.input[channel].size(); ++index)
                    require(std::abs(result.input[channel][index] - result.output[channel][index]) < 2.0e-7,
                        "Init must be transparent across variable and oversized blocks");
        }
    auto mono = std::make_unique<ADIQAudioProcessor>();
    auto layout = mono->getBusesLayout();
    layout.inputBuses.set(0, juce::AudioChannelSet::mono());
    layout.outputBuses.set(0, juce::AudioChannelSet::mono());
    require(mono->setBusesLayout(layout), "Mono layout");
    const auto monoResult = render<double>(*mono, 48000.0, 128, { 1, 511, 4096 }, 4800);
    require(std::abs(gainDb(monoResult, 0)) < 1.0e-10, "Double mono transparency");
    std::cout << "PASS init float/double, mono/stereo and variable 0..4096 blocks at 44.1/48/96 kHz\n";
}

void testStaticResponseAndRouting()
{
    for (const auto rate : { 44100.0, 48000.0, 96000.0 })
    {
        auto processor = std::make_unique<ADIQAudioProcessor>();
        configureBell(*processor);
        const auto result = render(*processor, rate, 128, { 257, 31, 2048 }, static_cast<int>(rate / 3.0));
        require(std::abs(gainDb(result, 0) - 6.0) < 0.15, "Bell centre gain must match requested dB");
        auto bypassed = std::make_unique<ADIQAudioProcessor>();
        configureBell(*bypassed);
        const auto bypassResult = render(*bypassed, rate, 128, { 31, 513 }, 4096, true);
        require(std::abs(gainDb(bypassResult, 0)) < 0.0001, "Host bypass transparency");
    }
    for (const auto route : { 1, 2, 3, 4 })
    {
        auto processor = std::make_unique<ADIQAudioProcessor>();
        configureBell(*processor);
        band(*processor, zlp::PLRMode::kID, static_cast<float>(route));
        const bool antiPhase = route == 4;
        const auto result = render(*processor, 48000.0, 128, { 128, 511 }, 16000, false, 0.1, 0.0, antiPhase);
        const auto leftExpected = route == 2 ? 0.0 : 6.0;
        const auto rightExpected = route == 1 ? 0.0 : 6.0;
        require(std::abs(gainDb(result, 0) - leftExpected) < 0.15, "Left/Mid/Side routing");
        require(std::abs(gainDb(result, 1) - rightExpected) < 0.15, "Right/Mid/Side routing");
    }
    std::cout << "PASS analytical centre gain, bypass and L/R/M/S routing\n";
}

template <typename Sample>
void checkMixedBandPlacement(double rate)
{
    // Three coincident bell filters make a routing error audible in the centre
    // gain. Mid and Side are independent signal components, not three serial
    // filters that should all act on every channel.
    for (const bool antiPhase : { false, true })
        for (const bool moveSideToMid : { false, true })
        {
            auto processor = std::make_unique<ADIQAudioProcessor>();
            const std::array<float, 3> gains { 3.0f, 6.0f, -9.0f };
            const std::array<float, 3> routes { 0.0f, 3.0f, 4.0f };
            for (size_t index = 0; index < gains.size(); ++index)
            {
                band(*processor, "filter_status", 2.0f, index);
                band(*processor, "freq", 1000.0f, index);
                band(*processor, "gain", gains[index], index);
                band(*processor, "q", 1.0f, index);
                band(*processor, "lr_mode", routes[index], index);
            }
            if (moveSideToMid)
            {
                auto* route = processor->parameters.getParameter("lr_mode2");
                processor->history.setValue(*route, 3.0f);
                for (size_t index = 0; index < 2; ++index)
                {
                    auto* other = processor->parameters.getParameter(
                        ADIQAudioProcessor::bandParameterId("lr_mode", index));
                    require(other->convertFrom0to1(other->getValue()) == routes[index],
                        "Changing one band's placement must preserve the other bands' placements");
                }
            }
            const auto result = render<Sample>(*processor, rate, 128, { 31, 257, 1024 },
                static_cast<int>(rate / 2.0), false, 0.01, 0.0, antiPhase);
            const double expected = moveSideToMid ? (antiPhase ? 3.0 : 0.0)
                                                  : (antiPhase ? -6.0 : 9.0);
            for (size_t channel = 0; channel < 2; ++channel)
                require(std::abs(gainDb(result, channel) - expected) < 0.15,
                    "Stereo/Mid/Side bands must affect only their assigned signal components");
            const double sign = antiPhase ? -1.0 : 1.0;
            for (size_t sample = result.output[0].size() / 2; sample < result.output[0].size(); ++sample)
                require(std::abs(result.output[0][sample] - sign * result.output[1][sample]) < 1.0e-7,
                    "Mid/Side placement must preserve a pure input component without cross-feed");
        }

    auto processor = std::make_unique<ADIQAudioProcessor>();
    const std::array<float, 3> gains { 3.0f, 6.0f, -9.0f };
    for (size_t index = 0; index < gains.size(); ++index)
    {
        band(*processor, "filter_status", 2.0f, index);
        band(*processor, "freq", 1000.0f, index);
        band(*processor, "gain", gains[index], index);
        band(*processor, "q", 1.0f, index);
        band(*processor, "lr_mode", static_cast<float>(index), index);
    }
    const auto result = render<Sample>(*processor, rate, 128, { 128, 511 },
        static_cast<int>(rate / 2.0), false, 0.01);
    require(std::abs(gainDb(result, 0) - 9.0) < 0.15
        && std::abs(gainDb(result, 1) + 6.0) < 0.15,
        "Stereo plus independent Left/Right bands must not leak their gain to the opposite channel");
}

void testMixedBandPlacement()
{
    for (const double rate : { 44100.0, 48000.0 })
    {
        checkMixedBandPlacement<float>(rate);
        checkMixedBandPlacement<double>(rate);
    }
    std::cout << "PASS mixed Stereo/Mid/Side and Stereo/Left/Right band placement in float/double at 44.1/48 kHz\n";
}

void testBlockPartitionInvariance()
{
    auto first = std::make_unique<ADIQAudioProcessor>();
    auto second = std::make_unique<ADIQAudioProcessor>();
    configureBell(*first, -9.0f);
    configureBell(*second, -9.0f);
    const auto smallBlocks = render<double>(*first, 48000.0, 128, { 128 }, 12000);
    const auto varied = render<double>(*second, 48000.0, 128, { 1, 31, 257, 4096 }, 12000);
    double maximum = 0.0;
    for (size_t index = 0; index < smallBlocks.output[0].size(); ++index)
        maximum = std::max(maximum, std::abs(smallBlocks.output[0][index] - varied.output[0][index]));
    require(maximum < 1.0e-10, "Static filter must be independent of callback partitioning");
    std::cout << "PASS static callback partition invariance\n";
}

void configureDynamics(ADIQAudioProcessor& processor)
{
    configureBell(processor, 0.0f);
    band(processor, zlp::PTargetGain::kID, -12.0f);
    band(processor, zlp::PDynamicON::kID, 1.0f);
    band(processor, zlp::PThreshold::kID, -30.0f);
    band(processor, zlp::PKneeW::kID, 6.0f);
    band(processor, zlp::PAttack::kID, 2.0f);
    band(processor, zlp::PRelease::kID, 40.0f);
    band(processor, zlp::PDynamicSmooth::kID, 0.0f);
    band(processor, zlp::PDynamicRMSLength::kID, 10.0f);
    band(processor, zlp::PDynamicRMSMix::kID, 100.0f);
}

void testDynamicsAndSidechain()
{
    auto quiet = std::make_unique<ADIQAudioProcessor>();
    auto loud = std::make_unique<ADIQAudioProcessor>();
    configureDynamics(*quiet);
    configureDynamics(*loud);
    const auto quietResult = render(*quiet, 48000.0, 128, { 128, 509 }, 24000, false, 0.001);
    const auto loudResult = render(*loud, 48000.0, 128, { 128, 509 }, 24000, false, 0.4);
    require(gainDb(quietResult, 0) > -0.5, "Quiet detector must leave gain near base");
    require(gainDb(loudResult, 0) < -7.0, "Loud detector must approach negative target gain");
    auto external = std::make_unique<ADIQAudioProcessor>();
    configureDynamics(*external);
    auto layout = external->getBusesLayout();
    layout.inputBuses.set(1, juce::AudioChannelSet::mono());
    require(external->setBusesLayout(layout), "Mono sidechain bus");
    set(*external, zlp::PExtSide::kID, 1.0f);
    const auto driven = render(*external, 96000.0, 128, { 4096, 31 }, 48000, false, 0.001, 0.4, false, true);
    require(gainDb(driven, 0) < -7.0, "External detector must drive quiet main audio");

    for (const auto& keyLayout : { juce::AudioChannelSet::mono(), juce::AudioChannelSet::stereo() })
    {
        auto spectral = std::make_unique<ADIQAudioProcessor>();
        configureDynamics(*spectral);
        auto buses = spectral->getBusesLayout();
        buses.inputBuses.set(1, keyLayout);
        require(spectral->setBusesLayout(buses), "Spectral external key layout");
        set(*spectral, zlp::PExtSide::kID, 1.0f);
        set(*spectral, "spectral_on0", 1.0f);
        set(*spectral, "spectral_auto0", 0.0f);
        set(*spectral, "spectral_density0", 0.0f);
        set(*spectral, "spectral_tilt0", 0.0f);
        const auto silentKey = render(*spectral, 48000.0, 128, { 257, 31 }, 48000, false, 0.001, 0.0, false, true);
        const auto loudKey = render<double>(*spectral, 48000.0, 128, { 257, 31 }, 48000, false, 0.001, 0.4, false, true);
        require(spectral->getLatencySamples() > 0, "External spectral key must exercise the spectral stage");
        for (size_t channel = 0; channel < 2; ++channel)
        {
            require(std::abs(gainDb(silentKey, channel)) < 0.03, "Silent spectral key must preserve quiet main audio");
            require(gainDb(loudKey, channel) < -7.0, "Loud spectral key must duck both quiet main channels");
        }
        set(*spectral, zlp::PExtSide::kID, 0.0f);
        set(*spectral, "spectral_key0", 2.0f);
        const auto explicitExternal = render<double>(*spectral, 48000.0, 128, { 257, 31 },
                                                      48000, false, 0.001, 0.4, false, true);
        require(explicitExternal.output == loudKey.output,
                "A band can select the physical key while the ordinary detector uses the programme");
        set(*spectral, zlp::PExtSide::kID, 1.0f);
        set(*spectral, "spectral_key0", 1.0f);
        const auto explicitInternal = render<double>(*spectral, 48000.0, 128, { 257, 31 },
                                                      48000, false, 0.001, 0.4, false, true);
        require(std::abs(gainDb(explicitInternal, 0)) < 0.03 && std::abs(gainDb(explicitInternal, 1)) < 0.03,
                "An internally keyed band must ignore a loud global sidechain");
        buses.inputBuses.set(1, juce::AudioChannelSet::disabled());
        require(spectral->setBusesLayout(buses), "Disable the physical detector bus");
        set(*spectral, "spectral_key0", 2.0f);
        const auto disconnected = render(*spectral, 48000.0, 128, { 257, 31 }, 48000, false, 0.4);
        require(std::abs(gainDb(disconnected, 0)) < 0.03 && std::abs(gainDb(disconnected, 1)) < 0.03,
                "A disconnected spectral key must release even with loud programme input");
    }
    std::cout << "PASS level-dependent dynamics, external key, and full-processor spectral key routing\n";
}

void testPhaseModes()
{
    for (const auto rate : { 44100.0, 48000.0, 96000.0 })
        for (int mode = 0; mode < 6; ++mode)
        {
            auto processor = std::make_unique<ADIQAudioProcessor>();
            configureBell(*processor, -6.0f);
            set(*processor, zlp::PFilterStructure::kID, static_cast<float>(mode));
            const auto result = render(*processor, rate, 128, { 31, 4096, 257 }, static_cast<int>(rate));
            require(std::abs(gainDb(result, 0) + 6.0) < 0.7, "Processing mode centre response");
            for (const auto value : result.output[0])
                require(std::abs(value) < 1.0, "Processing modes remain bounded");
        }
    std::cout << "PASS six processing structures at 44.1/48/96 kHz\n";
}

void testReprepareLifecycle()
{
    auto processor = std::make_unique<ADIQAudioProcessor>();
    configureBell(*processor, -6.0f);
    set(*processor, zlp::PFilterStructure::kID, 5.0f);
    render(*processor, 48000.0, 128, { 4096 }, 24000);
#if JUCE_MODAL_LOOPS_PERMITTED
    juce::MessageManager::getInstance()->runDispatchLoopUntil(10);
    require(processor->getLatencySamples() == 8192, "Linear phase reports FFT latency");
#endif
    set(*processor, zlp::PFilterStructure::kID, 0.0f);
    const auto minimum = render(*processor, 96000.0, 128, { 31, 4096 }, 24000);
    require(std::abs(gainDb(minimum, 0) + 6.0) < 0.15, "Active band survives sample-rate reprepare");
#if JUCE_MODAL_LOOPS_PERMITTED
    juce::MessageManager::getInstance()->runDispatchLoopUntil(10);
    require(processor->getLatencySamples() == 0, "Minimum phase reprepare clears prior FIR latency");
#endif
    configureDynamics(*processor);
    const auto dynamic = render(*processor, 44100.0, 128, { 31, 2048 }, 22050, false, 0.4);
    require(gainDb(dynamic, 0) < -7.0, "Dynamics survive repeated prepare and rate changes");
    std::cout << "PASS repeated prepare, sample-rate changes and phase latency lifecycle\n";
}

void testStateValidation()
{
    auto processor = std::make_unique<ADIQAudioProcessor>();
    configureBell(*processor, 7.0f);
    band(*processor, zlp::PFreq::kID, 1234.5f);
    band(*processor, zlp::PQ::kID, 2.345f);
    const auto expectedFrequency = processor->parameters.getRawParameterValue("freq0")->load();
    const auto expectedQ = processor->parameters.getRawParameterValue("q0")->load();
    juce::MemoryBlock original;
    processor->getStateInformation(original);
    band(*processor, zlp::PGain::kID, -3.0f);
    band(*processor, zlp::PFreq::kID, 9000.0f);
    band(*processor, zlp::PQ::kID, 0.707f);
    processor->setStateInformation(original.getData(), static_cast<int>(original.getSize()));
    require(std::abs(processor->parameters.getRawParameterValue("gain0")->load() - 7.0f) < 0.001f,
        "State roundtrip");
    require(processor->parameters.getRawParameterValue("freq0")->load() == expectedFrequency
        && processor->parameters.getRawParameterValue("q0")->load() == expectedQ,
        "Nonlinear physical parameter state roundtrip");
    const auto originalText = juce::String::fromUTF8(static_cast<const char*>(original.getData()),
        static_cast<int>(original.getSize()));
    auto base = juce::JSON::parse(originalText);
    auto validateRejected = [&](const juce::String& text)
    {
        processor->setStateInformation(text.toRawUTF8(), static_cast<int>(text.getNumBytesAsUTF8()));
        require(std::abs(processor->parameters.getRawParameterValue("gain0")->load() - 7.0f) < 0.001f,
            "Invalid state must not change any parameters");
    };
    validateRejected("not json");
    validateRejected("{\"format\":\"ADI-Q-State\",\"version\":999,\"parameters\":[]}");
    auto* entries = base.getDynamicObject()->getProperty("parameters").getArray();
    require(entries != nullptr, "State array exists");
    auto legacy = juce::JSON::parse(originalText);
    legacy.getDynamicObject()->setProperty("version", 1);
    auto* legacyEntries = legacy.getDynamicObject()->getProperty("parameters").getArray();
    legacyEntries->removeRange(adiq::legacyParameterCount, legacyEntries->size() - adiq::legacyParameterCount);
    band(*processor, "spectral_on", 1.0f);
    band(*processor, "slope", 17.5f);
    const auto legacyText = juce::JSON::toString(legacy);
    processor->setStateInformation(legacyText.toRawUTF8(), static_cast<int>(legacyText.getNumBytesAsUTF8()));
    require(processor->parameters.getRawParameterValue("spectral_on0")->load() == 0.0f
        && processor->parameters.getRawParameterValue("slope0")->load() == -1.0f,
        "Version 1 state migration defaults appended parameters");
    entries->getReference(0).getDynamicObject()->setProperty("id", "unknown_parameter");
    validateRejected(juce::JSON::toString(base));
    base = juce::JSON::parse(originalText);
    entries = base.getDynamicObject()->getProperty("parameters").getArray();
    entries->getReference(0).getDynamicObject()->setProperty("value", 0.5);
    validateRejected(juce::JSON::toString(base));
    base = juce::JSON::parse(originalText);
    entries = base.getDynamicObject()->getProperty("parameters").getArray();
    entries->getReference(0).getDynamicObject()->setProperty("value", 1.0e30);
    validateRejected(juce::JSON::toString(base));
    base = juce::JSON::parse(originalText);
    entries = base.getDynamicObject()->getProperty("parameters").getArray();
    entries->getReference(1).getDynamicObject()->setProperty("id",
        entries->getReference(0).getDynamicObject()->getProperty("id"));
    validateRejected(juce::JSON::toString(base));
    validateRejected(juce::String::repeatedString("[", 32) + juce::String::repeatedString("]", 32));
    validateRejected(juce::String::repeatedString(" ", 131073));
    std::cout << "PASS versioned bounded state, unknown/duplicate IDs, range and depth rejection\n";
}

void testSpectrumTap()
{
    auto processor = std::make_unique<ADIQAudioProcessor>();
    processor->setSpectrumEnabled(true);
    render(*processor, 48000.0, 128, { 128 }, 2048);
    std::array<float, 2048> input {}, output {};
    require(processor->popSpectrum(input.data(), output.data(), 2048) == 2048, "Spectrum feed sample count");
    for (size_t index = 0; index < input.size(); ++index)
        require(input[index] == output[index], "Init spectrum before/after equality");
    require(processor->popSpectrum(input.data(), output.data(), 2048) == 0, "Spectrum feed drained");
    render(*processor, 48000.0, 128, { 128 }, 2048, false, 0.1, 0.0, true);
    std::array<float, 2048> inputRight {}, outputRight {};
    require(processor->popStereoSpectrum(input.data(), inputRight.data(), output.data(), outputRight.data(), 2048)
        == 2048, "Stereo spectrum feed sample count");
    double stereoPower = 0.0;
    for (size_t index = 0; index < input.size(); ++index)
    {
        require(input[index] == -inputRight[index] && output[index] == -outputRight[index],
            "Stereo spectrum preserves opposite-phase channels separately");
        stereoPower += static_cast<double>(input[index]) * input[index]
            + static_cast<double>(inputRight[index]) * inputRight[index];
    }
    require(stereoPower > 1.0, "Anti-phase audio must remain available to the stereo analyzer");
    processor->setSpectrumEnabled(false);
    std::cout << "PASS nonblocking stereo spectrum feed including anti-phase audio\n";
}

void testEditorTeardownReleasesSolo()
{
    auto processor = std::make_unique<ADIQAudioProcessor>();
    configureBell(*processor, 6.0f);
    {
        std::unique_ptr<juce::AudioProcessorEditor> editor(processor->createEditor());
        processor->getController().setSoloWholeIdx(0);
    }
    const auto result = render(*processor, 48000.0, 128, { 128 }, 16000);
    require(std::abs(gainDb(result, 0) - 6.0) < 0.15,
        "Closing the editor during audition must restore the main signal path");
    std::cout << "PASS editor teardown releases band audition\n";
}
}

void runADIQCutAutomationTests();
void runADIQBellAutomationTests();
void runADIQResponsePlotTests();
void runADIQPopupPlacementTests();
void runADIQNodeDragTests();
void runADIQGestureStateTests();
void runRendererTests();
void runADIQGestureRestoreTests();
void runADIQUiTimingTests();
void runADIQModeTests();
void runADIQInputPriorityTests();
void runADIQFramePresentationTests();
void runADIQFrequencyTextTests();
void runADIQInfoCardTests();
void runADIQDisplayRangeTests();
void runADIQGraphLayoutTests();
void runADIQGraphGridTests();
void runADIQMidiLearnTests();
void runADIQPianoScaleTests();
void runADIQParameterStateTests();
void runADIQNumericEntryTests();
void runADIQGraphPaintTests();
void runADIQEditorReopenTests();
void runADIQGestureScopeTests();

int main()
{
    juce::ScopedJuceInitialiser_GUI initialise;
    try
    {
        static_assert(JUCE_MAJOR_VERSION == 9 && JUCE_MINOR_VERSION == 0 && JUCE_BUILDNUMBER == 6);
        std::cout << "ADI-Q " << JucePlugin_VersionString << " / " << juce::SystemStats::getJUCEVersion() << '\n';
        runRendererTests();
        runADIQGestureRestoreTests();
        runADIQUiTimingTests();
        runADIQInputPriorityTests();
        runADIQEditorReopenTests();
        runADIQFramePresentationTests();
        runADIQFrequencyTextTests();
        runADIQInfoCardTests();
        runADIQGestureScopeTests();
        runADIQDisplayRangeTests();
        runADIQGraphLayoutTests();
        runADIQGraphGridTests();
        runADIQMidiLearnTests();
        runADIQPianoScaleTests();
        runADIQParameterStateTests();
        runADIQNumericEntryTests();
        runADIQGraphPaintTests();
        runADIQModeTests();
        testIdentityAndBlocks();
        testStaticResponseAndRouting();
        testBellBandwidth();
        testInitialBellState();
        testRunningPresetRecall();
        testMixedBandPlacement();
        testBlockPartitionInvariance();
        testDynamicsAndSidechain();
        testPhaseModes();
        testReprepareLifecycle();
        testStateValidation();
        testSpectrumTap();
        testEditorTeardownReleasesSolo();
        runADIQSpectralDynamicsTests();
        runADIQShelfFIRTests();
        runADIQFractionalSlopeTests();
        runADIQExtendedDspTests();
        runADIQCutAutomationTests();
        runADIQBellAutomationTests();
        runADIQPresetStoreTests();
        runADIQEditorTests();
        runADIQResponsePlotTests();
        runADIQPopupPlacementTests();
        runADIQNodeDragTests();
        runADIQGestureStateTests();
        std::cout << "PASS ADI-Q self-contained checks\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << "FAIL " << error.what() << '\n';
        return 1;
    }
}
