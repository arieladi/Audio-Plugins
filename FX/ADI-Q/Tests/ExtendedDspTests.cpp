#include "PluginProcessor.h"
#include "FractionalSlope.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <memory>
#include <numbers>
#include <stdexcept>
#include <type_traits>
#include <vector>

namespace
{
void requireExtended(bool condition, const char* message)
{
    if (!condition)
        throw std::runtime_error(message);
}

template <typename FloatType, zldsp::compressor::SState followerState>
double testDynamicGainArithmetic()
{
    constexpr std::size_t sampleCount = 2048;
    constexpr auto gainScale = static_cast<FloatType>(0.16609640474436813 * 0.5);
    constexpr std::array<std::array<double, 2>, 7> gainPairs {{
        {{ -30.0, 30.0 }}, {{ 30.0, -30.0 }}, {{ -30.0, -30.0 }},
        {{ 30.0, 30.0 }}, {{ 0.0, -12.0 }}, {{ -6.25, 9.375 }}, {{ 0.0, 0.0 }}
    }};
    double maximumRelativeError = 0.0;
    for (const auto sampleRate : { 44100.0, 48000.0, 96000.0 })
        for (const auto& gainPair : gainPairs)
            for (const auto gainCount : { std::size_t(1), std::size_t(2), std::size_t(4), std::size_t(8) })
                for (const bool useRms : { false, true })
                {
                    zldsp::filter::DynamicSideHandler<FloatType> candidate, reference;
                    auto baseGain = gainPair[0];
                    auto targetGain = gainPair[1];
                    for (auto* handler : { &candidate, &reference })
                    {
                        handler->prepare(sampleRate, 0.1);
                        handler->setBaseGain(baseGain);
                        handler->setTargetGain(targetGain);
                        handler->setThreshold(static_cast<FloatType>(-24.0));
                        handler->setKnee(static_cast<FloatType>(12.0));
                        handler->setRMSLength(useRms ? 0.003 : 0.0);
                        handler->setRMSMix(static_cast<FloatType>(0.65));
                        handler->getFollower().setAttack(static_cast<FloatType>(gainCount == 1 ? 0.0 : 0.25 * gainCount));
                        handler->getFollower().setRelease(static_cast<FloatType>(gainCount == 1 ? 0.0 : 5.0 * gainCount));
                        handler->getFollower().setSmooth(static_cast<FloatType>(0.375));
                    }
                    std::array<std::array<FloatType, sampleCount>, 2> candidateBuffer {}, referenceBuffer {};
                    std::uint32_t noiseState = 0x7e149a31u;
                    for (std::size_t sample = 0; sample < sampleCount; ++sample)
                    {
                        noiseState = noiseState * 1664525u + 1013904223u;
                        const auto noise = static_cast<double>(noiseState >> 8) / 8388608.0 - 1.0;
                        const auto segment = (sample / 128) % 5;
                        const auto amplitude = segment == 0 ? 0.0 : segment == 1 ? 0.001 : segment == 2 ? 0.06 : 0.8;
                        const auto carrier = segment == 4 ? noise
                            : std::sin(2.0 * std::numbers::pi * 997.0 * static_cast<double>(sample) / sampleRate);
                        candidateBuffer[0][sample] = static_cast<FloatType>(amplitude * carrier);
                        candidateBuffer[1][sample] = static_cast<FloatType>(amplitude * (0.7 * carrier + 0.3 * noise));
                    }
                    referenceBuffer = candidateBuffer;
                    for (std::size_t offset = 0; offset < sampleCount;)
                    {
                        const auto count = std::min(std::size_t(257), sampleCount - offset);
                        if (offset == 1028)
                        {
                            std::swap(baseGain, targetGain);
                            for (auto* handler : { &candidate, &reference })
                            {
                                handler->setBaseGain(baseGain);
                                handler->setTargetGain(targetGain);
                            }
                        }
                        std::array<FloatType*, 2> candidateChannels {
                            candidateBuffer[0].data() + offset, candidateBuffer[1].data() + offset
                        };
                        std::array<FloatType*, 2> referenceChannels {
                            referenceBuffer[0].data() + offset, referenceBuffer[1].data() + offset
                        };
                        candidate.process(candidateChannels, count);
                        reference.process(referenceChannels, count);
                        candidate.template processToGainLinear<followerState>(candidateChannels[0], count, gainCount);
                        const auto scale = gainScale / static_cast<FloatType>(gainCount);
                        const auto multiplier = (targetGain - baseGain) * scale;
                        const auto addition = baseGain * scale;
                        for (std::size_t sample = 0; sample < count; ++sample)
                        {
                            const auto envelope = reference.getFollower().template processSample<followerState>(referenceChannels[0][sample]);
                            const auto expected = static_cast<FloatType>(std::exp2(std::fma(multiplier, envelope, addition)));
                            const auto actual = candidateChannels[0][sample];
                            requireExtended(std::isfinite(actual) && actual > 0, "Dynamic gain conversion produced invalid gain");
                            const auto relativeError = std::abs(static_cast<double>(actual) - expected) / expected;
                            maximumRelativeError = std::max(maximumRelativeError, relativeError);
                        }
                        offset += count;
                    }
                }
    constexpr auto tolerance = std::is_same_v<FloatType, double> ? 2.0e-14 : 1.0e-6;
    requireExtended(maximumRelativeError <= tolerance, "Dynamic gain conversion differs from fused reference arithmetic");
    return maximumRelativeError;
}

void testStaticStereoHistory()
{
    using namespace zldsp::filter;
    TDF<double, 8> stereo, scalar;
    for (auto* filter : { &stereo, &scalar })
    {
        filter->prepare(48000.0, 2, 128);
        FilterParameters parameters {};
        parameters.filter_type = kPeak;
        parameters.order = 2;
        parameters.freq = 16000.0;
        parameters.gain = 6.0;
        parameters.q = 1.25;
        filter->forceUpdate(parameters);
    }
    for (int block = 0; block < 4; ++block)
    {
        std::array<double, 127> left, right;
        for (size_t i = 0; i < left.size(); ++i)
        {
            left[i] = std::sin(static_cast<double>(i + 127 * block));
            right[i] = 0.3 * std::cos(0.23 * static_cast<double>(i + 127 * block));
        }
        auto expectedLeft = left;
        auto expectedRight = right;
        for (size_t i = 0; i < left.size(); ++i)
        {
            const auto l = scalar.processSample<2>(0, left[i]);
            const auto r = scalar.processSample<2>(1, right[i]);
            if (block != 1)
            {
                expectedLeft[i] = l;
                expectedRight[i] = r;
            }
        }
        std::array<double*, 2> channels { left.data(), right.data() };
        if (block == 1)
            stereo.process<true>(channels, left.size());
        else
            stereo.process(channels, left.size());
        requireExtended(left == expectedLeft && right == expectedRight,
                        "Stereo fixed-section filter must preserve both scalar histories through bypass");
    }
}

void testDynamicGainArithmetic()
{
    using zldsp::compressor::SState;
    const auto doubleError = std::max({ testDynamicGainArithmetic<double, SState::kOff>(),
                                       testDynamicGainArithmetic<double, SState::kFull>(),
                                       testDynamicGainArithmetic<double, SState::kMix>() });
    const auto floatError = std::max({ testDynamicGainArithmetic<float, SState::kOff>(),
                                      testDynamicGainArithmetic<float, SState::kFull>(),
                                      testDynamicGainArithmetic<float, SState::kMix>() });
    std::cout << "Dynamic gain fused-reference relative error: double=" << doubleError
              << ", float=" << floatError << '\n';
}

void testDynamicPeakBatch()
{
    using zldsp::filter::DynamicPeakCoefficients;
    {
        zldsp::filter::TDF<double, 16> filter;
        filter.prepare(48000.0, 1, 32);
        filter.setFilterType(zldsp::filter::kPeak);
        filter.setOrder(2);
        filter.updateCoeffs();
        filter.cacheDynPara();
        std::array<double, 32> samples {};
        std::array<double, 32> gains {};
        gains.fill(1.0);
        std::array<double*, 1> pointers { samples.data() };
        const auto initialCoefficients = filter.getCoeff();
        requireExtended(filter.processDynamicPeak(pointers, gains.data(), 0), "Empty dynamic peak block was rejected");
        requireExtended(filter.getCoeff() == initialCoefficients, "Empty dynamic peak block changed coefficients");
        for (const auto type : { zldsp::filter::kLowShelf, zldsp::filter::kHighShelf })
        {
            filter.setFilterType(type);
            filter.updateCoeffs();
            requireExtended(!filter.processDynamicPeak(pointers, gains.data(), samples.size()),
                            "Dynamic peak fast path accepted a shelf");
        }
        filter.setFilterType(zldsp::filter::kPeak);
        filter.setOrder(4);
        filter.updateCoeffs();
        requireExtended(!filter.processDynamicPeak(pointers, gains.data(), samples.size()),
                        "Dynamic peak fast path accepted multiple sections");
        zldsp::filter::TDF<float, 16> floatFilter;
        floatFilter.prepare(48000.0, 1, 32);
        std::array<float, 32> floatSamples {}, floatGains {};
        std::array<float*, 1> floatPointers { floatSamples.data() };
        requireExtended(!floatFilter.processDynamicPeak(floatPointers, floatGains.data(), floatSamples.size()),
                        "Dynamic peak fast path accepted a float filter");
    }
    double maximumCoefficientError = 0.0;
    double maximumSampleError = 0.0;
    constexpr std::size_t blockSize = 257;
    for (const auto sampleRate : { 44100.0, 48000.0, 96000.0, 384000.0 })
        for (const auto frequency : { 10.0, 1000.0, sampleRate * 0.2, sampleRate * 0.49 })
            for (const auto quality : { 0.025, 1.0, 40.0 })
            {
                zldsp::filter::BellPowerCache cache {};
                zldsp::filter::IvantsovCoeff::update2PeakDynamicCache(frequency / sampleRate, quality, cache.data());
                std::array<double, blockSize> gains {};
                for (std::size_t sample = 0; sample < blockSize; ++sample)
                    gains[sample] = std::exp2(2.49 * std::sin(0.13 * static_cast<double>(sample)));
                for (std::size_t offset = 0; offset < blockSize; offset += DynamicPeakCoefficients::capacity)
                {
                    const auto count = std::min(DynamicPeakCoefficients::capacity, blockSize - offset);
                    DynamicPeakCoefficients::Block batch {};
                    DynamicPeakCoefficients::generate({ gains.data() + offset, count }, cache.data(), batch);
                    for (std::size_t sample = 0; sample < count; ++sample)
                    {
                        const auto expected = zldsp::filter::IvantsovCoeff::get2PeakWithCache(gains[offset + sample], cache.data());
                        for (std::size_t index = 0; index < expected.size(); ++index)
                        {
                            requireExtended(std::isfinite(batch[index][sample]), "Batched dynamic coefficient is nonfinite");
                            maximumCoefficientError = std::max(maximumCoefficientError,
                                std::abs(batch[index][sample] - expected[index]) / (1.0 + std::abs(expected[index])));
                        }
                    }
                }
                for (const auto channels : { std::size_t(1), std::size_t(2) })
                {
                    zldsp::filter::TDF<double, 16> candidate, reference;
                    for (auto* filter : { &candidate, &reference })
                    {
                        filter->prepare(sampleRate, channels, blockSize);
                        filter->setFilterType(zldsp::filter::kPeak);
                        filter->setOrder(2);
                        filter->setFreq<true>(frequency);
                        filter->setQ<true>(quality);
                        filter->setGain<true>(3.0);
                        filter->updateCoeffs();
                        filter->cacheDynPara();
                    }
                    for (std::size_t block = 0; block < 5; ++block)
                    {
                        const auto count = block == 0 ? std::size_t(1) : block == 1 ? std::size_t(3) : blockSize;
                        std::array<std::array<double, blockSize>, 2> candidateAudio {}, referenceAudio {};
                        for (std::size_t sample = 0; sample < count; ++sample)
                            for (std::size_t channel = 0; channel < channels; ++channel)
                            {
                                const auto position = static_cast<double>(block * blockSize + sample);
                                candidateAudio[channel][sample] = 0.1 * std::sin(position * (channel == 0 ? 0.013 : 0.071))
                                    + 0.03 * std::cos(position * 0.391);
                            }
                        referenceAudio = candidateAudio;
                        std::array<double*, 2> pointers { candidateAudio[0].data(), candidateAudio[1].data() };
                        const auto bypass = block == 2;
                        const auto usedFastPath = bypass
                            ? candidate.processDynamicPeak<true>({ pointers.data(), channels }, gains.data(), count)
                            : candidate.processDynamicPeak<false>({ pointers.data(), channels }, gains.data(), count);
                        requireExtended(usedFastPath, "Dynamic peak fast path declined a supported filter");
                        for (std::size_t sample = 0; sample < count; ++sample)
                        {
                            reference.updateGainLinear(gains[sample]);
                            for (std::size_t channel = 0; channel < channels; ++channel)
                            {
                                const auto output = reference.processSample<2>(channel, referenceAudio[channel][sample]);
                                if (!bypass)
                                    referenceAudio[channel][sample] = output;
                                requireExtended(std::isfinite(candidateAudio[channel][sample]) && std::isfinite(output),
                                                "Dynamic peak batching produced nonfinite audio");
                                maximumSampleError = std::max(maximumSampleError,
                                    std::abs(candidateAudio[channel][sample] - referenceAudio[channel][sample]));
                            }
                        }
                        for (std::size_t index = 0; index < 5; ++index)
                            requireExtended(std::abs(candidate.getCoeff()[0][index] - reference.getCoeff()[0][index])
                                <= 2.0e-14 * (1.0 + std::abs(reference.getCoeff()[0][index])),
                                "Dynamic peak batching did not retain final coefficients");
                    }
                }
            }
    std::cout << "Dynamic peak batch normalized coefficient error=" << maximumCoefficientError
              << ", maximum audio difference=" << maximumSampleError << '\n';
    requireExtended(maximumCoefficientError <= 2.0e-14, "Batched peak coefficients differ from scalar equations");
    requireExtended(maximumSampleError <= 1.0e-8, "Batched peak state differs from scalar processing");
}

void testDynamicDispatchTransitions()
{
    using Filter = zldsp::filter::TDF<double, 16>;
    using Handler = zldsp::filter::DynamicSideHandler<double>;
    constexpr std::array<std::size_t, 12> counts { 0, 1, 3, 257, 128, 65, 256, 31, 257, 128, 3, 257 };
    constexpr std::array<zldsp::filter::FilterType, 12> types {
        zldsp::filter::kPeak, zldsp::filter::kPeak, zldsp::filter::kLowShelf,
        zldsp::filter::kPeak, zldsp::filter::kPeak, zldsp::filter::kPeak,
        zldsp::filter::kHighShelf, zldsp::filter::kPeak, zldsp::filter::kPeak,
        zldsp::filter::kPeak, zldsp::filter::kLowShelf, zldsp::filter::kPeak
    };
    auto maximumError = 0.0;
    for (const auto sampleRate : { 44100.0, 48000.0, 96000.0 })
    {
        Handler candidateHandler, referenceHandler;
        for (auto* handler : { &candidateHandler, &referenceHandler })
        {
            handler->prepare(sampleRate, 0.1);
            handler->setThreshold(-24.0);
            handler->setKnee(12.0);
            handler->setRMSLength(0.003);
            handler->setRMSMix(0.5);
            handler->getFollower().setAttack(0.2);
            handler->getFollower().setRelease(12.0);
        }
        zldsp::filter::DynamicTDF<double, 16> candidate(candidateHandler);
        Filter reference;
        candidate.prepare(sampleRate, 2, 257);
        reference.prepare(sampleRate, 2, 257);
        for (std::size_t block = 0; block < counts.size(); ++block)
        {
            const auto order = block == 3 ? std::size_t(4) : block == 10 ? std::size_t(1) : std::size_t(2);
            const auto baseGain = block % 2 == 0 ? -6.0 : 3.0;
            for (auto* handler : { &candidateHandler, &referenceHandler })
            {
                handler->setBaseGain(baseGain);
                handler->setTargetGain(block % 2 == 0 ? 15.0 : -18.0);
                handler->getFollower().setSmooth(block % 3 == 0 ? 0.0 : block % 3 == 1 ? 1.0 : 0.375);
            }
            for (auto* filter : { &candidate.getFilter(), &reference })
            {
                filter->setFilterType(types[block]);
                filter->setOrder(order);
                filter->setFreq(400.0 + 617.0 * static_cast<double>(block));
                filter->setQ(0.4 + 0.2 * static_cast<double>(block));
                filter->setGain<true>(baseGain);
                filter->updateCoeffs();
                filter->cacheDynPara();
            }
            std::array<std::array<double, 257>, 2> candidateAudio {}, referenceAudio {}, candidateKey {}, referenceKey {};
            for (std::size_t channel = 0; channel < 2; ++channel)
                for (std::size_t sample = 0; sample < counts[block]; ++sample)
                {
                    const auto position = static_cast<double>(block * 257 + sample);
                    candidateAudio[channel][sample] = 0.1 * std::sin(position * (channel == 0 ? 0.017 : 0.043));
                    candidateKey[channel][sample] = 0.2 * std::sin(position * (channel == 0 ? 0.071 : 0.019));
                }
            referenceAudio = candidateAudio;
            referenceKey = candidateKey;
            const auto channels = block % 3 == 1 ? std::size_t(1) : std::size_t(2);
            const auto firstChannel = channels == 1 ? block % 2 : 0;
            std::array<double*, 2> candidateMain { candidateAudio[firstChannel].data(), candidateAudio[1].data() };
            std::array<double*, 2> referenceMain { referenceAudio[firstChannel].data(), referenceAudio[1].data() };
            std::array<double*, 2> candidateSide { candidateKey[firstChannel].data(), candidateKey[1].data() };
            std::array<double*, 2> referenceSide { referenceKey[firstChannel].data(), referenceKey[1].data() };
            const std::span<double*> candidateMainSpan(candidateMain.data(), channels);
            const std::span<double*> referenceMainSpan(referenceMain.data(), channels);
            const std::span<double*> candidateSideSpan(candidateSide.data(), channels);
            const std::span<double*> referenceSideSpan(referenceSide.data(), channels);
            const auto process = [&]<bool bypass, bool dynamics, bool dynamicBypass>()
            {
                candidate.processDynamic<bypass, dynamics, dynamicBypass>(candidateMainSpan, candidateSideSpan, counts[block]);
                if constexpr (!dynamics)
                    reference.process<bypass>(referenceMainSpan, counts[block]);
                else
                {
                    if constexpr (dynamicBypass)
                    {
                        reference.setGain<true>(referenceHandler.getBaseGain());
                        reference.updateCoeffs();
                    }
                    if (reference.isFreqQSmoothing())
                        reference.skipSmooth();
                    referenceHandler.process(referenceSideSpan, counts[block]);
                    const auto sections = order < 3 ? std::size_t(1) : order / 2;
                    using State = zldsp::compressor::SState;
                    switch (referenceHandler.getFollower().getSState())
                    {
                        case State::kOff: referenceHandler.processToGainLinear<State::kOff>(referenceSide[0], counts[block], sections); break;
                        case State::kFull: referenceHandler.processToGainLinear<State::kFull>(referenceSide[0], counts[block], sections); break;
                        case State::kMix: referenceHandler.processToGainLinear<State::kMix>(referenceSide[0], counts[block], sections); break;
                    }
                    if (reference.getFilterNum() > 0)
                        for (std::size_t sample = 0; sample < counts[block]; ++sample)
                        {
                            if constexpr (!dynamicBypass)
                                reference.updateGainLinear(referenceSide[0][sample]);
                            for (std::size_t channel = 0; channel < channels; ++channel)
                            {
                                const auto input = referenceMain[channel][sample];
                                const auto output = order == 1 ? reference.processSample<1>(channel, input)
                                    : order == 2 ? reference.processSample<2>(channel, input)
                                    : reference.processSample<0>(channel, input);
                                if constexpr (!bypass)
                                    referenceMain[channel][sample] = output;
                            }
                        }
                }
            };
            if (block == 7)
                process.template operator()<false, false, false>();
            else if (block == 5)
                process.template operator()<true, true, false>();
            else if (block == 4 || block == 6)
                process.template operator()<false, true, true>();
            else
                process.template operator()<false, true, false>();
            for (std::size_t channel = 0; channel < 2; ++channel)
                for (std::size_t sample = 0; sample < counts[block]; ++sample)
                {
                    requireExtended(std::isfinite(candidateAudio[channel][sample]), "Dynamic transition produced nonfinite audio");
                    maximumError = std::max(maximumError, std::abs(candidateAudio[channel][sample] - referenceAudio[channel][sample]));
                }
            requireExtended(candidateHandler.getFollower().getCurrentSample()
                == referenceHandler.getFollower().getCurrentSample(), "Dynamic dispatch changed follower state");
        }
    }
    requireExtended(maximumError < 1.0e-9, "Dynamic dispatch transitions differ from scalar reference");
    std::cout << "Dynamic dispatch transition maximum audio difference=" << maximumError << '\n';
}

void setExtended(ADIQAudioProcessor& processor, const juce::String& identifier, float value)
{
    auto* parameter = processor.parameters.getParameter(identifier);
    requireExtended(parameter != nullptr, "Missing extended-test parameter");
    parameter->setValueNotifyingHost(parameter->convertTo0to1(value));
}

void prepareExtended(ADIQAudioProcessor& processor, double sampleRate, int blockSize = 256)
{
    processor.setRateAndBufferSizeDetails(sampleRate, blockSize);
    processor.prepareToPlay(sampleRate, blockSize);
}

void testDetectorSubscriptionTransitions()
{
    auto closed = std::make_unique<ADIQAudioProcessor>();
    auto observed = std::make_unique<ADIQAudioProcessor>();
    for (auto* processor : { closed.get(), observed.get() })
    {
        auto layout = processor->getBusesLayout();
        layout.inputBuses.set(1, juce::AudioChannelSet::stereo());
        requireExtended(processor->setBusesLayout(layout), "Stereo detector layout");
        setExtended(*processor, zlp::PExtSide::kID, 1.0f);
        setExtended(*processor, "filter_status0", 2.0f);
        setExtended(*processor, "freq0", 1000.0f);
        setExtended(*processor, "gain0", 6.0f);
        setExtended(*processor, "target_gain0", -12.0f);
        setExtended(*processor, "threshold0", -40.0f);
        prepareExtended(*processor, 48000.0, 96);
    }
    observed->getController().setEditorON(true);
    requireExtended(!closed->getController().beginBuffer(), "Static stereo needs no detector copy");
    requireExtended(observed->getController().beginBuffer(), "Subscribed analyzer requires detector data");
    juce::MidiBuffer midi;
    for (int block = 0; block < 96; ++block)
    {
        for (auto* processor : { closed.get(), observed.get() })
        {
            if (block == 8 || block == 52) setExtended(*processor, "dynamic_on0", 1.0f);
            if (block == 30 || block == 76) setExtended(*processor, "dynamic_on0", 0.0f);
            if (block == 36) setExtended(*processor, "lr_mode0", 4.0f);
            if (block == 40) setExtended(*processor, "lr_mode0", 0.0f);
            if (block == 42) {
                setExtended(*processor, "filter_status1", 2.0f);
                setExtended(*processor, "spectral_on1", 1.0f);
            }
            if (block == 72) setExtended(*processor, "spectral_on1", 0.0f);
        }
        juce::AudioBuffer<double> left(4, 129), right(4, 129);
        for (int channel = 0; channel < 4; ++channel)
            for (int sample = 0; sample < left.getNumSamples(); ++sample)
            {
                const auto frame = block * left.getNumSamples() + sample;
                const auto input = block < 80 ? (channel < 2 ? 0.02 : 0.8)
                    * std::sin(2.0 * std::numbers::pi * (977.0 + 13.0 * channel) * frame / 48000.0) : 0.0;
                left.setSample(channel, sample, input);
                right.setSample(channel, sample, input);
            }
        closed->processBlock(left, midi);
        observed->processBlock(right, midi);
        for (int channel = 0; channel < 2; ++channel)
            requireExtended(std::memcmp(left.getReadPointer(channel), right.getReadPointer(channel),
                                        sizeof(double) * static_cast<std::size_t>(left.getNumSamples())) == 0,
                            "Detector subscriptions changed output or tail");
    }
}

void testParameterChangesAfterIdleBlocks()
{
    for (const auto rate : { 44100., 48000., 88200., 96000., 176400., 192000., 352800., 384000., 705600., 768000. })
    {
        auto processor = std::make_unique<ADIQAudioProcessor>();
        setExtended(*processor, "filter_status0", 2.f);
        setExtended(*processor, "spectral_resolution", 0.f);
        prepareExtended(*processor, rate);
        juce::AudioBuffer<double> audio(2, 256);
        juce::MidiBuffer midi;
        auto checkImpulse = [&](int expectedDelay) {
            for (int offset = 0; offset <= expectedDelay; offset += audio.getNumSamples())
            {
                audio.clear();
                if (offset == 0)
                    audio.setSample(0, 0, 0.25);
                processor->processBlock(audio, midi);
                for (int i = 0; i < audio.getNumSamples(); ++i)
                {
                    const auto expected = offset + i == expectedDelay ? 0.25 : 0.0;
                    requireExtended(std::abs(audio.getSample(0, i) - expected) < 2.0e-5,
                                    "First impulse after parameter change has the wrong delay");
                }
            }
        };
        for (int block = 0; block < 8; ++block)
            checkImpulse(0);
        juce::MemoryBlock ordinary;
        processor->getStateInformation(ordinary);
        // Host latency notifications are asynchronous. Compare the audible
        // delay of the first impulse with the delay reported at prepare.
        auto fresh = std::make_unique<ADIQAudioProcessor>();
        setExtended(*fresh, "filter_status0", 2.f);
        setExtended(*fresh, "spectral_on0", 1.f);
        setExtended(*fresh, "spectral_resolution", 0.f);
        prepareExtended(*fresh, rate);
        const auto lowDelay = fresh->getLatencySamples();
        requireExtended(lowDelay > 0, "Low spectral resolution must introduce a delay");
        setExtended(*processor, "spectral_on0", 1.f);
        checkImpulse(lowDelay);
        fresh->releaseResources();
        setExtended(*fresh, "spectral_resolution", 2.f);
        prepareExtended(*fresh, rate);
        const auto highDelay = fresh->getLatencySamples();
        requireExtended(highDelay > lowDelay, "High spectral resolution must increase the delay");
        setExtended(*processor, "spectral_resolution", 2.f);
        checkImpulse(highDelay);
        requireExtended(processor->restoreState(ordinary.getData(), static_cast<int>(ordinary.getSize())),
                        "Failed to restore ordinary-band state");
        checkImpulse(0);
    }
}

void testCombinedLatencyAndBypass()
{
    for (const auto sampleRate : { 44100.0, 48000.0, 96000.0 })
        for (const auto structure : { 0, 3, 5 })
            for (const auto bypass : { false, true })
            {
                auto processor = std::make_unique<ADIQAudioProcessor>();
                setExtended(*processor, "filter_status0", 2.0f);
                setExtended(*processor, "spectral_on0", 1.0f);
                setExtended(*processor, "spectral_resolution", 0.0f);
                setExtended(*processor, zlp::PLookahead::kID, 3.25f);
                setExtended(*processor, zlp::PFilterStructure::kID, static_cast<float>(structure));
                prepareExtended(*processor, sampleRate);
                const auto latency = processor->getLatencySamples();
                requireExtended(latency > processor->getController().getBaseLatency(),
                                "Spectral latency was not added to the native latency");
                const auto length = latency + 4096;
                std::vector<double> rendered(static_cast<std::size_t>(length));
                juce::MidiBuffer midi;
                for (int offset = 0; offset < length; offset += 256)
                {
                    const auto count = std::min(256, length - offset);
                    juce::AudioBuffer<double> buffer(2, count);
                    buffer.clear();
                    if (offset == 0)
                    {
                        buffer.setSample(0, 0, 0.25);
                        buffer.setSample(1, 0, -0.25);
                    }
                    if (bypass)
                        processor->processBlockBypassed(buffer, midi);
                    else
                        processor->processBlock(buffer, midi);
                    for (int sample = 0; sample < count; ++sample)
                    {
                        rendered[static_cast<std::size_t>(offset + sample)] = buffer.getSample(0, sample);
                        requireExtended(std::abs(buffer.getSample(0, sample) + buffer.getSample(1, sample)) < 1.0e-6,
                                        "Combined latency path breaks antisymmetric stereo");
                    }
                }
                for (int sample = 0; sample < length; ++sample)
                    requireExtended(std::abs(rendered[static_cast<std::size_t>(sample)]
                                             - (sample == latency ? 0.25 : 0.0)) < 2.0e-5,
                                    "Reported spectral + lookahead + correction latency disagrees with the audio");
            }
}

void testFractionalProcessorRouting()
{
    for (const auto sampleRate : { 44100.0, 48000.0, 96000.0 })
        for (int route = 0; route < 5; ++route)
            for (const auto structure : { 0, 1, 2 })
            {
                auto processor = std::make_unique<ADIQAudioProcessor>();
                setExtended(*processor, "filter_status0", 2.0f);
                setExtended(*processor, "filter_type0", static_cast<float>(zldsp::filter::kHighPass));
                setExtended(*processor, "freq0", 1000.0f);
                setExtended(*processor, "q0", 1.0f);
                setExtended(*processor, "slope0", 9.0f);
                setExtended(*processor, "lr_mode0", static_cast<float>(route));
                setExtended(*processor, zlp::PFilterStructure::kID, static_cast<float>(structure));
                prepareExtended(*processor, sampleRate, 128);
                requireExtended(processor->getLatencySamples() == 0,
                                "Fractional minimum-phase cut introduced latency");
                const auto count = static_cast<int>(sampleRate / 2.0);
                const auto start = static_cast<int>(sampleRate / 4.0);
                std::array<double, 2> inputEnergy {};
                std::array<double, 2> outputEnergy {};
                juce::MidiBuffer midi;
                for (int offset = 0; offset < count; offset += 257)
                {
                    const auto length = std::min(257, count - offset);
                    juce::AudioBuffer<double> buffer(2, length);
                    for (int sample = 0; sample < length; ++sample)
                    {
                        const auto wave = 0.1 * std::sin(2.0 * std::numbers::pi * 1000.0 * (offset + sample) / sampleRate);
                        buffer.setSample(0, sample, wave);
                        buffer.setSample(1, sample, route == 4 ? -wave : wave);
                        if (offset + sample >= start)
                            for (std::size_t channel = 0; channel < 2; ++channel)
                                inputEnergy[channel] += wave * wave;
                    }
                    processor->processBlock(buffer, midi);
                    for (int sample = 0; sample < length; ++sample)
                        if (offset + sample >= start)
                            for (std::size_t channel = 0; channel < 2; ++channel)
                            {
                                const auto value = buffer.getSample(static_cast<int>(channel), sample);
                                outputEnergy[channel] += value * value;
                            }
                }
                const auto design = ADIQFractionalSlope::design(sampleRate, 1000.0, 9.0,
                                                                1.0, true);
                const auto attenuated = ADIQFractionalSlope::magnitude(design, 1000.0);
                for (std::size_t channel = 0; channel < 2; ++channel)
                {
                    const auto untouched = (route == 1 && channel == 1) || (route == 2 && channel == 0);
                    const auto actual = std::sqrt(outputEnergy[channel] / inputEnergy[channel]);
                    requireExtended(std::abs(actual - (untouched ? 1.0 : attenuated)) < 0.002,
                                    "Fractional processor routing disagrees with its analytical response");
                }
            }
}

void testSpectralBandExclusionAndSolo()
{
    auto processor = std::make_unique<ADIQAudioProcessor>();
    setExtended(*processor, "filter_status0", 2.0f);
    setExtended(*processor, "freq0", 1000.0f);
    setExtended(*processor, "gain0", 6.0f);
    setExtended(*processor, "spectral_on0", 1.0f);
    setExtended(*processor, "spectral_resolution", 0.0f);
    prepareExtended(*processor, 48000.0);
    juce::MidiBuffer midi;
    std::array<double, 2> energies {};
    for (int offset = 0; offset < 48000; offset += 256)
    {
        const auto length = std::min(256, 48000 - offset);
        juce::AudioBuffer<double> buffer(2, length);
        for (int sample = 0; sample < length; ++sample)
        {
            const auto input = 0.05 * std::sin(2.0 * std::numbers::pi * 1000.0 * (offset + sample) / 48000.0);
            buffer.setSample(0, sample, input);
            buffer.setSample(1, sample, input);
            if (offset + sample >= 24000)
                energies[0] += input * input;
        }
        processor->processBlock(buffer, midi);
        if (offset >= 24000)
            for (int sample = 0; sample < length; ++sample)
                energies[1] += std::pow(buffer.getSample(0, sample), 2.0);
    }
    const auto gain = 10.0 * std::log10(energies[1] / energies[0]);
    requireExtended(gain > 5.0 && gain < 6.5,
                    "Spectral band static gain was omitted or applied twice by the native filter");
    processor->getController().setSoloWholeIdx(0);
    requireExtended(processor->getController().isSoloActive(), "Spectral regional audition is not visible to processor");
    setExtended(*processor, "freq0", 2000.0f);
    setExtended(*processor, "lr_mode0", 1.0f);
    double soloEnergy = 0.0;
    for (int offset = 0; offset < 16384; offset += 256)
    {
        juce::AudioBuffer<double> buffer(2, 256);
        for (int sample = 0; sample < 256; ++sample)
        {
            const auto signal = 0.05 * std::sin(2.0 * std::numbers::pi * 2000.0 * (offset + sample) / 48000.0);
            buffer.setSample(0, sample, signal);
            buffer.setSample(1, sample, -signal);
        }
        processor->processBlock(buffer, midi);
        if (offset >= 8192)
            for (int sample = 0; sample < 256; ++sample)
            {
                soloEnergy += std::pow(buffer.getSample(0, sample), 2.0);
                requireExtended(std::abs(buffer.getSample(1, sample)) < 1.0e-10,
                                "Spectral-band regional audition lost its channel routing");
            }
    }
    requireExtended(soloEnergy > 0.01, "Spectral-band regional audition is silent");
    processor->getController().setSoloWholeIdx(zlp::kBandNum * 2);
    requireExtended(!processor->getController().isSoloActive(), "Regional audition did not disengage");
}
}

void runADIQExtendedDspTests()
{
    testDetectorSubscriptionTransitions();
    testStaticStereoHistory();
    testDynamicGainArithmetic();
    testDynamicPeakBatch();
    testDynamicDispatchTransitions();
    testParameterChangesAfterIdleBlocks();
    testCombinedLatencyAndBypass();
    testFractionalProcessorRouting();
    testSpectralBandExclusionAndSolo();
    std::cout << "ADI-Q spectral/fractional integration checks passed\n";
}
