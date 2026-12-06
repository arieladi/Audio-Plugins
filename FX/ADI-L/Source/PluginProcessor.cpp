#include "PluginProcessor.h"
#include "PluginEditor.h"
#include "Dsp/ChannelGroups.h"
#include <cmath>

namespace
{
constexpr int maximumDocumentBytes = 256 * 1024;

bool number(const juce::var& value)
{
    return value.isInt() || value.isInt64() || value.isDouble();
}

bool integer(const juce::var& value, int minimum, int maximum)
{
    if (!number(value)) return false;
    const auto physical = static_cast<double>(value);
    return std::isfinite(physical) && physical >= minimum && physical <= maximum && std::floor(physical) == physical;
}
}

ADILAudioProcessor::ADILAudioProcessor()
    : CheckedStateProcessor(BusesProperties().withInput("Input", juce::AudioChannelSet::stereo(), true)
                     .withOutput("Output", juce::AudioChannelSet::stereo(), true)
                     .withInput("External Trigger", juce::AudioChannelSet::stereo(), false)),
      parameters(*this, nullptr, "ADI-L-Parameters", adil::parameterLayout(*this))
{
    for (int index = 0; index < adil::parameterCount; ++index)
    {
        raw[static_cast<size_t>(index)] = parameters.getRawParameterValue(adil::parameterIds[static_cast<size_t>(index)]);
        ranged[static_cast<size_t>(index)] = parameters.getParameter(adil::parameterIds[static_cast<size_t>(index)]);
    }
    const std::array<std::pair<adil::ParameterIndex, float>, 7> startupValues{{
        {adil::lookahead, 0.18f}, {adil::attack, 275.0f}, {adil::release, 400.0f},
        {adil::transientLink, 75.0f}, {adil::truePeak, 0.0f}, {adil::outputLock, 1.0f}, {adil::noiseShape, 2.0f}}};
    for (const auto& [index, physical] : startupValues)
        ranged[index]->setValueNotifyingHost(ranged[index]->convertTo0to1(physical));
    initial = comparisonA = comparisonB = capture();
    startTimerHz(100);
}

ADILAudioProcessor::~ADILAudioProcessor()
{
    stopTimer();
    history.shutdown();
}

void ADILAudioProcessor::prepareToPlay(double sampleRate, int maximumBlock)
{
    prepared = false;
    activeEngine.store(&engine, std::memory_order_release);
    playbackCeiling.store(adil::playbackOversamplingCeiling(sampleRate, getMainBusNumOutputChannels()),
                          std::memory_order_relaxed);
    engine.setOfflineKernelClock(isNonRealtime());
    engine.prepare(sampleRate, maximumBlock, getChannelLayoutOfBus(false, 0), settings());
    preparedRate = sampleRate;
    preparedBlock = maximumBlock;
    exportFailed = false;
    setLatencySamples(engine.latencySamples());
    prepared = true;
    wasPlaying = false;
    updateProcessingMode();
}

void ADILAudioProcessor::releaseResources()
{
    prepared = false;
    engine.releaseResources();
    exportEngine.releaseResources();
}

void ADILAudioProcessor::reset()
{
    engine.reset();
    exportEngine.reset();
}

void ADILAudioProcessor::setNonRealtime(bool offline) noexcept
{
    juce::AudioProcessor::setNonRealtime(offline);
    engine.setOfflineKernelClock(offline);
    exportEngine.setOfflineKernelClock(offline);
    updateProcessingMode();
}

