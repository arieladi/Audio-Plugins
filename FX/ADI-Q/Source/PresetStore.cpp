#include "PresetStore.h"
#include "Parameters.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <map>
#include <set>

namespace
{
using ParameterMap = std::map<juce::String, const juce::RangedAudioParameter*>;

ParameterMap parameterMap(const juce::AudioProcessor& processor)
{
    ParameterMap parameters;
    for (const auto* parameter : processor.getParameters())
        if (const auto* ranged = dynamic_cast<const juce::RangedAudioParameter*>(parameter))
            parameters.emplace(ranged->paramID, ranged);
    return parameters;
}

float physicalValue(const juce::RangedAudioParameter& parameter)
{
    if (const auto* continuous = dynamic_cast<const juce::AudioParameterFloat*>(&parameter))
        return continuous->get();
    return parameter.convertFrom0to1(parameter.getValue());
}

bool validName(const juce::String& name)
{
    if (name.isEmpty() || name.length() > 128 || name != name.trim())
        return false;
    for (auto character : name)
        if (character < 32 || character == 127)
            return false;
    return true;
}

bool boundedJsonDepth(const juce::String& text)
{
    int depth = 0;
    bool quoted = false;
    bool escaped = false;
    for (auto character : text)
    {
        if (quoted)
        {
            if (escaped)
                escaped = false;
            else if (character == '\\')
                escaped = true;
            else if (character == '"')
                quoted = false;
        }
        else if (character == '"')
            quoted = true;
        else if (character == '{' || character == '[')
        {
            if (++depth > 8)
                return false;
        }
        else if (character == '}' || character == ']')
        {
            if (--depth < 0)
                return false;
        }
    }
    return depth == 0 && !quoted;
}

juce::var documentFor(const ADIQPresetStore::Preset& preset)
{
    auto document = std::make_unique<juce::DynamicObject>();
    document->setProperty("format", "ADI-Q preset");
    document->setProperty("version", adiq::stateVersion);
    document->setProperty("name", preset.name);
    juce::Array<juce::var> values;
    for (const auto& parameter : preset.parameters)
    {
        auto value = std::make_unique<juce::DynamicObject>();
        value->setProperty("id", parameter.id);
        value->setProperty("value", static_cast<double>(parameter.value));
        values.add(juce::var(value.release()));
    }
    document->setProperty("parameters", values);
    return juce::var(document.release());
}
}

ADIQPresetStore::Preset ADIQPresetStore::capture(const juce::AudioProcessor& processor, const juce::String& name)
{
    Preset preset { name.trim(), {} };
    for (const auto* parameter : processor.getParameters())
        if (const auto* ranged = dynamic_cast<const juce::RangedAudioParameter*>(parameter))
            preset.parameters.push_back({ ranged->paramID, physicalValue(*ranged) });
    return preset;
}

ADIQPresetStore::Preset ADIQPresetStore::factoryInit(const juce::AudioProcessor& processor)
{
    Preset preset { "Init", {} };
    for (const auto* parameter : processor.getParameters())
        if (const auto* ranged = dynamic_cast<const juce::RangedAudioParameter*>(parameter))
        {
            const auto initial = ranged->convertFrom0to1(ranged->getDefaultValue());
            preset.parameters.push_back({ ranged->paramID, ranged->getNormalisableRange().snapToLegalValue(initial) });
        }
    return preset;
}

juce::Result ADIQPresetStore::validate(const juce::AudioProcessor& processor, const Preset& preset)
{
    if (!validName(preset.name))
        return juce::Result::fail("Preset names must contain 1 to 128 printable characters without surrounding spaces.");
    const auto expected = parameterMap(processor);
    if (expected.empty() || expected.size() != static_cast<size_t>(processor.getParameters().size()))
        return juce::Result::fail("The processor parameter schema is invalid.");
    if (preset.parameters.size() != expected.size())
        return juce::Result::fail("The preset must contain every current sound parameter exactly once.");
    std::set<juce::String> found;
    for (const auto& entry : preset.parameters)
    {
        const auto parameter = expected.find(entry.id);
        if (parameter == expected.end())
            return juce::Result::fail("Unknown preset parameter: " + entry.id);
        if (!found.insert(entry.id).second)
            return juce::Result::fail("Duplicate preset parameter: " + entry.id);
        const auto& range = parameter->second->getNormalisableRange();
        if (!std::isfinite(entry.value) || entry.value < range.start || entry.value > range.end)
            return juce::Result::fail("Preset parameter is outside its supported range: " + entry.id);
        if (parameter->second->isDiscrete() && entry.value != range.snapToLegalValue(entry.value))
            return juce::Result::fail("Preset parameter requires a discrete choice: " + entry.id);
    }
    return juce::Result::ok();
}

