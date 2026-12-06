#include "PluginProcessor.h"
#include "PresetStore.h"
#include "Parameters.h"

#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace
{
void requirePreset(bool condition, const char* message)
{
    if (!condition)
        throw std::runtime_error(message);
}

bool samePreset(const ADIQPresetStore::Preset& first, const ADIQPresetStore::Preset& second)
{
    if (first.name != second.name || first.parameters.size() != second.parameters.size())
        return false;
    for (size_t index = 0; index < first.parameters.size(); ++index)
        if (first.parameters[index].id != second.parameters[index].id
            || first.parameters[index].value != second.parameters[index].value)
            return false;
    return true;
}

juce::var parsePresetDocument(const juce::String& text)
{
    juce::var document;
    requirePreset(juce::JSON::parse(text, document).wasOk() && document.isObject(), "Preset test JSON could not be parsed.");
    return document;
}

void writePresetDocument(const juce::File& file, const juce::var& document)
{
    requirePreset(file.replaceWithText(juce::JSON::toString(document, false, 17)), "Preset test JSON could not be written.");
}
}

void runADIQPresetStoreTests()
{
    auto ownedProcessor = std::make_unique<ADIQAudioProcessor>();
    auto& processor = *ownedProcessor;
    processor.parameters.state.setProperty("editorWidth", 1536, nullptr);
    processor.parameters.state.setProperty("privateSessionNote", "not a sound parameter", nullptr);
    const auto initial = ADIQPresetStore::factoryInit(processor);
    requirePreset(initial.name == "Init" && initial.parameters.size() == adiq::parameterCount, "Init preset must contain all current parameter defaults.");
    requirePreset(ADIQPresetStore::validate(processor, initial).wasOk(), "Generated Init preset is invalid.");
    for (const auto& entry : initial.parameters)
    {
        const auto* parameter = processor.parameters.getParameter(entry.id);
        requirePreset(parameter != nullptr, "Init preset contains an unknown parameter.");
        const auto expected = parameter->getNormalisableRange().snapToLegalValue(parameter->convertFrom0to1(parameter->getDefaultValue()));
        requirePreset(entry.value == expected, "Init preset does not use a declared parameter default.");
    }

    for (auto* parameter : processor.getParameters())
        parameter->setValueNotifyingHost(parameter->isDiscrete() ? 1.0f : 0.37123456f);
    const auto captured = ADIQPresetStore::capture(processor, "  My preset  ");
    requirePreset(captured.name == "My preset", "Captured preset name was not trimmed.");
    requirePreset(ADIQPresetStore::validate(processor, captured).wasOk(), "Captured preset is invalid.");
    for (const auto& entry : captured.parameters)
        if (const auto* parameter = dynamic_cast<juce::AudioParameterFloat*>(processor.parameters.getParameter(entry.id)))
            requirePreset(entry.value == parameter->get(), "Preset capture rounded a physical float parameter.");

    juce::TemporaryFile temporary(".adi-q");
    const auto file = temporary.getFile();
    requirePreset(ADIQPresetStore::save(file, processor, captured).wasOk(), "Preset could not be saved.");
    const auto validText = file.loadFileAsString();
    requirePreset(!validText.contains("editorWidth") && !validText.contains("privateSessionNote") && !validText.contains("ADIQState"),
                  "Preset file contains host state or editor preferences.");
    ADIQPresetStore::Preset loaded;
    requirePreset(ADIQPresetStore::load(file, processor, loaded).wasOk() && samePreset(loaded, captured),
                  "Preset save/load did not round-trip every parameter exactly.");
    requirePreset(samePreset(ADIQPresetStore::capture(processor, captured.name), captured), "Preset loading changed processor parameters.");
    auto priorDocument = parsePresetDocument(validText);
    requirePreset(static_cast<int>(priorDocument.getProperty("version", 0)) == adiq::stateVersion,
                  "A file must declare the schema of its saved parameter list.");
    auto* priorParameters = priorDocument.getDynamicObject()->getProperty("parameters").getArray();
    requirePreset(priorParameters != nullptr, "Expected the current parameter list.");
    priorParameters->removeRange(adiq::version4ParameterCount, priorParameters->size() - adiq::version4ParameterCount);
    priorDocument.getDynamicObject()->setProperty("version", 4);
    writePresetDocument(file, priorDocument);
    requirePreset(ADIQPresetStore::load(file, processor, loaded).wasOk(), "Version 4 preset migration failed.");
    for (std::size_t i = 0; i < loaded.parameters.size(); ++i)
    {
        const auto& expected = i < adiq::version4ParameterCount ? captured.parameters[i] : initial.parameters[i];
        requirePreset(loaded.parameters[i].id == expected.id && loaded.parameters[i].value == expected.value,
                      "Migrating a preset must preserve prior values and default new detector choices.");
    }
    auto legacyDocument = parsePresetDocument(validText);
    legacyDocument.getDynamicObject()->setProperty("version", 1);
    auto* legacyParameters = legacyDocument.getDynamicObject()->getProperty("parameters").getArray();
    requirePreset(legacyParameters != nullptr, "Legacy preset parameter list missing.");
    legacyParameters->removeRange(adiq::legacyParameterCount, legacyParameters->size() - adiq::legacyParameterCount);
    writePresetDocument(file, legacyDocument);
    requirePreset(ADIQPresetStore::load(file, processor, loaded).wasOk()
        && loaded.parameters.size() == adiq::parameterCount, "Version 1 preset migration failed.");
    for (size_t index = adiq::legacyParameterCount; index < loaded.parameters.size(); ++index)
        requirePreset(loaded.parameters[index].id == initial.parameters[index].id
            && loaded.parameters[index].value == initial.parameters[index].value,
            "Version 1 preset migration must use appended parameter defaults.");
    requirePreset(ADIQPresetStore::save(file, processor, initial).wasOk(), "Existing preset could not be replaced.");
    requirePreset(ADIQPresetStore::load(file, processor, loaded).wasOk() && samePreset(loaded, initial),
                  "Preset replacement did not preserve the complete new contents.");
    requirePreset(ADIQPresetStore::save(file, processor, captured).wasOk(), "Valid preset could not be restored for validation tests.");

    auto invalid = captured;
    invalid.parameters.front().value = std::numeric_limits<float>::quiet_NaN();
    requirePreset(ADIQPresetStore::save(file, processor, invalid).failed() && file.loadFileAsString() == validText,
                  "An invalid save replaced the existing preset.");
    invalid = captured;
    invalid.parameters.front().value = std::numeric_limits<float>::infinity();
    requirePreset(ADIQPresetStore::validate(processor, invalid).failed(), "Infinite preset value was accepted.");
    invalid = captured;
    invalid.parameters.front().value = 1000000.0f;
    requirePreset(ADIQPresetStore::validate(processor, invalid).failed(), "Out-of-range preset value was accepted.");
    invalid = captured;
    invalid.parameters.back().id = invalid.parameters.front().id;
    requirePreset(ADIQPresetStore::validate(processor, invalid).failed(), "Duplicate preset parameter was accepted.");
    invalid = captured;
    invalid.parameters.back().id = "unsupportedParameter";
    requirePreset(ADIQPresetStore::validate(processor, invalid).failed(), "Unknown preset parameter was accepted.");
    invalid = captured;
    invalid.parameters.pop_back();
    requirePreset(ADIQPresetStore::validate(processor, invalid).failed(), "Incomplete preset was accepted.");
    invalid = captured;
    invalid.name = "";
    requirePreset(ADIQPresetStore::validate(processor, invalid).failed(), "Empty preset name was accepted.");
    invalid.name = juce::String::repeatedString("a", 129);
    requirePreset(ADIQPresetStore::validate(processor, invalid).failed(), "Oversized preset name was accepted.");
    invalid.name = "invalid\nname";
    requirePreset(ADIQPresetStore::validate(processor, invalid).failed(), "Control character in preset name was accepted.");
    invalid = captured;
    for (auto& entry : invalid.parameters)
        if (entry.id == "total_filter_structure")
            entry.value = 0.5f;
    requirePreset(ADIQPresetStore::validate(processor, invalid).failed(), "Fractional discrete preset value was accepted.");

    int rejectedFiles = 0;
    const auto expectRejected = [&]
    {
        auto output = captured;
        requirePreset(ADIQPresetStore::load(file, processor, output).failed(), "An invalid preset file was accepted.");
        requirePreset(samePreset(output, captured), "Rejected preset changed the output snapshot.");
        requirePreset(samePreset(ADIQPresetStore::capture(processor, captured.name), captured), "Rejected preset changed processor parameters.");
        ++rejectedFiles;
    };
    auto document = parsePresetDocument(validText);
    document.getDynamicObject()->setProperty("version", adiq::stateVersion + 1);
    writePresetDocument(file, document);
    expectRejected();
    document = parsePresetDocument(validText);
    document.getDynamicObject()->setProperty("format", "Different format");
    writePresetDocument(file, document);
    expectRejected();
    document = parsePresetDocument(validText);
    document.getDynamicObject()->setProperty("editorWidth", 1920);
    writePresetDocument(file, document);
    expectRejected();
    document = parsePresetDocument(validText);
    document.getDynamicObject()->setProperty("name", "");
    writePresetDocument(file, document);
    expectRejected();
    document = parsePresetDocument(validText);
    document["parameters"].getArray()->removeLast();
    writePresetDocument(file, document);
    expectRejected();
    document = parsePresetDocument(validText);
    auto* values = document["parameters"].getArray();
    values->getReference(values->size() - 1).getDynamicObject()->setProperty("id", values->getReference(0)["id"]);
    writePresetDocument(file, document);
    expectRejected();
    document = parsePresetDocument(validText);
    document["parameters"].getArray()->getReference(0).getDynamicObject()->setProperty("id", "unsupportedParameter");
    writePresetDocument(file, document);
    expectRejected();
    document = parsePresetDocument(validText);
    document["parameters"].getArray()->getReference(0).getDynamicObject()->setProperty("value", true);
    writePresetDocument(file, document);
    expectRejected();
    document = parsePresetDocument(validText);
    document["parameters"].getArray()->getReference(0).getDynamicObject()->setProperty("value", "nan");
    writePresetDocument(file, document);
    expectRejected();
    document = parsePresetDocument(validText);
    document["parameters"].getArray()->getReference(0).getDynamicObject()->setProperty("value", 1.0e100);
    writePresetDocument(file, document);
    expectRejected();
    document = parsePresetDocument(validText);
    document["parameters"].getArray()->getReference(0).getDynamicObject()->setProperty("value", -1000000.0);
    writePresetDocument(file, document);
    expectRejected();
    requirePreset(file.replaceWithText("{ malformed json }"), "Malformed preset fixture could not be written.");
    expectRejected();
    requirePreset(file.replaceWithText(""), "Empty preset fixture could not be written.");
    expectRejected();
    requirePreset(file.replaceWithText(juce::String::repeatedString(" ", ADIQPresetStore::maximumFileBytes + 1)),
                  "Oversized preset fixture could not be written.");
    expectRejected();
    requirePreset(file.replaceWithText(juce::String::repeatedString("[", 64) + "0" + juce::String::repeatedString("]", 64)),
                  "Nested preset fixture could not be written.");
    expectRejected();
    juce::MemoryBlock invalidUtf8;
    invalidUtf8.append(validText.toRawUTF8(), validText.getNumBytesAsUTF8());
    const unsigned char invalidByte = 0xff;
    invalidUtf8.append(&invalidByte, sizeof(invalidByte));
    requirePreset(file.replaceWithData(invalidUtf8.getData(), invalidUtf8.getSize()), "Invalid UTF-8 fixture could not be written.");
    expectRejected();
    juce::MemoryBlock nullTerminated(validText.toRawUTF8(), validText.getNumBytesAsUTF8() + 1);
    requirePreset(file.replaceWithData(nullTerminated.getData(), nullTerminated.getSize()), "Null character fixture could not be written.");
    expectRejected();

    juce::TemporaryFile wrongExtension(".txt");
    requirePreset(ADIQPresetStore::save(wrongExtension.getFile(), processor, captured).failed(), "Preset save accepted an unsupported extension.");
    requirePreset(ADIQPresetStore::load(wrongExtension.getFile(), processor, loaded).failed(), "Preset load accepted an unsupported extension.");
    requirePreset(ADIQPresetStore::userPresetDirectory()
                      == juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory).getChildFile("ADI/ADI-Q/Presets"),
                  "User presets are not stored in the application data directory.");
    requirePreset(samePreset(ADIQPresetStore::factoryInit(processor), initial), "Factory Init depends on the current patch.");
    std::cout << "PASS: preset defaults, physical-value capture, atomic replacement, parameter-only round trip, "
              << rejectedFiles << " rejected invalid files, schema validation, and unchanged state on rejection\n";
}