void ADILAudioProcessor::updateProcessingMode() noexcept
{
    if (!prepared) return;
    const bool useExport = isNonRealtime() && value(adil::exportOversampling) >= 0.5f;
    auto* current = activeEngine.load(std::memory_order_acquire);
    if (useExport && current != &exportEngine && !exportFailed)
    {
        // This construction is allowed only in offline mode. Keep the playback
        // engine available so returning to realtime never constructs a graph.
        try
        {
            auto controls = settings();
            controls.oversampling = 32;
            exportEngine.setOfflineKernelClock(true);
            exportEngine.prepare(preparedRate, preparedBlock, getChannelLayoutOfBus(false, 0), controls);
            setLatencySamples(exportEngine.latencySamples());
            activeEngine.store(&exportEngine, std::memory_order_release);
            engine.setBackgroundActive(false);
        }
        catch (...) { exportFailed = true; }
    }
    else if (!useExport)
    {
        exportFailed = false;
        if (current == &exportEngine)
        {
            engine.reset();
            engine.setBackgroundActive(true);
            exportEngine.setBackgroundActive(false);
            setLatencySamples(engine.latencySamples());
            activeEngine.store(&engine, std::memory_order_release);
        }
    }
}

bool ADILAudioProcessor::isBusesLayoutSupported(const BusesLayout& layouts) const
{
    const auto main = layouts.getMainOutputChannelSet();
    if (main.isDisabled() || main.size() > adil::MeterSnapshot::maximumChannels
        || main != layouts.getMainInputChannelSet() || !adil::classifyChannelGroups(main, false, false)) return false;
    return layouts.inputBuses.size() < 2 || layouts.inputBuses[1].isDisabled() || layouts.inputBuses[1] == main;
}

void ADILAudioProcessor::processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    process(buffer, midi, false);
}

void ADILAudioProcessor::processBlockBypassed(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    process(buffer, midi, true);
}

void ADILAudioProcessor::process(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi, bool forceBypass)
{
    updateProcessingMode();
    auto& processingEngine = *activeEngine.load(std::memory_order_acquire);
    const auto blockContext = processingEngine.beginBlock();
    juce::ScopedNoDenormals noDenormals;
    if (auto* messages = juce::MessageManager::getInstanceWithoutCreating(); messages != nullptr && messages->isThisTheMessageThread())
        timerCallback();
    if (!prepared || exportFailed)
    {
        buffer.clear();
        midi.clear();
        return;
    }
    if (auto* hostPlayHead = getPlayHead())
        if (const auto position = hostPlayHead->getPosition())
        {
            const auto playing = position->getIsPlaying();
            if (playing && !wasPlaying && value(adil::meterAutoReset) >= 0.5f) processingEngine.resetMeters();
            wasPlaying = playing;
        }
    processingEngine.setMeteringOptions(value(adil::truePeakMeter) >= 0.5f, value(adil::meterPause) >= 0.5f);
    setDspRecording(value(adil::loudnessRecording) >= 0.5f);
    auto main = getBusBuffer(buffer, false, 0);
    auto detector = getBusBuffer(buffer, true, 1);
    int offset = 0;
    if (value(adil::midiEnabled) >= 0.5f)
        for (const auto metadata : midi)
        {
            if (metadata.numBytes != 3 || (metadata.data[0] & 0xf0) != 0xb0
                || metadata.data[1] > 127 || metadata.data[2] > 127) continue;
            const auto eventSample = juce::jlimit(offset, buffer.getNumSamples(), metadata.samplePosition);
            render(main, detector, offset, eventSample - offset, forceBypass, blockContext);
            offset = eventSample;
            const auto change = midiLearn.controller(metadata.data[1], metadata.data[2], adil::parameterCount);
            if (change.parameterIndex >= 0)
                ranged[static_cast<size_t>(change.parameterIndex)]->setValueNotifyingHost(change.normalised);
        }
    render(main, detector, offset, buffer.getNumSamples() - offset, forceBypass, blockContext);
    midi.clear();
}

void ADILAudioProcessor::render(juce::AudioBuffer<float>& main, juce::AudioBuffer<float>& detector,
                              int offset, int count, bool forceBypass, adil::DspEngine::BlockContext blockContext)
{
    if (count <= 0) return;
    for (int channel = 0; channel < main.getNumChannels(); ++channel)
    {
        mainPointers[static_cast<size_t>(channel)] = main.getWritePointer(channel, offset);
        detectorPointers[static_cast<size_t>(channel)] = channel < detector.getNumChannels()
            ? detector.getReadPointer(channel, offset) : nullptr;
    }
    auto controls = settings();
    if (activeEngine.load(std::memory_order_acquire) == &exportEngine) controls.oversampling = 32;
    controls.bypass = controls.bypass || forceBypass;
    activeEngine.load(std::memory_order_acquire)->process(mainPointers.data(), detector.getNumChannels() == main.getNumChannels() ? detectorPointers.data() : nullptr,
                   count, controls, blockContext);
}

