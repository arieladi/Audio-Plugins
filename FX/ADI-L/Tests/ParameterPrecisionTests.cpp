#include "PluginProcessor.h"
#include <iostream>
#include <limits>
#include <stdexcept>

namespace
{
void require(bool condition, const char* message)
{
    if (!condition) throw std::runtime_error(message);
}

void testDecimalGrids()
{
    auto processor = std::make_unique<ADILAudioProcessor>();
    struct Grid { adil::ParameterIndex index; float minimum, maximum; int subdivisions; };
    const std::array grids{
        Grid{adil::gain, 0.0f, 30.0f, 1000}, Grid{adil::output, -30.0f, 0.0f, 1000},
        Grid{adil::lookahead, 0.0f, 5.0f, 10000}, Grid{adil::transientLink, 0.0f, 200.0f, 100},
        Grid{adil::releaseLink, 0.0f, 200.0f, 100}, Grid{adil::loudnessTarget, -36.0f, -5.0f, 10}};
    for (const auto& grid : grids)
    {
        auto& parameter = processor->parameter(grid.index);
        const auto& range = parameter.getNormalisableRange();
        const auto count = static_cast<int>((grid.maximum - grid.minimum) * grid.subdivisions);
        require(range.interval == 1.0f / static_cast<float>(grid.subdivisions), "Existing parameter grid resolution must remain unchanged");
        for (int step = 0; step <= count; ++step)
        {
            const auto expected = static_cast<float>(static_cast<double>(grid.minimum) + static_cast<double>(step) / grid.subdivisions);
            require(range.snapToLegalValue(expected) == expected, "Decimal grid must be idempotent");
            const auto normalized = parameter.convertTo0to1(expected);
            require(parameter.convertFrom0to1(normalized) == expected, "Normalized roundtrip must preserve each decimal grid point");
        }
        require(range.snapToLegalValue(grid.minimum - 1.0f) == grid.minimum, "Decimal grid lower endpoint");
        require(range.snapToLegalValue(grid.maximum + 1.0f) == grid.maximum, "Decimal grid upper endpoint");
        require(range.snapToLegalValue(std::numeric_limits<float>::quiet_NaN()) == grid.minimum, "Decimal grid rejects nonfinite values");
    }
    auto& gain = processor->parameter(adil::gain);
    gain.setValueNotifyingHost(gain.convertTo0to1(12.0f));
    require(processor->value(adil::gain) == 12.0f, "Typed gain must not drift to an adjacent float");
    auto& output = processor->parameter(adil::output);
    output.setValueNotifyingHost(output.convertTo0to1(-1.0f));
    require(processor->value(adil::output) == -1.0f, "Negative output must retain its intended decimal grid value");
    require(adil::snapDecimalControl(-1.0004f, -30.0f, 0.0f, 1000) == -1.0f, "Negative interior rounding");
    require(adil::snapDecimalControl(12.0004f, 0.0f, 30.0f, 1000) == 12.0f, "Positive interior rounding");
}

void setLegacyValues(const juce::var& snapshot)
{
    snapshot.getDynamicObject()->setProperty("inputGain", 12000.0f * 0.001f);
    snapshot.getDynamicObject()->setProperty("outputGain", -30.0f + 29000.0f * 0.001f);
    snapshot.getDynamicObject()->setProperty("outputLock", 0.0f);
}

void requireCanonical(const ADILAudioProcessor& processor)
{
    require(processor.value(adil::gain) == 12.0f && processor.value(adil::output) == -1.0f,
            "Legacy physical values must canonicalize through the current parameter grid");
}

void testLegacyRecall()
{
    auto processor = std::make_unique<ADILAudioProcessor>();
    juce::MemoryBlock state;
    processor->getStateInformation(state);
    auto document = juce::JSON::parse(juce::String::fromUTF8(static_cast<const char*>(state.getData()), static_cast<int>(state.getSize())));
    for (const auto* key : {"parameters", "comparisonA", "comparisonB"}) setLegacyValues(document[key]);
    const auto serialized = juce::JSON::toString(document);
    processor->setStateInformation(serialized.toRawUTF8(), static_cast<int>(serialized.getNumBytesAsUTF8()));
    requireCanonical(*processor);
    processor->resetToInit();
    processor->parameter(adil::outputLock).setValueNotifyingHost(0.0f);
    processor->selectComparison(true);
    requireCanonical(*processor);
    const auto file = juce::File::createTempFile(".adi-l");
    struct Cleanup { juce::File file; ~Cleanup() { file.deleteFile(); } } cleanup{file};
    require(processor->savePreset(file, "Precision").wasOk(), "Save precision preset");
    auto preset = juce::JSON::parse(file.loadFileAsString());
    setLegacyValues(preset["parameters"]);
    require(file.replaceWithText(juce::JSON::toString(preset)), "Write legacy precision preset");
    processor->resetToInit();
    processor->parameter(adil::outputLock).setValueNotifyingHost(0.0f);
    require(processor->loadPreset(file).wasOk(), "Load legacy precision preset");
    requireCanonical(*processor);
}
}

void runParameterPrecisionTests()
{
    testDecimalGrids();
    testLegacyRecall();
    std::cout << "PASS exact decimal grids, normalized roundtrips and canonical legacy state/preset/comparison recall\n";
}
