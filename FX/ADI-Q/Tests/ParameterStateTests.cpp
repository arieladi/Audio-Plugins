#include "PluginProcessor.h"
#include "Parameters.h"
#include "PresetStore.h"

#include <array>
#include <iostream>
#include <stdexcept>

namespace
{
void requireState(bool condition, const char* message)
{
    if (!condition) throw std::runtime_error(message);
}

juce::String stateText(ADIQAudioProcessor& processor)
{
    juce::MemoryBlock data;
    processor.getStateInformation(data);
    return juce::String::fromUTF8(static_cast<const char*>(data.getData()), static_cast<int>(data.getSize()));
}

void restoreDocument(ADIQAudioProcessor& processor, const juce::var& document)
{
    const auto text = juce::JSON::toString(document, true, 17);
    processor.setStateInformation(text.toRawUTF8(), static_cast<int>(text.getNumBytesAsUTF8()));
}

juce::var versionedDocument(const juce::String& text, int version)
{
    auto document = juce::JSON::parse(text);
    document.getDynamicObject()->setProperty("version", version);
    auto* values = document["parameters"].getArray();
    const auto count = adiq::parameterCountForVersion(version);
    requireState(values != nullptr && count > 0 && values->size() >= count, "Versioned state fixture schema");
    values->removeRange(count, values->size() - count);
    return document;
}

struct GestureListener final : juce::AudioProcessorParameter::Listener
{
    void parameterValueChanged(int, float) override { ++values; }
    void parameterGestureChanged(int, bool starting) override { starting ? ++begins : ++ends; }
    int values = 0;
    int begins = 0;
    int ends = 0;
};

void testLogSnappedStateRoundTrip()
{
    auto processor = std::make_unique<ADIQAudioProcessor>();
    auto document = juce::JSON::parse(stateText(*processor));
    constexpr double saved = 92085.3984375;
    for (auto& entry : *document["parameters"].getArray())
        if (entry["id"].toString() == "side_freq9")
            entry.getDynamicObject()->setProperty("value", saved);
    restoreDocument(*processor, document);
    const auto* value = dynamic_cast<const juce::AudioParameterFloat*>(processor->parameters.getParameter("side_freq9"));
    requireState(value != nullptr && static_cast<double>(value->get()) == saved,
                 "Snapped detector frequency must survive restore without crossing a grid boundary");
    const auto snapshot = stateText(*processor);
    auto nextProcessor = std::make_unique<ADIQAudioProcessor>();
    restoreDocument(*nextProcessor, juce::JSON::parse(snapshot));
    requireState(stateText(*nextProcessor) == snapshot, "Repeated state save must preserve the original parameter values");
}

void testAppendedAnalyzerParameter()
{
    auto processor = std::make_unique<ADIQAudioProcessor>();
    auto* mode = processor->parameters.getParameter(adiq::analyzerModeParameterId);
    requireState(mode != nullptr && mode->getParameterIndex() == adiq::version2ParameterCount
        && processor->getParameters().size() == adiq::parameterCount,
        "Analyzer choice must append without shifting the existing parameter list");
    requireState(mode->isAutomatable() && mode->isDiscrete() && mode->getNumSteps() == 4,
        "Analyzer mode must expose four automatable host choices");
    const std::array<juce::String, 4> labels { "Off", "In", "Out", "In + Out" };
    for (int index = 0; index < 4; ++index)
        requireState(mode->getText(mode->convertTo0to1(static_cast<float>(index)), 32) == labels[static_cast<size_t>(index)],
            "Analyzer mode text follows its physical choice index");
    requireState(mode->convertFrom0to1(mode->getDefaultValue()) == 3.0f,
        "Analyzer mode defaults to input and output");
    requireState(processor->parameters.getParameter("spectral_resolution")->getParameterIndex() == 729
        && processor->getBypassParameter()->getParameterIndex() == 2,
        "Existing spectral and bypass host indices must remain unchanged");
    const std::array<const char*, 5> addedFields { "slope", "spectral_on", "spectral_density", "spectral_tilt", "spectral_auto" };
    for (int bandIndex = 0; bandIndex < 24; ++bandIndex)
        for (size_t field = 0; field < addedFields.size(); ++field)
            requireState(processor->parameters.getParameter(juce::String(addedFields[field]) + juce::String(bandIndex))
                    ->getParameterIndex() == adiq::legacyParameterCount + bandIndex * 5 + static_cast<int>(field),
                "Existing extended-band host indices must remain unchanged");
    auto* bypass = processor->getBypassParameter();
    requireState(bypass->getName(32) == "Bypass" && bypass->getText(0.0f, 32) == "Off"
        && bypass->getText(1.0f, 32) == "On" && bypass->getDefaultValue() == 0.0f,
        "Bypass text must describe bypass polarity without changing numeric semantics");

    GestureListener listener;
    mode->addListener(&listener);
    processor->history.setValue(*mode, 0.0f);
    requireState(mode->getValue() == 0.0f && listener.begins == 1 && listener.ends == 1
        && listener.values == 1, "Analyzer changes use one balanced host gesture");
    requireState(processor->history.undo() && mode->getValue() == 1.0f,
        "Analyzer mode changes are undoable");
    requireState(processor->history.redo() && mode->getValue() == 0.0f,
        "Analyzer mode changes are redoable");
    mode->removeListener(&listener);

    for (int choice = 0; choice < 4; ++choice)
    {
        mode->setValueNotifyingHost(mode->convertTo0to1(static_cast<float>(choice)));
        juce::MemoryBlock saved;
        processor->getStateInformation(saved);
        auto restored = std::make_unique<ADIQAudioProcessor>();
        restored->setStateInformation(saved.getData(), static_cast<int>(saved.getSize()));
        requireState(restored->parameters.getRawParameterValue(adiq::analyzerModeParameterId)->load() == static_cast<float>(choice),
            "Every analyzer choice persists independently of an editor");
    }
    std::cout << "PASS analyzer host choices, stable indices, bypass labels, gestures and editor-independent state\n";
}

void testSpectralInputMigration()
{
    auto processor = std::make_unique<ADIQAudioProcessor>();
    for (int band = 0; band < 24; ++band)
    {
        auto* choice = processor->parameters.getParameter("spectral_key" + juce::String(band));
        requireState(choice != nullptr && choice->getParameterIndex() == adiq::version4ParameterCount + band
                     && choice->isDiscrete() && choice->isAutomatable() && choice->getNumSteps() == 3
                     && choice->getValue() == 0.0f, "Spectral input must append with the previous global routing");
        choice->setValueNotifyingHost(band % 2 == 0 ? 0.5f : 1.0f);
    }
    const auto saved = stateText(*processor);
    auto restored = std::make_unique<ADIQAudioProcessor>();
    for (int version = 1; version <= 4; ++version)
    {
        restoreDocument(*restored, juce::JSON::parse(saved));
        requireState(stateText(*restored) == saved, "Independent spectral inputs must recall exactly");
        restoreDocument(*restored, versionedDocument(saved, version));
        for (int band = 0; band < 24; ++band)
            requireState(restored->parameters.getRawParameterValue("spectral_key" + juce::String(band))->load() == 0.0f,
                         "Older projects must restore global routing, including after a per-band override");
    }
}

void testSpectralSlopeMigration()
{
    auto processor = std::make_unique<ADIQAudioProcessor>();
    for (int index = 0; index < 24; ++index)
    {
        auto* choice = processor->parameters.getParameter("spectral_slope" + juce::String(index));
        requireState(choice != nullptr && choice->getParameterIndex() == adiq::version3ParameterCount + index
                     && choice->isDiscrete() && choice->isAutomatable() && choice->getNumSteps() == 3
                     && choice->getValue() == 0.0f, "Spectral slope choice must append after every legacy parameter");
        choice->setValueNotifyingHost(index % 2 == 0 ? 0.5f : 1.0f);
    }
    const auto saved = stateText(*processor);
    auto restored = std::make_unique<ADIQAudioProcessor>();
    restoreDocument(*restored, juce::JSON::parse(saved));
    requireState(stateText(*restored) == saved, "Independent spectral slope automation must round-trip for all 24 bands");
    const auto legacy = versionedDocument(saved, 3);
    restoreDocument(*restored, legacy);
    for (int index = 0; index < 24; ++index)
        requireState(restored->parameters.getRawParameterValue("spectral_slope" + juce::String(index))->load() == 0.0f,
                     "Reopening an older song must select the saved band slope");

    const auto preset = ADIQPresetStore::capture(*processor, "Spectral slopes");
    juce::TemporaryFile temporary(".adi-q");
    auto file = temporary.getFile();
    requireState(ADIQPresetStore::save(file, *processor, preset).wasOk(), "Save spectral slope preset");
    ADIQPresetStore::Preset loaded;
    requireState(ADIQPresetStore::load(file, *processor, loaded).wasOk(), "Load spectral slope preset");
    for (int index = 0; index < 24; ++index)
        requireState(loaded.parameters[adiq::version3ParameterCount + index].value == (index % 2 == 0 ? 1.0f : 2.0f),
                     "Spectral slope preset values must round-trip independently");
    const auto oldPreset = versionedDocument(file.loadFileAsString(), 3);
    requireState(file.replaceWithText(juce::JSON::toString(oldPreset, true, 17)), "Save older preset fixture");
    requireState(ADIQPresetStore::load(file, *processor, loaded).wasOk(), "Load older preset");
    for (int index = 0; index < 24; ++index)
        requireState(loaded.parameters[adiq::version3ParameterCount + index].value == 0.0f,
                     "An older preset must use the original band slope for all bands");
}

void testAnalyzerStateMigration()
{
    auto processor = std::make_unique<ADIQAudioProcessor>();
    auto* mode = processor->parameters.getParameter(adiq::analyzerModeParameterId);
    auto* density = processor->parameters.getParameter("spectral_density0");
    density->setValueNotifyingHost(density->convertTo0to1(73.0f));
    auto* gain = processor->parameters.getParameter("gain0");
    gain->setValueNotifyingHost(gain->convertTo0to1(6.0f));
    const auto original = stateText(*processor);
    for (int version : { 1, 2 })
    {
        const auto oldState = versionedDocument(original, version);
        mode->setValueNotifyingHost(0.0f);
        density->setValueNotifyingHost(density->convertTo0to1(11.0f));
        restoreDocument(*processor, oldState);
        requireState(mode->getValue() == 1.0f && !processor->history.canUndo(),
            "Older complete host states reset the appended analyzer choice to its default");
        requireState(processor->parameters.getRawParameterValue("spectral_density0")->load()
                == (version == 1 ? 50.0f : 73.0f),
            "Versioned state migration preserves only parameters present in that schema");
        auto withoutMappings = oldState.clone();
        withoutMappings.getDynamicObject()->removeProperty("midiMappings");
        mode->setValueNotifyingHost(0.0f);
        restoreDocument(*processor, withoutMappings);
        requireState(mode->getValue() == 1.0f, "Pre-MIDI host states also migrate analyzer defaults");
    }
    const auto expectRejected = [&](const juce::var& invalid)
    {
        processor->history.setValue(*mode, 0.0f);
        const auto before = stateText(*processor);
        restoreDocument(*processor, invalid);
        requireState(stateText(*processor) == before, "Invalid analyzer state must not partially restore");
    };
    for (double value : { -1.0, 0.5, 4.0, 1.0e100 })
    {
        auto invalid = juce::JSON::parse(original);
        invalid["parameters"].getArray()->getReference(adiq::version2ParameterCount).getDynamicObject()->setProperty("value", value);
        expectRejected(invalid);
    }
    auto missing = juce::JSON::parse(original);
    missing["parameters"].getArray()->removeLast();
    expectRejected(missing);
    auto legacySubstitution = versionedDocument(original, 2);
    legacySubstitution["parameters"].getArray()->getReference(0).getDynamicObject()->setProperty("id", adiq::analyzerModeParameterId);
    expectRejected(legacySubstitution);
    auto legacyMapping = versionedDocument(original, 2);
    auto mapping = std::make_unique<juce::DynamicObject>();
    mapping->setProperty("controller", 7);
    mapping->setProperty("parameter", adiq::analyzerModeParameterId);
    legacyMapping["midiMappings"].getArray()->add(juce::var(mapping.release()));
    expectRejected(legacyMapping);
    std::cout << "PASS version 1/2 analyzer migration and atomic current/legacy schema rejection\n";
}

void testAnalyzerPresetMigration()
{
    auto processor = std::make_unique<ADIQAudioProcessor>();
    auto* mode = processor->parameters.getParameter(adiq::analyzerModeParameterId);
    mode->setValueNotifyingHost(mode->convertTo0to1(2.0f));
    const auto preset = ADIQPresetStore::capture(*processor, "Analyzer output");
    juce::TemporaryFile temporary(".adi-q");
    const auto file = temporary.getFile();
    requireState(ADIQPresetStore::save(file, *processor, preset).wasOk(), "Analyzer preset save");
    const auto original = file.loadFileAsString();
    ADIQPresetStore::Preset loaded;
    requireState(ADIQPresetStore::load(file, *processor, loaded).wasOk()
        && loaded.parameters[adiq::version2ParameterCount].id == adiq::analyzerModeParameterId && loaded.parameters[adiq::version2ParameterCount].value == 2.0f,
        "Analyzer preset load preserves the selected mode");
    for (int version : { 1, 2 })
    {
        const auto legacy = versionedDocument(original, version);
        requireState(file.replaceWithText(juce::JSON::toString(legacy, true, 17)), "Legacy analyzer preset fixture");
        requireState(ADIQPresetStore::load(file, *processor, loaded).wasOk()
            && loaded.parameters.size() == static_cast<size_t>(adiq::parameterCount)
            && loaded.parameters[adiq::version2ParameterCount].id == adiq::analyzerModeParameterId && loaded.parameters[adiq::version2ParameterCount].value == 3.0f,
            "Older presets migrate analyzer mode to input and output");
    }
    auto invalid = juce::JSON::parse(original);
    invalid["parameters"].getArray()->getReference(adiq::version2ParameterCount).getDynamicObject()->setProperty("value", 1.5);
    requireState(file.replaceWithText(juce::JSON::toString(invalid, true, 17)), "Invalid analyzer preset fixture");
    requireState(ADIQPresetStore::load(file, *processor, loaded).failed(),
        "Analyzer preset rejects non-discrete modes");
    auto legacy = versionedDocument(original, 2);
    legacy["parameters"].getArray()->getReference(0).getDynamicObject()->setProperty("id", adiq::analyzerModeParameterId);
    requireState(file.replaceWithText(juce::JSON::toString(legacy, true, 17)), "Invalid legacy analyzer preset fixture");
    requireState(ADIQPresetStore::load(file, *processor, loaded).failed(),
        "Old preset versions cannot smuggle in the new analyzer parameter");
    requireState(processor->parameters.getRawParameterValue(adiq::analyzerModeParameterId)->load() == 2.0f,
        "Preset validation never changes the current analyzer mode");
    std::cout << "PASS analyzer preset roundtrip, legacy defaults and choice validation\n";
}
}

void runADIQParameterStateTests()
{
    testLogSnappedStateRoundTrip();
    testAppendedAnalyzerParameter();
    testSpectralSlopeMigration();
    testSpectralInputMigration();
    testAnalyzerStateMigration();
    testAnalyzerPresetMigration();
}