void ADILAudioProcessor::timerCallback()
{
    if (!prepared) return;
    auto& processingEngine = *activeEngine.load(std::memory_order_acquire);
    const auto change = processingEngine.pendingLatencyChange();
    if (change.token == 0) return;
    if (change.samples != getLatencySamples()) setLatencySamples(change.samples);
    processingEngine.acknowledgeLatencyChange(change.token);
}

juce::AudioProcessorEditor* ADILAudioProcessor::createEditor() { return new ADILAudioProcessorEditor(*this); }
juce::AudioProcessorParameter* ADILAudioProcessor::getBypassParameter() const { return ranged[adil::bypass]; }
float ADILAudioProcessor::value(adil::ParameterIndex index) const noexcept { return raw[static_cast<size_t>(index)]->load(std::memory_order_relaxed); }
void ADILAudioProcessor::setPlaybackBudgetEnabled(bool enabled)
{
    if (enabled == isPlaybackBudgetEnabled()) return;
    history.flushPendingGesture();
    auto gesture = history.begin("Change playback oversampling budget", {});
    gesture->setStateChange([this, enabled](bool undo)
    {
        playbackBudget.store(undo ? !enabled : enabled, std::memory_order_relaxed);
        updateHostDisplay(ChangeDetails{}.withNonParameterStateChanged(true));
    });
}
juce::RangedAudioParameter& ADILAudioProcessor::parameter(adil::ParameterIndex index) const { return *ranged[static_cast<size_t>(index)]; }

adil::EngineSettings ADILAudioProcessor::settings() const noexcept
{
    adil::EngineSettings result;
    result.styleIndex = static_cast<int>(value(adil::style));
    result.inputGainDb = value(adil::gain);
    result.outputGainDb = value(adil::output);
    result.lookaheadMs = value(adil::lookahead);
    result.attackMs = value(adil::attack);
    result.releaseMs = value(adil::release);
    result.transientLink = value(adil::transientLink) / 200.0f;
    result.releaseLink = value(adil::releaseLink) / 200.0f;
    result.oversampling = 1 << static_cast<int>(value(adil::oversampling));
    if (isPlaybackBudgetEnabled())
        result.oversampling = std::min(result.oversampling, playbackCeiling.load(std::memory_order_relaxed));
    result.truePeak = value(adil::truePeak) >= 0.5f;
    result.dcRemoval = value(adil::dcRemoval) >= 0.5f;
    result.externalSidechain = value(adil::sidechain) >= 0.5f;
    result.unity = value(adil::unity) >= 0.5f;
    result.audition = value(adil::audition) >= 0.5f;
    result.bypass = value(adil::bypass) >= 0.5f;
    constexpr std::array<int, 6> bitDepths {0, 16, 18, 20, 22, 24};
    result.ditherBits = bitDepths[static_cast<size_t>(static_cast<int>(value(adil::dither)))];
    result.noiseShape = static_cast<int>(value(adil::noiseShape));
    result.centerLink = value(adil::centerLink) >= 0.5f;
    result.lfeLink = value(adil::lfeLink) >= 0.5f;
    return result;
}

ADILAudioProcessor::Snapshot ADILAudioProcessor::capture() const noexcept
{
    Snapshot result;
    for (size_t index = 0; index < result.size(); ++index) result[index] = raw[index]->load(std::memory_order_relaxed);
    return result;
}