juce::Result ADIQPresetStore::save(const juce::File& file, const juce::AudioProcessor& processor, const Preset& preset)
{
    if (!file.hasFileExtension("adi-q"))
        return juce::Result::fail("ADI-Q presets must use the .adi-q extension.");
    if (const auto checked = validate(processor, preset); checked.failed())
        return checked;
    const auto json = juce::JSON::toString(documentFor(preset), false, 17);
    const auto size = json.getNumBytesAsUTF8();
    if (size == 0 || size > static_cast<size_t>(maximumFileBytes))
        return juce::Result::fail("The preset exceeds the supported file size.");
    if (const auto created = file.getParentDirectory().createDirectory(); created.failed())
        return created;
    if (file.isDirectory())
        return juce::Result::fail("The preset destination is a directory.");
    juce::TemporaryFile temporary(file);
    {
        auto output = temporary.getFile().createOutputStream();
        if (output == nullptr || !output->openedOk())
            return juce::Result::fail("The temporary preset file could not be opened.");
        if (!output->setPosition(0) || output->truncate().failed() || !output->write(json.toRawUTF8(), size))
            return juce::Result::fail("The preset could not be written. The existing file was not replaced.");
        output->flush();
        if (output->getStatus().failed())
            return output->getStatus();
    }
    if (!temporary.overwriteTargetFileWithTemporary())
        return juce::Result::fail("The preset could not replace the destination file.");
    return juce::Result::ok();
}

juce::Result ADIQPresetStore::load(const juce::File& file, const juce::AudioProcessor& processor, Preset& preset)
{
    if (!file.hasFileExtension("adi-q"))
        return juce::Result::fail("ADI-Q presets must use the .adi-q extension.");
    auto input = file.createInputStream();
    if (input == nullptr || input->getStatus().failed())
        return juce::Result::fail("The preset file could not be opened.");
    if (input->getTotalLength() <= 0 || input->getTotalLength() > maximumFileBytes)
        return juce::Result::fail("The preset file is empty or exceeds 256 KiB.");
    juce::MemoryBlock bytes;
    input->readIntoMemoryBlock(bytes, maximumFileBytes + 1);
    if (input->getStatus().failed() || bytes.isEmpty() || bytes.getSize() > static_cast<size_t>(maximumFileBytes))
        return juce::Result::fail("The preset file could not be read safely.");
    if (!juce::CharPointer_UTF8::isValidString(static_cast<const char*>(bytes.getData()), static_cast<int>(bytes.getSize())))
        return juce::Result::fail("The preset file is not valid UTF-8.");
    if (std::memchr(bytes.getData(), 0, bytes.getSize()) != nullptr)
        return juce::Result::fail("The preset file contains an invalid null character.");
    const auto text = juce::String::fromUTF8(static_cast<const char*>(bytes.getData()), static_cast<int>(bytes.getSize()));
    if (!boundedJsonDepth(text))
        return juce::Result::fail("The preset file contains malformed or excessively nested JSON.");
    juce::var document;
    if (const auto parsed = juce::JSON::parse(text, document); parsed.failed())
        return juce::Result::fail("The preset file contains invalid JSON.");
    const auto* object = document.getDynamicObject();
    if (object == nullptr || object->getProperties().size() != 4
        || !object->getProperty("format").isString() || object->getProperty("format").toString() != "ADI-Q preset")
        return juce::Result::fail("This file is not an ADI-Q preset.");
    const auto& version = object->getProperty("version");
    if (!version.isInt() || adiq::parameterCountForVersion(static_cast<int>(version)) == 0)
        return juce::Result::fail("This preset format version is not supported.");
    const auto& name = object->getProperty("name");
    const auto* values = object->getProperty("parameters").getArray();
    if (!name.isString() || values == nullptr)
        return juce::Result::fail("The preset name or parameter list is invalid.");
    Preset loaded { name.toString(), {} };
    const auto expectedParameterCount = adiq::parameterCountForVersion(static_cast<int>(version));
    if (values->size() != expectedParameterCount)
        return juce::Result::fail("The preset must contain every current sound parameter exactly once.");
    for (const auto& value : *values)
    {
        const auto* entry = value.getDynamicObject();
        if (entry == nullptr || entry->getProperties().size() != 2)
            return juce::Result::fail("A preset parameter entry is malformed.");
        const auto& identifier = entry->getProperty("id");
        const auto& number = entry->getProperty("value");
        if (!identifier.isString() || !(number.isInt() || number.isInt64() || number.isDouble()))
            return juce::Result::fail("Preset parameter identifiers must be strings and values must be numbers.");
        if (!adiq::isParameterInVersion(processor, identifier.toString(), static_cast<int>(version)))
            return juce::Result::fail("The legacy preset contains an unsupported parameter.");
        const auto physical = static_cast<double>(number);
        if (!std::isfinite(physical) || std::abs(physical) > static_cast<double>(std::numeric_limits<float>::max()))
            return juce::Result::fail("Preset parameter values must be finite.");
        loaded.parameters.push_back({ identifier.toString(), static_cast<float>(physical) });
    }
    if (expectedParameterCount < processor.getParameters().size())
    {
        const auto initial = factoryInit(processor);
        loaded.parameters.insert(loaded.parameters.end(), initial.parameters.begin() + expectedParameterCount,
            initial.parameters.end());
    }
    if (const auto checked = validate(processor, loaded); checked.failed())
        return checked;
    preset = std::move(loaded);
    return juce::Result::ok();
}

juce::File ADIQPresetStore::userPresetDirectory()
{
    return juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory)
        .getChildFile("ADI").getChildFile("ADI-Q").getChildFile("Presets");
}

juce::Array<juce::File> ADIQPresetStore::userPresets()
{
    auto files = userPresetDirectory().findChildFiles(juce::File::findFiles, false, "*.adi-q");
    std::sort(files.begin(), files.end(), [](const auto& first, const auto& second)
    {
        return first.getFileName().compareIgnoreCase(second.getFileName()) < 0;
    });
    return files;
}
