#pragma once

#include "PluginProcessor.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>

namespace stillTests
{
struct ParameterMappingResults
{
    std::size_t values = 0;
    std::size_t engineReads = 0;
    std::size_t apvtsRoundtripDifferences = 0;
    std::size_t restoredControls = 0;
};

inline ParameterMappingResults checkParameterMappings()
{
    struct Specification
    {
        juce::String identifier;
        float minimum;
        float maximum;
        bool logarithmic;
        int decimals;
    };
    std::vector<Specification> specifications {
        { "depth", -18.0f, 18.0f, false, 2 }, { "sharpness", 0.0f, 10.0f, false, 2 },
        { "selectivity", 0.0f, 10.0f, false, 2 }, { "attack", 0.0f, 10.0f, false, 2 },
        { "release", 0.0f, 10.0f, false, 2 }, { "low", 20.0f, 20000.0f, true, 7 },
        { "high", 20.0f, 20000.0f, true, 7 }, { "mix", 0.0f, 100.0f, false, 1 },
        { "trim", 0.0f, 18.0f, false, 1 }, { "stereoLink", 0.0f, 100.0f, false, 1 },
        { "balance", -100.0f, 100.0f, false, 1 }, { "inputTrim", -24.0f, 24.0f, false, 1 },
        { "lowQ", 0.707f, 10.0f, true, 7 }, { "highQ", 0.707f, 10.0f, true, 7 }
    };
    for (int band = 1; band <= 4; ++band)
    {
        const auto prefix = "band" + juce::String(band);
        specifications.push_back({ prefix + "Freq", 20.0f, 20000.0f, true, 7 });
        specifications.push_back({ prefix + "Sens", -12.0f, 12.0f, false, 2 });
        specifications.push_back({ prefix + "Q", 0.1f, 10.0f, true, 7 });
        specifications.push_back({ prefix + "Balance", -100.0f, 100.0f, false, 1 });
    }
    const auto valuesFromEngine = [](const still::Parameters& parameters)
    {
        std::vector<float> values { parameters.depth, parameters.sharpness, parameters.selectivity,
            parameters.attack, parameters.release, parameters.lowHz, parameters.highHz, parameters.mix,
            parameters.trimDb, parameters.stereoLink, parameters.balance, parameters.inputTrimDb,
            parameters.lowQ, parameters.highQ };
        for (const auto& band : parameters.bands)
        {
            values.push_back(band.frequency);
            values.push_back(band.sensitivityDb);
            values.push_back(band.quality);
            values.push_back(band.balance);
        }
        return values;
    };
    const auto rounded = [](float value)
    {
        volatile float stored = value;
        return stored;
    };
    const auto bits = [](float value)
    {
        std::uint32_t stored = 0;
        std::memcpy(&stored, &value, sizeof(stored));
        return stored;
    };
    const auto requireSame = [&](float actual, float expected, const std::string& context)
    {
        if (bits(actual) != bits(expected))
            throw std::runtime_error("Equation-derived parameter mapping differs: " + context
                + ", expectedBits=" + std::to_string(bits(expected)) + ", actualBits=" + std::to_string(bits(actual)));
    };
    const auto forward = [&](const Specification& specification, float normalized)
    {
        const auto position = std::clamp(normalized, 0.0f, 1.0f);
        if (!specification.logarithmic)
            return rounded(specification.minimum + rounded(rounded(specification.maximum - specification.minimum) * position));
        const auto lowerLog = std::log(specification.minimum);
        const auto logRange = rounded(std::log(specification.maximum) - lowerLog);
        const auto exponent = rounded(rounded(position * logRange) + lowerLog);
        const auto exponentialBase = std::exp(1.0f);
        return std::pow(exponentialBase, exponent);
    };
    const auto inverse = [&](const Specification& specification, float physical)
    {
        if (!specification.logarithmic)
            return std::clamp(rounded(rounded(physical - specification.minimum)
                / rounded(specification.maximum - specification.minimum)), 0.0f, 1.0f);
        const auto lowerLog = std::log(specification.minimum);
        const auto inverseRange = rounded(1.0f / rounded(std::log(specification.maximum) - lowerLog));
        return std::clamp(rounded(rounded(std::log(physical) - lowerLog) * inverseRange), 0.0f, 1.0f);
    };
    std::vector<float> normalizedValues { 0.0f, 1.0f, 0.5f, 0.25f, 0.1234567f, 0.7654321f,
        0.265293329954147f, 0.450727552175522f, 0.499999970197678f, 0.556971669197083f,
        0.784060835838318f, 0.958353757858276f, 0.967696666717529f };
    for (int index = 0; index <= 1024; ++index)
        normalizedValues.push_back(static_cast<float>(index) / 1024.0f);
    StillAudioProcessor processor;
    ParameterMappingResults results;
    for (std::size_t index = 0; index < specifications.size(); ++index)
    {
        const auto& specification = specifications[index];
        auto* parameter = dynamic_cast<juce::AudioParameterFloat*>(processor.parameters.getParameter(specification.identifier));
        if (parameter == nullptr || parameter->getNormalisableRange().interval != 0.0f)
            throw std::runtime_error("Continuous parameter is missing or still quantizes host automation: " + specification.identifier.toStdString());
        for (const auto normalized : normalizedValues)
        {
            const auto expectedRawRange = forward(specification, normalized);
            const auto expectedPhysical = std::clamp(expectedRawRange, specification.minimum, specification.maximum);
            const auto context = specification.identifier.toStdString() + "/" + std::to_string(normalized);
            requireSame(parameter->getNormalisableRange().convertFrom0to1(normalized), expectedRawRange, "raw range " + context);
            requireSame(parameter->convertFrom0to1(normalized), expectedPhysical, "JUCE physical clamp " + context);
            requireSame(parameter->convertTo0to1(expectedPhysical), inverse(specification, expectedPhysical), "inverse " + context);
            parameter->setValueNotifyingHost(normalized);
            requireSame(parameter->get(), expectedPhysical, "direct parameter " + context);
            requireSame(valuesFromEngine(processor.readParameters())[index], expectedPhysical, "engine direct parameter " + context);
            const auto adapterValue = processor.parameters.getRawParameterValue(specification.identifier)->load();
            if (bits(adapterValue) != bits(expectedPhysical)) ++results.apvtsRoundtripDifferences;
            if (!specification.logarithmic && static_cast<juce::AudioProcessorParameter*>(parameter)->getText(normalized, 128) != juce::String(expectedPhysical, specification.decimals))
                throw std::runtime_error("Continuous parameter changed its display precision: " + context);
            ++results.values;
            ++results.engineReads;
        }
    }
    std::vector<float> before;
    for (std::size_t index = 0; index < specifications.size(); ++index)
    {
        const auto normalized = 0.1234567f + static_cast<float>(index) * 0.0234567f;
        auto* parameter = dynamic_cast<juce::AudioParameterFloat*>(processor.parameters.getParameter(specifications[index].identifier));
        parameter->setValueNotifyingHost(normalized);
        before.push_back(parameter->get());
    }
    juce::MemoryBlock state;
    processor.getStateInformation(state);
    StillAudioProcessor restored;
    for (const auto& specification : specifications)
        restored.parameters.getParameter(specification.identifier)->setValueNotifyingHost(0.99f);
    restored.setStateInformation(state.getData(), static_cast<int>(state.getSize()));
    const auto restoredEngineValues = valuesFromEngine(restored.readParameters());
    for (std::size_t index = 0; index < specifications.size(); ++index)
    {
        const auto& specification = specifications[index];
        const auto* parameter = dynamic_cast<const juce::AudioParameterFloat*>(restored.parameters.getParameter(specification.identifier));
        const auto physical = parameter->get();
        requireSame(restoredEngineValues[index], physical, "restored engine cache " + specification.identifier.toStdString());
        if (!std::isfinite(physical) || std::abs(inverse(specification, physical) - inverse(specification, before[index])) > 2.0e-6f)
            throw std::runtime_error("Continuous physical state did not round-trip without UI quantization: " + specification.identifier.toStdString());
        ++results.restoredControls;
    }
    return results;
}
}