bool ADILAudioProcessor::validateSnapshot(const Snapshot& snapshot) const noexcept
{
    for (size_t index = 0; index < snapshot.size(); ++index)
    {
        const auto& range = ranged[index]->getNormalisableRange();
        const auto physical = snapshot[index];
        if (!std::isfinite(physical) || physical < range.start || physical > range.end) return false;
        if (ranged[index]->isDiscrete() && physical != std::floor(physical)) return false;
    }
    return true;
}

bool ADILAudioProcessor::applySnapshot(const Snapshot& snapshot, const juce::String& description, bool respectOutputLock)
{
    if (!validateSnapshot(snapshot)) return false;
    history.flushPendingGesture();
    std::vector<juce::RangedAudioParameter*> changed(ranged.begin(), ranged.end());
    auto gesture = history.begin(description, changed);
    applySnapshotValues(*gesture, snapshot, respectOutputLock);
    return true;
}

void ADILAudioProcessor::applySnapshotValues(ParameterHistory::Gesture& gesture, const Snapshot& snapshot,
                                            bool respectOutputLock)
{
    const auto locked = respectOutputLock && value(adil::outputLock) >= 0.5f;
    for (size_t index = 0; index < snapshot.size(); ++index)
    {
        if (respectOutputLock && index == adil::outputLock) continue;
        if (locked && (index == adil::gain || index == adil::output || index == adil::dither
            || index == adil::noiseShape || index == adil::truePeak || index == adil::dcRemoval || index == adil::unity)) continue;
        gesture.setValue(*ranged[index], snapshot[index]);
    }
}

void ADILAudioProcessor::resetToInit()
{
    if (applySnapshot(initial, "Initialize"))
    {
        const juce::ScopedLock lock(workflowMutex);
        currentPreset = "Init";
    }
}

void ADILAudioProcessor::selectComparison(bool useSecond)
{
    history.flushPendingGesture();
    std::vector<juce::RangedAudioParameter*> changed(ranged.begin(), ranged.end());
    auto gesture = history.begin(useSecond ? "Compare B" : "Compare A", changed);
    Snapshot beforeA, beforeB, afterA, afterB, destination;
    bool beforeSecond;
    {
        const juce::ScopedLock lock(workflowMutex);
        beforeSecond = comparisonSecond.load();
        if (beforeSecond == useSecond) return;
        beforeA = afterA = comparisonA;
        beforeB = afterB = comparisonB;
        (beforeSecond ? afterB : afterA) = capture();
        destination = useSecond ? afterB : afterA;
    }
    applySnapshotValues(*gesture, destination, true);
    gesture->setStateChange([this, beforeA, beforeB, beforeSecond, afterA, afterB, useSecond](bool undo)
    {
        const juce::ScopedLock lock(workflowMutex);
        comparisonA = undo ? beforeA : afterA;
        comparisonB = undo ? beforeB : afterB;
        comparisonSecond.store(undo ? beforeSecond : useSecond);
    });
}

void ADILAudioProcessor::copyComparison()
{
    history.flushPendingGesture();
    const juce::ScopedLock lock(workflowMutex);
    (comparisonSecond.load() ? comparisonA : comparisonB) = capture();
}

bool ADILAudioProcessor::armMidiLearn(adil::ParameterIndex index)
{
    return midiLearn.arm(static_cast<int>(index), adil::parameterCount);
}

juce::var ADILAudioProcessor::snapshotDocument(const Snapshot& snapshot) const
{
    auto* object = new juce::DynamicObject;
    for (size_t index = 0; index < snapshot.size(); ++index) object->setProperty(adil::parameterIds[index], snapshot[index]);
    return object;
}

