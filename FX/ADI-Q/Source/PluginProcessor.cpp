#include "PluginProcessor.h"
#include <type_traits>
#include "PluginEditor.h"
#include "Parameters.h"

#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <unordered_set>

namespace
{
constexpr int maximumStateBytes = 131072;

bool hasBoundedJsonDepth(const char* data, int size)
{
    int depth = 0;
    bool quoted = false;
    bool escaped = false;
    for (int index = 0; index < size; ++index)
    {
        const auto character = data[index];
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

bool isNumber(const juce::var& value)
{
    return value.isInt() || value.isInt64() || value.isDouble();
}

float physicalValue(const juce::RangedAudioParameter& parameter)
{
    if (const auto* continuous = dynamic_cast<const juce::AudioParameterFloat*>(&parameter))
        return continuous->get();
    return parameter.convertFrom0to1(parameter.getValue());
}

float normalizedStateValue(const juce::RangedAudioParameter& parameter, float physical)
{
    const auto initial = parameter.convertTo0to1(physical);
    if (parameter.convertFrom0to1(initial) == physical)
        return initial;

    // Log ranges can round the inverse onto the next step. Saved values came
    // from the forward map, so look for the float that actually produces them.
    // This search is confined to state restore, outside the audio callback.
    auto lower = std::bit_cast<std::uint32_t>(0.0f);
    auto upper = std::bit_cast<std::uint32_t>(1.0f);
    while (lower < upper)
    {
        const auto middle = lower + (upper - lower) / 2;
        if (parameter.convertFrom0to1(std::bit_cast<float>(middle)) < physical)
            lower = middle + 1;
        else
            upper = middle;
    }
    const auto candidate = std::bit_cast<float>(lower);
    return parameter.convertFrom0to1(candidate) == physical ? candidate : initial;
}
}

ADIQAudioProcessor::ADIQAudioProcessor()
    : CheckedStateProcessor(BusesProperties().withInput("Input", juce::AudioChannelSet::stereo(), true)
        .withInput("Sidechain", juce::AudioChannelSet::stereo(), false)
        .withOutput("Output", juce::AudioChannelSet::stereo(), true)),
      parameters(*this, nullptr, "ADI-Q-Parameters", adiq::parameterLayout()),
      controller(*this), globalAttachment(*this, parameters, controller)
{
    externalSidechain = parameters.getRawParameterValue(zlp::PExtSide::kID);
    bypassParameter = parameters.getRawParameterValue(zlp::PBypass::kID);
    hostBypassParameter = parameters.getParameter(zlp::PBypass::kID);
    spectralResolution = parameters.getRawParameterValue("spectral_resolution");
    gainScale = parameters.getRawParameterValue("total_gain_scale");
    midiParameters.reserve(static_cast<size_t>(getParameters().size()));
    midiFrequencyParameters.reserve(static_cast<size_t>(getParameters().size()));
    for (auto* parameter : getParameters())
    {
        auto* ranged = dynamic_cast<juce::RangedAudioParameter*>(parameter);
        midiParameters.push_back(ranged);
        midiFrequencyParameters.push_back(ranged != nullptr && ranged->paramID.startsWith(zlp::PFreq::kID));
    }
    const std::array<const char*, 22> extendedIds { "slope", "spectral_on", "spectral_density",
        "spectral_tilt", "spectral_auto", "filter_status", "filter_type", "freq", "q", "gain",
        "target_gain", "threshold", "attack", "release", "lr_mode", "dynamic_on",
        "dynamic_bypass", "side_swap", "side_link", "order", "spectral_slope", "spectral_key" };
    for (size_t index = 0; index < zlp::kBandNum; ++index)
    {
        filterAttachments[index] = std::make_unique<zlp::FilterAttach>(*this, parameters, controller, index);
        dynamicAttachments[index] = std::make_unique<zlp::FilterDynamicAttach>(*this, parameters, controller, index);
        sideAttachments[index] = std::make_unique<zlp::FilterSideAttach>(*this, parameters, controller, index);
        for (size_t field = 0; field < extendedIds.size(); ++field)
            extendedParameters[index].values[field] = parameters.getRawParameterValue(bandParameterId(extendedIds[field], index));
    }
    addListener(this);
}

ADIQAudioProcessor::~ADIQAudioProcessor()
{
    removeListener(this);
}

void ADIQAudioProcessor::prepareToPlay(double sampleRate, int maximumExpectedSamplesPerBlock)
{
    prepared = false;
    sampleRate = std::isfinite(sampleRate) && sampleRate > 0.0 ? sampleRate : 48000.0;
    preparedCapacity = juce::jlimit(16, 65536, maximumExpectedSamplesPerBlock);
    for (size_t channel = 0; channel < 2; ++channel)
    {
        mainStorage[channel].assign(static_cast<size_t>(preparedCapacity), 0.0);
        sideStorage[channel].assign(static_cast<size_t>(preparedCapacity), 0.0);
        mainPointers[channel] = mainStorage[channel].data();
        sidePointers[channel] = sideStorage[channel].data();
    }
    for (auto& channel : spectrumInput)
        channel.assign(static_cast<size_t>(preparedCapacity), 0.0f);
    spectralDynamics.prepare(sampleRate, preparedCapacity);
    for (auto& channel : detectorDelay)
        channel.assign(static_cast<size_t>(spectralDynamics.maximumLatency()), 0.0);
    spectralLatency = -1;
    synchronizeExtendedParameters(true);
    controller.prepare(sampleRate, static_cast<size_t>(preparedCapacity));
    setLatencySamples(controller.getBaseLatency() + spectralLatency);
    currentSampleRate.store(sampleRate, std::memory_order_relaxed);
    prepared = true;
}

void ADIQAudioProcessor::releaseResources()
{
    prepared = false;
}

void ADIQAudioProcessor::synchronizeExtendedParameters(bool force) noexcept
{
    // JUCE forwards the host notification after its parameter listeners update
    // the raw values. A write during this scan will also be seen next block.
    const auto revision = parameterRevision.load(std::memory_order_acquire);
    if (!force && revision == appliedRevision)
        return;
    appliedRevision = revision;
    bool bandsChanged = false;
    const auto scale = gainScale->load(std::memory_order_relaxed) * 0.01f;
    const auto external = externalSidechain->load(std::memory_order_relaxed) > 0.5f;
    for (size_t index = 0; index < currentSpectralBands.size(); ++index)
    {
        const auto read = [&](size_t field) { return extendedParameters[index].values[field]->load(std::memory_order_relaxed); };
        const auto slope = read(0);
        if (slope != currentFractionalSlopes[index])
        {
            currentFractionalSlopes[index] = slope;
            controller.setFractionalSlope(index, slope);
        }
        auto& current = currentSpectralBands[index];
        const bool spectral = read(1) > 0.5f;
        const auto type = spectral ? static_cast<int>(read(6)) : -1;
        const auto status = spectral ? read(5) : 0.0f;
        const bool enabled = status > 0.5f && (type == 0 || type == 1 || type == 3);
        if (!enabled)
        {
            if (current.enabled)
            {
                controller.setSpectralBand(index, false);
                current = {};
                bandsChanged = true;
            }
            continue;
        }
        if (!current.enabled)
            controller.setSpectralBand(index, true);
        SpectralDynamics::Band band;
        band.enabled = true;
        band.bypassed = status < 1.5f;
        const auto sourceChoice = static_cast<int>(read(21));
        band.externalSidechain = sourceChoice == 2 || (sourceChoice == 0 && external);
        band.automaticThreshold = read(4) > 0.5f;
        band.frequencyHz = read(7);
        const auto orderChoice = std::clamp(static_cast<int>(read(19)), 0, static_cast<int>(zlp::POrder::kOrderArray.size()) - 1);
        band.order = adiq::spectralOrder(static_cast<int>(zlp::POrder::kOrderArray[static_cast<size_t>(orderChoice)]),
                                        static_cast<int>(read(20)));
        band.q = read(8);
        band.staticGainDb = std::clamp(read(9) * scale, -30.0f, 30.0f);
        band.rangeDb = read(15) > 0.5f && read(16) < 0.5f
            ? std::clamp(read(10) * scale, -30.0f, 30.0f) - band.staticGainDb : 0.0f;
        band.thresholdDb = read(11);
        band.density = read(2) * 0.01f;
        band.tiltDbPerOctave = read(3) > 0.5f ? 3.0f : 0.0f;
        band.attackMs = read(12);
        band.releaseMs = read(13);
        band.routing = static_cast<SpectralDynamics::Routing>(static_cast<int>(read(14)));
        band.shape = type == 1 ? SpectralDynamics::Shape::LowShelf
            : type == 3 ? SpectralDynamics::Shape::HighShelf : SpectralDynamics::Shape::Bell;
        if (band != current)
        {
            current = band;
            bandsChanged = true;
        }
    }
    spectralDynamics.setResolution(static_cast<SpectralDynamics::Resolution>(static_cast<int>(spectralResolution->load(std::memory_order_relaxed))));
    if (bandsChanged)
        spectralDynamics.setBands(currentSpectralBands);
    const auto latency = spectralDynamics.latencySamples();
    if (spectralLatency != latency)
    {
        spectralLatency = latency;
        detectorDelayPosition = 0;
        detectorDelayFilled = false;
        controller.setAdditionalLatency(latency);
    }
}

void ADIQAudioProcessor::delayDetector(int samples) noexcept
{
    int offset = 0;
    while (offset < samples)
    {
        const int count = std::min(samples - offset, spectralLatency - detectorDelayPosition);
        for (size_t channel = 0; channel < sidePointers.size(); ++channel)
        {
            auto* key = sidePointers[channel] + offset;
            auto* delayedKey = detectorDelay[channel].data() + detectorDelayPosition;
            if (detectorDelayFilled) std::swap_ranges(key, key + count, delayedKey);
            else
            {
                std::copy_n(key, count, delayedKey);
                std::fill_n(key, count, 0.0);
            }
        }
        offset += count;
        detectorDelayPosition += count;
        if (detectorDelayPosition == spectralLatency)
        {
            detectorDelayPosition = 0;
            detectorDelayFilled = true;
        }
    }
}

bool ADIQAudioProcessor::isBusesLayoutSupported(const BusesLayout& layouts) const
{
    const auto main = layouts.getMainInputChannelSet();
    if ((main != juce::AudioChannelSet::mono() && main != juce::AudioChannelSet::stereo())
        || main != layouts.getMainOutputChannelSet())
        return false;
    if (layouts.inputBuses.size() < 2)
        return true;
    const auto side = layouts.getChannelSet(true, 1);
    return side.isDisabled() || side == juce::AudioChannelSet::mono() || side == juce::AudioChannelSet::stereo();
}

template <typename Sample>
void ADIQAudioProcessor::process(juce::AudioBuffer<Sample>& buffer, bool forceBypass)
{
    juce::ScopedNoDenormals noDenormals;
    const auto mainChannels = getMainBusNumOutputChannels();
    if (!prepared || mainChannels < 1 || buffer.getNumChannels() < mainChannels)
    {
        for (int channel = 0; channel < std::min(mainChannels, buffer.getNumChannels()); ++channel)
            buffer.clear(channel, 0, buffer.getNumSamples());
        return;
    }
    const auto sideChannels = getChannelCountOfBus(true, 1);
    const bool hasPhysicalKey = sideChannels > 0 && buffer.getNumChannels() >= mainChannels + sideChannels;
    const bool useExternal = hasPhysicalKey && externalSidechain->load(std::memory_order_relaxed) > 0.5f;
    const bool bypass = forceBypass || bypassParameter->load(std::memory_order_relaxed) > 0.5f;
    const bool capture = spectrumEnabled.load(std::memory_order_relaxed);
    synchronizeExtendedParameters();
    const bool spectralKeyAvailable = hasPhysicalKey && spectralLatency > 0 && spectralDynamics.needsExternalKey();
    for (int offset = 0; offset < buffer.getNumSamples(); offset += preparedCapacity)
    {
        const auto count = std::min(preparedCapacity, buffer.getNumSamples() - offset);
        const auto controllerNeedsKey = controller.beginBuffer();
        for (int channel = 0; channel < 2; ++channel)
        {
            const auto* source = buffer.getReadPointer(std::min(channel, mainChannels - 1), offset);
            std::copy_n(source, count, mainPointers[static_cast<size_t>(channel)]);
            // The spectral detector delay needs the key's history even before a
            // conventional dynamic band switches on.
            if (controllerNeedsKey || spectralLatency != 0)
            {
                const auto* detector = useExternal
                    ? buffer.getReadPointer(mainChannels + std::min(channel, sideChannels - 1), offset) : source;
                std::copy_n(detector, count, sidePointers[static_cast<size_t>(channel)]);
            }
        }
        if (capture)
            for (int index = 0; index < count; ++index)
            {
                spectrumInput[0][static_cast<size_t>(index)] = static_cast<float>(mainPointers[0][index]);
                spectrumInput[1][static_cast<size_t>(index)] = static_cast<float>(mainPointers[1][index]);
            }
        if (spectralLatency > 0)
        {
            const auto spectralBypass = bypass || controller.isSoloActive();
            if (spectralKeyAvailable)
            {
                // Read the original bus at its native precision. The ordinary detector's
                // delayed stream can follow a different input without a second conversion.
                const Sample* key[] { buffer.getReadPointer(mainChannels, offset),
                                      buffer.getReadPointer(mainChannels + std::min(1, sideChannels - 1), offset) };
                if constexpr (std::is_same_v<Sample, float>)
                    spectralDynamics.processWithFloatKey(mainPointers.data(), key, 2, count, spectralBypass);
                else
                    spectralDynamics.process(mainPointers.data(), key, 2, count, spectralBypass);
            }
            else
            {
                spectralDynamics.process(mainPointers.data(), nullptr, 2, count, spectralBypass);
            }
            delayDetector(count);
        }
        if (bypass)
            controller.processPrepared<true>(mainPointers, sidePointers, static_cast<size_t>(count));
        else
            controller.processPrepared<false>(mainPointers, sidePointers, static_cast<size_t>(count));
        if (capture)
            spectrum.push(spectrumInput[0].data(), spectrumInput[1].data(), mainPointers[0], mainPointers[1], count);
        for (int channel = 0; channel < mainChannels; ++channel)
        {
            auto* destination = buffer.getWritePointer(channel, offset);
            for (int index = 0; index < count; ++index)
                destination[index] = static_cast<Sample>(mainPointers[static_cast<size_t>(channel)][index]);
        }
    }
}

bool ADIQAudioProcessor::armMidiLearn(const juce::String& parameterId)
{
    const auto* parameter = parameters.getParameter(parameterId);
    return parameter != nullptr && midiLearn.arm(parameter->getParameterIndex(), static_cast<int>(midiParameters.size()));
}

void ADIQAudioProcessor::processMidi(const juce::MidiBuffer& midi)
{
    for (const auto metadata : midi)
    {
        if (metadata.numBytes != 3 || (metadata.data[0] & 0xf0) != 0xb0) continue;
        const auto change = midiLearn.controller(metadata.data[1], metadata.data[2], static_cast<int>(midiParameters.size()));
        if (change.parameterIndex < 0) continue;
        if (auto* parameter = midiParameters[static_cast<size_t>(change.parameterIndex)])
        {
            const auto normalised = midiFrequencyParameters[static_cast<size_t>(change.parameterIndex)]
                ? parameter->convertTo0to1(midiFrequencyRange.convertFrom0to1(change.normalised)) : change.normalised;
            if (parameter->getValue() != normalised) parameter->setValueNotifyingHost(normalised);
        }
    }
}

void ADIQAudioProcessor::processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    processMidi(midi);
    process(buffer, false);
}

void ADIQAudioProcessor::processBlock(juce::AudioBuffer<double>& buffer, juce::MidiBuffer& midi)
{
    processMidi(midi);
    process(buffer, false);
}

void ADIQAudioProcessor::processBlockBypassed(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    processMidi(midi);
    process(buffer, true);
}

void ADIQAudioProcessor::processBlockBypassed(juce::AudioBuffer<double>& buffer, juce::MidiBuffer& midi)
{
    processMidi(midi);
    process(buffer, true);
}

juce::AudioProcessorParameter* ADIQAudioProcessor::getBypassParameter() const
{
    return hostBypassParameter;
}

juce::AudioProcessorEditor* ADIQAudioProcessor::createEditor()
{
    return new ADIQAudioProcessorEditor(*this);
}

void ADIQAudioProcessor::getStateInformation(juce::MemoryBlock& destination)
{
    auto document = std::make_unique<juce::DynamicObject>();
    document->setProperty("format", "ADI-Q-State");
    document->setProperty("version", adiq::stateVersion);
    juce::Array<juce::var> values;
    for (auto* parameter : getParameters())
        if (auto* ranged = dynamic_cast<juce::RangedAudioParameter*>(parameter))
        {
            auto entry = std::make_unique<juce::DynamicObject>();
            entry->setProperty("id", ranged->paramID);
            entry->setProperty("value", static_cast<double>(physicalValue(*ranged)));
            values.add(juce::var(entry.release()));
        }
    document->setProperty("parameters", values);
    juce::Array<juce::var> mappings;
    const auto learned = midiLearn.snapshot();
    for (size_t controllerNumber = 0; controllerNumber < learned.size(); ++controllerNumber)
        if (const auto parameterIndex = learned[controllerNumber];
            parameterIndex >= 0 && parameterIndex < static_cast<int>(midiParameters.size()))
            if (const auto* parameter = midiParameters[static_cast<size_t>(parameterIndex)])
            {
                auto entry = std::make_unique<juce::DynamicObject>();
                entry->setProperty("controller", static_cast<int>(controllerNumber));
                entry->setProperty("parameter", parameter->paramID);
                mappings.add(juce::var(entry.release()));
            }
    document->setProperty("midiMappings", mappings);
    const auto text = juce::JSON::toString(juce::var(document.release()), true, 17);
    destination.replaceAll(text.toRawUTF8(), static_cast<size_t>(text.getNumBytesAsUTF8()));
}

bool ADIQAudioProcessor::restoreState(const void* data, int sizeInBytes)
{
    if (data == nullptr || sizeInBytes <= 0 || sizeInBytes > maximumStateBytes
        || std::memchr(data, 0, static_cast<size_t>(sizeInBytes)) != nullptr)
        return false;
    const auto* characters = static_cast<const char*>(data);
    if (!juce::CharPointer_UTF8::isValidString(characters, sizeInBytes)
        || !hasBoundedJsonDepth(characters, sizeInBytes))
        return false;
    juce::var document;
    if (juce::JSON::parse(juce::String::fromUTF8(characters, sizeInBytes), document).failed())
        return false;
    const auto* object = document.getDynamicObject();
    if (object == nullptr || object->getProperties().size() != (object->hasProperty("midiMappings") ? 4 : 3)
        || object->getProperty("format") != juce::var("ADI-Q-State")
        || !object->getProperty("version").isInt())
        return false;
    const auto version = static_cast<int>(object->getProperty("version"));
    const auto expectedParameterCount = adiq::parameterCountForVersion(version);
    if (expectedParameterCount == 0)
        return false;
    adiq::MidiLearn::Mapping learned;
    learned.fill(-1);
    if (object->hasProperty("midiMappings"))
    {
        const auto* mappings = object->getProperty("midiMappings").getArray();
        if (mappings == nullptr || mappings->size() > adiq::MidiLearn::controllerCount) return false;
        for (const auto& mapping : *mappings)
        {
            const auto* entry = mapping.getDynamicObject();
            if (entry == nullptr || entry->getProperties().size() != 2
                || !entry->getProperty("controller").isInt() || !entry->getProperty("parameter").isString()) return false;
            const auto controllerNumber = static_cast<int>(entry->getProperty("controller"));
            const auto* parameter = parameters.getParameter(entry->getProperty("parameter").toString());
            if (controllerNumber < 0 || controllerNumber >= adiq::MidiLearn::controllerCount || parameter == nullptr
                || parameter->getParameterIndex() >= expectedParameterCount
                || learned[static_cast<size_t>(controllerNumber)] >= 0) return false;
            learned[static_cast<size_t>(controllerNumber)] = parameter->getParameterIndex();
        }
    }
    const auto* values = object->getProperty("parameters").getArray();
    if (values == nullptr || values->size() != expectedParameterCount)
        return false;
    std::unordered_set<std::string> seen;
    std::vector<std::pair<juce::String, float>> validated;
    validated.reserve(static_cast<size_t>(values->size()));
    for (const auto& entry : *values)
    {
        const auto* valueObject = entry.getDynamicObject();
        if (valueObject == nullptr || valueObject->getProperties().size() != 2
            || !valueObject->getProperty("id").isString() || !isNumber(valueObject->getProperty("value")))
            return false;
        const auto identifier = valueObject->getProperty("id").toString();
        auto* parameter = parameters.getParameter(identifier);
        const auto value = static_cast<double>(valueObject->getProperty("value"));
        if (parameter == nullptr || !seen.insert(identifier.toStdString()).second || !std::isfinite(value)
            || parameter->getParameterIndex() >= expectedParameterCount)
            return false;
        const auto& range = parameter->getNormalisableRange();
        if (value < static_cast<double>(range.start) || value > static_cast<double>(range.end))
            return false;
        if (parameter->isDiscrete() && value != static_cast<double>(range.snapToLegalValue(static_cast<float>(value))))
            return false;
        validated.emplace_back(identifier, static_cast<float>(value));
    }
    auto state = parameters.copyState();
    if (expectedParameterCount < getParameters().size())
        for (int index = expectedParameterCount; index < getParameters().size(); ++index)
            if (auto* parameter = dynamic_cast<juce::RangedAudioParameter*>(getParameters()[index]))
            {
                auto child = state.getChildWithProperty("id", parameter->paramID);
                if (!child.isValid())
                    return false;
                validated.emplace_back(parameter->paramID, parameter->convertFrom0to1(parameter->getDefaultValue()));
            }
    for (const auto& [identifier, value] : validated)
    {
        auto child = state.getChildWithProperty("id", identifier);
        if (!child.isValid())
            return false;
        child.setProperty("value", value, nullptr);
    }
    history.clearForRestore([&]
    {
        controller.beginStateRestore();
        midiLearn.restore(learned);
        parameters.replaceState(state);
        for (const auto& [identifier, restoredValue] : validated)
        {
            auto* parameter = parameters.getParameter(identifier);
            if (physicalValue(*parameter) != restoredValue)
                parameter->setValueNotifyingHost(normalizedStateValue(*parameter, restoredValue));
        }
        controller.finishStateRestore();
    });
    return true;
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new ADIQAudioProcessor();
}
