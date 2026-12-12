#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <stdexcept>

#include "dsp/filter/iir_filter/tdf/tdf.hpp"

namespace
{
void requireCut(bool condition, const char* message)
{
    if (!condition)
        throw std::runtime_error(message);
}

void testCutBatchCoefficients()
{
    using zldsp::filter::AutomatedCutCoefficients;
    AutomatedCutCoefficients::Block generated;
    std::array<double, AutomatedCutCoefficients::capacity> frequencies {}, qualities {};
    double maximumError = 0.0;
    for (const auto sampleRate : { 44100.0, 48000.0, 96000.0, 192000.0, 384000.0 })
        for (const auto quality : { 0.025, 0.125, 0.5, 0.7071067811865476, 1.0, 2.0, 8.0, 40.0 })
            for (std::size_t sweep = 0; sweep < 17; ++sweep)
            {
                for (std::size_t sample = 0; sample < frequencies.size(); ++sample)
                {
                    const auto proportion = static_cast<double>(sweep * frequencies.size() + sample) / 543.0;
                    frequencies[sample] = 10.0 * std::pow(sampleRate * 0.499 / 10.0, proportion);
                    qualities[sample] = quality * (sample % 2 == 0 ? 1.0 : 1.001);
                }
                for (const auto count : { std::size_t(0), std::size_t(1), std::size_t(3), std::size_t(31), std::size_t(32) })
                {
                    for (auto& coefficient : generated)
                        coefficient.fill(123.0);
                    AutomatedCutCoefficients::generate({ frequencies.data(), count }, { qualities.data(), count }, sampleRate, generated);
                    for (std::size_t sample = 0; sample < count; ++sample)
                    {
                        const auto expected = zldsp::filter::IvantsovCoeff::get2LowPass(frequencies[sample] / sampleRate, qualities[sample]);
                        for (std::size_t coefficient = 0; coefficient < expected.size(); ++coefficient)
                        {
                            const auto error = std::abs(generated[coefficient][sample] - expected[coefficient]) / (1.0 + std::abs(expected[coefficient]));
                            maximumError = std::max(maximumError, error);
                            requireCut(std::isfinite(generated[coefficient][sample]) && error < 2.0e-12,
                                "Batched automated cut coefficients diverged from the scalar equations");
                        }
                    }
                    for (std::size_t sample = count; sample < frequencies.size(); ++sample)
                        for (const auto& coefficient : generated)
                            requireCut(coefficient[sample] == 123.0, "Automated cut batch overwrote its output span");
                }
            }
    std::cout << "Automated cut batch maximum normalized coefficient error=" << maximumError << '\n';
}

template <typename FloatType>
double testCutSmoothing()
{
    constexpr std::size_t maximumBlock = 4096;
    std::array<std::array<FloatType, maximumBlock>, 3> candidateAudio {}, referenceAudio {};
    double maximumError = 0.0;
    for (const auto sampleRate : { 44100.0, 48000.0, 96000.0, 192000.0, 384000.0 })
        for (const auto channelCount : { std::size_t(1), std::size_t(2), std::size_t(3) })
        {
            zldsp::filter::TDF<FloatType, 16> candidate, reference;
            for (auto* filter : { &candidate, &reference })
            {
                filter->prepare(sampleRate, channelCount, maximumBlock);
                filter->setFilterType(zldsp::filter::kLowPass);
                filter->setOrder(2);
                filter->template setFreq<true>(sampleRate * 0.015);
                filter->template setQ<true>(0.7071067811865476);
                filter->template setGain<true>(0.0);
                filter->updateCoeffs();
            }
            std::uint32_t noiseState = 0x239510ab;
            constexpr std::array<std::size_t, 9> sizes { 0, 1, 3, 31, 128, 257, 1024, 2048, 4096 };
            for (std::size_t block = 0; block < 72; ++block)
            {
                const auto count = sizes[block % sizes.size()];
                if (block % 4 == 0)
                {
                    const auto cutoff = sampleRate * (block % 8 == 0 ? 0.31 : 0.0015);
                    const auto quality = block % 12 == 0 ? 0.5 : block % 12 == 4 ? 2.0 : 0.05;
                    for (auto* filter : { &candidate, &reference })
                    {
                        filter->setFreq(cutoff);
                        filter->setQ(quality);
                        filter->setGain(block % 8 == 0 ? 3.0 : -3.0);
                    }
                }
                for (std::size_t channel = 0; channel < channelCount; ++channel)
                    for (std::size_t sample = 0; sample < count; ++sample)
                    {
                        noiseState = noiseState * 1664525u + 1013904223u;
                        candidateAudio[channel][sample] = static_cast<FloatType>(0.1 * (static_cast<double>(noiseState >> 8) / 8388608.0 - 1.0));
                        referenceAudio[channel][sample] = candidateAudio[channel][sample];
                    }
                std::array<FloatType*, 3> candidateChannels { candidateAudio[0].data(), candidateAudio[1].data(), candidateAudio[2].data() };
                std::array<FloatType*, 3> referenceChannels { referenceAudio[0].data(), referenceAudio[1].data(), referenceAudio[2].data() };
                if (block % 5 == 0)
                {
                    candidate.template process<true>({ candidateChannels.data(), channelCount }, count);
                    reference.template processTDF<2, true, true>({ referenceChannels.data(), channelCount }, count);
                }
                else
                {
                    candidate.process({ candidateChannels.data(), channelCount }, count);
                    reference.template processTDF<2, false, true>({ referenceChannels.data(), channelCount }, count);
                }
                for (std::size_t channel = 0; channel < channelCount; ++channel)
                    for (std::size_t sample = 0; sample < count; ++sample)
                    {
                        const auto error = std::abs(static_cast<double>(candidateAudio[channel][sample] - referenceAudio[channel][sample]));
                        maximumError = std::max(maximumError, error);
                        requireCut(std::isfinite(candidateAudio[channel][sample]) && error < 1.0e-9,
                            "Automated cut sample sequence or warm-state bypass changed");
                    }
                for (std::size_t coefficient = 0; coefficient < 5; ++coefficient)
                    requireCut(std::abs(candidate.getCoeff()[0][coefficient] - reference.getCoeff()[0][coefficient]) < 1.0e-10,
                        "Automated cut batch did not retain the final coefficients");
                requireCut(candidate.isFreqQSmoothing() == reference.isFreqQSmoothing(), "Automated cut changed the smoother state");
            }
        }
    return maximumError;
}

void testCutDispatchTransitions()
{
    using zldsp::filter::FilterType;
    constexpr std::array<FilterType, 8> types {
        zldsp::filter::kLowPass, zldsp::filter::kHighPass, zldsp::filter::kLowPass, zldsp::filter::kPeak,
        zldsp::filter::kLowPass, zldsp::filter::kLowPass, zldsp::filter::kLowPass, zldsp::filter::kLowPass
    };
    constexpr std::array<std::size_t, 8> orders { 2, 2, 2, 2, 1, 4, 2, 2 };
    std::array<std::array<double, 257>, 2> candidateAudio {}, referenceAudio {};
    for (const auto resetBeforeTransition : { false, true })
    for (const auto sampleRate : { 44100.0, 48000.0, 96000.0 })
    {
        zldsp::filter::TDF<double, 16> candidate, reference;
        for (auto* filter : { &candidate, &reference })
            filter->prepare(sampleRate, 2, 257);
        for (std::size_t transition = 0; transition < types.size(); ++transition)
        {
            for (auto* filter : { &candidate, &reference })
            {
                filter->setFilterType(types[transition]);
                filter->setOrder(orders[transition]);
                filter->setFreq(transition % 2 == 0 ? sampleRate * 0.15 : 200.0);
                filter->setQ(transition % 2 == 0 ? 0.5 : 2.0);
                filter->setGain(transition % 2 == 0 ? -6.0 : 6.0);
                filter->updateCoeffs();
                if (resetBeforeTransition)
                    filter->reset();
            }
            for (const auto count : { std::size_t(0), std::size_t(1), std::size_t(3), std::size_t(128), std::size_t(257) })
            {
                for (std::size_t sample = 0; sample < count; ++sample)
                {
                    candidateAudio[0][sample] = 0.1 * std::sin(0.137 * static_cast<double>(sample + transition * 257));
                    candidateAudio[1][sample] = 0.07 * std::cos(0.119 * static_cast<double>(sample + transition * 257));
                }
                referenceAudio = candidateAudio;
                std::array<double*, 2> candidateChannels { candidateAudio[0].data(), candidateAudio[1].data() };
                std::array<double*, 2> referenceChannels { referenceAudio[0].data(), referenceAudio[1].data() };
                candidate.process(candidateChannels, count);
                if (orders[transition] == 1)
                    reference.processTDF<1, false, true>(referenceChannels, count);
                else if (orders[transition] == 2)
                    reference.processTDF<2, false, true>(referenceChannels, count);
                else
                    reference.processTDF<0, false, true>(referenceChannels, count);
                for (std::size_t channel = 0; channel < candidateAudio.size(); ++channel)
                    for (std::size_t sample = 0; sample < count; ++sample)
                        requireCut(std::isfinite(candidateAudio[channel][sample])
                            && std::abs(candidateAudio[channel][sample] - referenceAudio[channel][sample]) < 1.0e-9,
                            "Automated cut dispatch failed across filter shape/order changes");
            }
        }
    }
}
}

void runADIQCutAutomationTests()
{
    testCutBatchCoefficients();
    const auto doubleError = testCutSmoothing<double>();
    const auto floatError = testCutSmoothing<float>();
    testCutDispatchTransitions();
    std::cout << "Automated cut maximum audio residual: double=" << doubleError << ", float=" << floatError << '\n';
}