bool ADILAudioProcessor::parseSnapshot(const juce::var& document, Snapshot& snapshot) const
{
    const auto* object = document.getDynamicObject();
    if (object == nullptr) return false;
    // The original layouts ended at loudnessTarget, then exportOversampling.
    // Accept only complete known layouts; missing arbitrary fields remain invalid.
    constexpr int firstLayoutCount = adil::exportOversampling;
    constexpr int previousLayoutCount = adil::displayMode;
    const int fields = object->getProperties().size();
    const bool legacy = fields == firstLayoutCount || fields == previousLayoutCount;
    if (!legacy && fields != adil::parameterCount) return false;
    const int storedCount = legacy ? fields : adil::parameterCount;
    for (size_t index = 0; index < snapshot.size(); ++index)
    {
        if (static_cast<int>(index) >= storedCount)
        {
            const auto& parameter = *ranged[index];
            snapshot[index] = parameter.convertFrom0to1(parameter.getDefaultValue());
            continue;
        }
        const auto& value = object->getProperty(adil::parameterIds[index]);
        if (!number(value)) return false;
        snapshot[index] = static_cast<float>(static_cast<double>(value));
    }
    if (!validateSnapshot(snapshot)) return false;
    if (legacy)
    {
        // Keep the closest supported display presentation when loading old sessions.
        constexpr std::array<float, 4> scales {2.0f, 1.0f, 0.0f, 2.0f};
        constexpr std::array<float, 3> modes {1.0f, 0.0f, 2.0f};
        snapshot[adil::visualizationScale] = snapshot[adil::meterView] == 2.0f ? 6.0f
            : scales[static_cast<size_t>(snapshot[adil::meterScale])];
        snapshot[adil::displayMode] = modes[static_cast<size_t>(snapshot[adil::displaySpeed])];
    }
    return validateSnapshot(snapshot);
}

bool ADILAudioProcessor::parseDocument(const void* data, int bytes, juce::var& document)
{
    if (data == nullptr || bytes <= 0 || bytes > maximumDocumentBytes) return false;
    const auto* text = static_cast<const char*>(data);
    int depth = 0;
    bool quoted = false, escaped = false;
    for (int index = 0; index < bytes; ++index)
    {
        const auto character = text[index];
        if (character == 0) return false;
        if (quoted)
        {
            if (escaped) escaped = false;
            else if (character == '\\') escaped = true;
            else if (character == '"') quoted = false;
        }
        else if (character == '"') quoted = true;
        else if (character == '{' || character == '[') { if (++depth > 16) return false; }
        else if (character == '}' || character == ']') { if (--depth < 0) return false; }
    }
    if (depth != 0 || quoted || !juce::CharPointer_UTF8::isValidString(text, bytes)) return false;
    return juce::JSON::parse(juce::String::fromUTF8(text, bytes), document).wasOk() && document.isObject();
}

void ADILAudioProcessor::getStateInformation(juce::MemoryBlock& destination)
{
    const juce::ScopedLock lock(workflowMutex);
    auto* object = new juce::DynamicObject;
    object->setProperty("format", "ADI-L-State");
    if (isPlaybackBudgetEnabled()) object->setProperty("playbackOversamplingBudget", true);
    object->setProperty("version", 1);
    object->setProperty("parameters", snapshotDocument(capture()));
    object->setProperty("comparisonA", snapshotDocument(comparisonA));
    object->setProperty("comparisonB", snapshotDocument(comparisonB));
    object->setProperty("secondComparison", comparisonSecond.load());
    object->setProperty("width", editorSize.x);
    object->setProperty("height", editorSize.y);
    object->setProperty("preset", currentPreset);
    juce::Array<juce::var> mappings;
    for (const auto entry : midiLearn.snapshot()) mappings.add(entry);
    object->setProperty("midiMappings", mappings);
    const auto text = juce::JSON::toString(juce::var(object), true);
    destination.replaceAll(text.toRawUTF8(), text.getNumBytesAsUTF8());
}

bool ADILAudioProcessor::restoreState(const void* data, int bytes)
{
    juce::var document;
    Snapshot restored{}, restoredA{}, restoredB{};
    if (!parseDocument(data, bytes, document) || document["format"].toString() != "ADI-L-State"
        || !integer(document["version"], 1, 1) || !parseSnapshot(document["parameters"], restored)
        || !parseSnapshot(document["comparisonA"], restoredA) || !parseSnapshot(document["comparisonB"], restoredB)
        || !document["secondComparison"].isBool() || !integer(document["width"], 850, 1800)
        || !integer(document["height"], 540, 1100) || !document["preset"].isString()
        || document["preset"].toString().length() > 128) return false;
    const auto* mappings = document["midiMappings"].getArray();
    if (document.hasProperty("playbackOversamplingBudget") && !document["playbackOversamplingBudget"].isBool()) return false;
    if (mappings == nullptr || mappings->size() != adil::MidiLearn::controllerCount) return false;
    adil::MidiLearn::Mapping restoredMappings;
    for (size_t index = 0; index < restoredMappings.size(); ++index)
    {
        if (!integer(mappings->getReference(static_cast<int>(index)), -1, adil::parameterCount - 1)) return false;
        restoredMappings[index] = static_cast<int>(mappings->getReference(static_cast<int>(index)));
    }
    history.clearForRestore([&]
    {
        auto state = parameters.copyState();
        for (size_t index = 0; index < restored.size(); ++index)
            state.getChildWithProperty("id", adil::parameterIds[index]).setProperty("value", restored[index], nullptr);
        parameters.replaceState(state);
        playbackBudget.store(static_cast<bool>(document["playbackOversamplingBudget"]), std::memory_order_relaxed);
        const juce::ScopedLock lock(workflowMutex);
        comparisonA = restoredA;
        comparisonB = restoredB;
        comparisonSecond.store(static_cast<bool>(document["secondComparison"]));
        midiLearn.restore(restoredMappings);
        editorSize = {static_cast<int>(document["width"]), static_cast<int>(document["height"])};
        currentPreset = document["preset"].toString();
    });
    return true;
}

juce::File ADILAudioProcessor::presetDirectory()
{
    return juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory).getChildFile("ADI/ADI-L/Presets");
}

juce::String ADILAudioProcessor::presetName() const
{
    const juce::ScopedLock lock(workflowMutex);
    return currentPreset;
}

juce::Point<int> ADILAudioProcessor::getEditorSize() const
{
    const juce::ScopedLock lock(workflowMutex);
    return editorSize;
}

void ADILAudioProcessor::setEditorSize(juce::Point<int> size)
{
    const juce::ScopedLock lock(workflowMutex);
    editorSize = size;
}

juce::Result ADILAudioProcessor::savePreset(const juce::File& file, const juce::String& name)
{
    const auto safeName = name.trim().substring(0, 128);
    if (safeName.isEmpty()) return juce::Result::fail("Enter a preset name.");
    auto* object = new juce::DynamicObject;
    object->setProperty("format", "ADI-L-Preset");
    object->setProperty("version", 1);
    object->setProperty("name", safeName);
    object->setProperty("parameters", snapshotDocument(capture()));
    const auto parentResult = file.getParentDirectory().createDirectory();
    if (parentResult.failed()) return parentResult;
    if (!file.replaceWithText(juce::JSON::toString(juce::var(object), false))) return juce::Result::fail("Could not write the ADI-L preset.");
    const juce::ScopedLock lock(workflowMutex);
    currentPreset = safeName;
    return juce::Result::ok();
}

juce::Result ADILAudioProcessor::loadPreset(const juce::File& file)
{
    if (!file.existsAsFile() || file.getSize() > maximumDocumentBytes) return juce::Result::fail("Invalid ADI-L preset file.");
    juce::MemoryBlock content;
    juce::var document;
    Snapshot restored{};
    if (!file.loadFileAsData(content) || !parseDocument(content.getData(), static_cast<int>(content.getSize()), document)
        || document["format"].toString() != "ADI-L-Preset" || !integer(document["version"], 1, 1)
        || !document["name"].isString() || document["name"].toString().isEmpty()
        || document["name"].toString().length() > 128 || !parseSnapshot(document["parameters"], restored))
        return juce::Result::fail("This file is not a supported ADI-L preset.");
    if (!applySnapshot(restored, "Load preset")) return juce::Result::fail("The preset could not be applied.");
    const juce::ScopedLock lock(workflowMutex);
    currentPreset = document["name"].toString();
    return juce::Result::ok();
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new ADILAudioProcessor; }
