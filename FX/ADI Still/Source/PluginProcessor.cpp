#include "PluginProcessor.h"
#include "PluginEditor.h"

StillAudioProcessor::StillAudioProcessor()
    : CheckedStateProcessor(BusesProperties().withInput("Input", juce::AudioChannelSet::stereo(), true)
                                      .withOutput("Output", juce::AudioChannelSet::stereo(), true)
                                      .withInput("Sidechain", juce::AudioChannelSet::stereo(), false)),
      parameters(*this, nullptr, "StillState", createParameterLayout())
{
    const auto cacheParameter = [this](size_t index, const juce::String& identifier)
    {
        rawParameters[index] = parameters.getRawParameterValue(identifier);
        floatParameters[index] = dynamic_cast<juce::AudioParameterFloat*>(parameters.getParameter(identifier));
    };
    const std::array<const char*, 24> identifiers { "depth", "sharpness", "selectivity", "attack", "release", "low", "high", "mix", "trim", "bypass", "delta",
        "mode", "stereoMode", "stereoLink", "balance", "sidechain", "inputTrim", "lowEnabled", "highEnabled", "lowSlope", "highSlope", "lowQ", "highQ", "resolution" };
    for (size_t index = 0; index < identifiers.size(); ++index)
        cacheParameter(index, identifiers[index]);
    const std::array<const char*, 6> suffixes { "Enabled", "Freq", "Sens", "Q", "Type", "Balance" };
    for (size_t band = 0; band < 4; ++band)
        for (size_t field = 0; field < suffixes.size(); ++field)
            cacheParameter(24 + band * 6 + field, "band" + juce::String(static_cast<int>(band + 1)) + suffixes[field]);
    cacheParameter(48, "oversampling");
    parameters.state.setProperty("schemaVersion", 3, nullptr);
    comparison.initialize(*this);
    setLatencySamples(still::ResonanceEngine::fftSize);
}

juce::AudioProcessorValueTreeState::ParameterLayout StillAudioProcessor::createParameterLayout()
{
    juce::AudioProcessorValueTreeState::ParameterLayout layout;
    const auto addFloat = [&layout](juce::String identifier, juce::String name, float minimum, float maximum,
                                    float defaultValue, float displayInterval, float skew, const char* unit)
    {
        const auto decimalPlaces = displayInterval >= 0.1f ? 1 : 2;
        layout.add(std::make_unique<juce::AudioParameterFloat>(juce::ParameterID { identifier, 1 }, name,
            juce::NormalisableRange<float>(minimum, maximum, 0.0f, skew), defaultValue,
            juce::AudioParameterFloatAttributes().withLabel(unit).withStringFromValueFunction(
                [decimalPlaces](float value, int maximumLength)
                {
                    const auto text = juce::String(value, decimalPlaces);
                    return maximumLength > 0 ? text.substring(0, maximumLength) : text;
                })));
    };
    const auto addLog = [&layout](juce::String identifier, juce::String name, float minimum, float maximum, float defaultValue, const char* unit, int decimalPlaces)
    {
        juce::NormalisableRange<float> range(minimum, maximum,
            [](float lower, float upper, float position)
            {
                const auto lowerLog = std::log(lower);
                const auto logRange = std::log(upper) - lowerLog;
                return std::pow(2.71828174591064453125f, position * logRange + lowerLog);
            },
            [](float lower, float upper, float value)
            {
                const auto lowerLog = std::log(lower);
                const auto inverseLogRange = 1.0f / (std::log(upper) - lowerLog);
                return (std::log(value) - lowerLog) * inverseLogRange;
            });
        layout.add(std::make_unique<juce::AudioParameterFloat>(juce::ParameterID { identifier, 1 }, name, range, defaultValue,
            juce::AudioParameterFloatAttributes().withLabel(unit).withStringFromValueFunction(
                [decimalPlaces](float value, int) { return juce::String(value, decimalPlaces); })));
    };
    const auto addBool = [&layout](juce::String identifier, juce::String name, bool initial)
    {
        layout.add(std::make_unique<juce::AudioParameterBool>(juce::ParameterID { identifier, 1 }, name, initial));
    };
    const auto addChoice = [&layout](juce::String identifier, juce::String name, juce::StringArray choices, int initial)
    {
        layout.add(std::make_unique<juce::AudioParameterChoice>(juce::ParameterID { identifier, 1 }, name, choices, initial));
    };
    addFloat("depth", "Amount", -18.0f, 18.0f, 3.0f, 0.01f, 1.0f, "");
    addFloat("sharpness", "Focus", 0.0f, 10.0f, 4.6f, 0.01f, 1.0f, "");
    addFloat("selectivity", "Bias", 0.0f, 10.0f, 3.6f, 0.01f, 1.0f, "");
    addFloat("attack", "Attack", 0.0f, 10.0f, 1.0f, 0.01f, 1.0f, "");
    addFloat("release", "Release", 0.0f, 10.0f, 0.0f, 0.01f, 1.0f, "");
    addLog("low", "Low Cut Frequency", 20.0f, 20000.0f, 450.0f, "Hz", 1);
    addLog("high", "High Cut Frequency", 20.0f, 20000.0f, 16000.0f, "Hz", 1);
    addFloat("mix", "Mix", 0.0f, 100.0f, 100.0f, 0.1f, 1.0f, "%");
    addFloat("trim", "Output Trim", 0.0f, 18.0f, 0.0f, 0.1f, 1.0f, "dB");
    layout.add(std::make_unique<juce::AudioParameterBool>(juce::ParameterID { "bypass", 1 }, "Bypass", false));
    layout.add(std::make_unique<juce::AudioParameterBool>(juce::ParameterID { "delta", 1 }, "Solo Removed", false));
    addChoice("mode", "Mode", { "Smooth", "Surgical" }, 0);
    addChoice("stereoMode", "Stereo Mode", { "L/R", "M/S" }, 0);
    addFloat("stereoLink", "Stereo Link", 0.0f, 100.0f, 100.0f, 0.1f, 1.0f, "%");
    addFloat("balance", "Stereo Balance", -100.0f, 100.0f, 0.0f, 0.1f, 1.0f, "%");
    addBool("sidechain", "External Sidechain", false);
    addFloat("inputTrim", "Input Trim", -24.0f, 24.0f, 0.0f, 0.1f, 1.0f, "dB");
    addBool("lowEnabled", "Low Cut Enabled", true);
    addBool("highEnabled", "High Cut Enabled", true);
    addChoice("lowSlope", "Low Cut Slope", { "6 dB/oct", "12 dB/oct", "24 dB/oct", "48 dB/oct" }, 1);
    addChoice("highSlope", "High Cut Slope", { "6 dB/oct", "12 dB/oct", "24 dB/oct", "48 dB/oct" }, 1);
    addLog("lowQ", "Low Cut Q", 0.707f, 10.0f, 0.707f, "", 3);
    addLog("highQ", "High Cut Q", 0.707f, 10.0f, 0.707f, "", 3);
    addChoice("resolution", "Time Resolution", { "Eco", "Normal", "High", "Ultra" }, 1);
    for (int band = 0; band < 4; ++band)
    {
        const auto prefix = "band" + juce::String(band + 1);
        const auto name = "Band " + juce::String(band + 1) + " ";
        const auto defaults = still::Parameters().bands[static_cast<size_t>(band)];
        addBool(prefix + "Enabled", name + "Enabled", true);
        addLog(prefix + "Freq", name + "Frequency", 20.0f, 20000.0f, defaults.frequency, "Hz", 1);
        addFloat(prefix + "Sens", name + "Sensitivity", -12.0f, 12.0f, defaults.sensitivityDb, 0.01f, 1.0f, "dB");
        addLog(prefix + "Q", name + "Q", 0.1f, 10.0f, 1.0f, "", 3);
        addChoice(prefix + "Type", name + "Type", { "Bell", "Low shelf", "High shelf", "Band shelf", "Band reject", "Tilt" }, 0);
        addFloat(prefix + "Balance", name + "Balance", -100.0f, 100.0f, 0.0f, 0.1f, 1.0f, "%");
    }
    addChoice("oversampling", "Spectral Oversampling", { "1x", "2x", "4x" }, 0);
    return layout;
}

void StillAudioProcessor::prepareToPlay(double sampleRate, int)
{
    engine.prepare(sampleRate, readParameters());
    setLatencySamples(engine.getLatencySamples());
}

void StillAudioProcessor::releaseResources() { engine.reset(); }

bool StillAudioProcessor::isBusesLayoutSupported(const BusesLayout& layouts) const
{
    const auto output = layouts.getMainOutputChannelSet();
    const auto sidechain = layouts.getChannelSet(true, 1);
    return (output == juce::AudioChannelSet::mono() || output == juce::AudioChannelSet::stereo())
        && output == layouts.getMainInputChannelSet()
        && (sidechain.isDisabled() || sidechain == juce::AudioChannelSet::mono() || sidechain == juce::AudioChannelSet::stereo());
}

still::Parameters StillAudioProcessor::readParameters() const noexcept
{
    const auto value = [this](size_t index)
    {
        return floatParameters[index] != nullptr ? floatParameters[index]->get()
                                                : rawParameters[index]->load(std::memory_order_relaxed);
    };
    still::Parameters result;
    result.depth = value(0);
    result.sharpness = value(1);
    result.selectivity = value(2);
    result.attack = value(3);
    result.release = value(4);
    result.lowHz = value(5);
    result.highHz = value(6);
    result.mix = value(7);
    result.trimDb = value(8);
    result.bypass = value(9) >= 0.5f;
    result.delta = value(10) >= 0.5f;
    result.hard = value(11) >= 0.5f;
    result.stereoMode = static_cast<int>(value(12));
    result.stereoLink = value(13);
    result.balance = value(14);
    result.sidechain = value(15) >= 0.5f;
    result.inputTrimDb = value(16);
    result.lowEnabled = value(17) >= 0.5f;
    result.highEnabled = value(18) >= 0.5f;
    result.lowSlope = static_cast<int>(value(19));
    result.highSlope = static_cast<int>(value(20));
    result.lowQ = value(21);
    result.highQ = value(22);
    result.resolution = static_cast<int>(value(23));
    result.oversampling = static_cast<int>(value(48));
    for (size_t band = 0; band < result.bands.size(); ++band)
    {
        auto& settings = result.bands[band];
        const auto offset = 24 + band * 6;
        settings.enabled = value(offset) >= 0.5f;
        settings.frequency = value(offset + 1);
        settings.sensitivityDb = value(offset + 2);
        settings.quality = value(offset + 3);
        settings.type = static_cast<int>(value(offset + 4));
        settings.balance = value(offset + 5);
    }
    return result;
}

void StillAudioProcessor::process(juce::AudioBuffer<float>& buffer, bool forceBypass)
{
    juce::ScopedNoDenormals noDenormals;
    auto values = readParameters();
    values.bypass = values.bypass || forceBypass;
    auto output = getBusBuffer(buffer, false, 0);
    auto sidechain = getBusBuffer(buffer, true, 1);
    engine.process(output.getArrayOfWritePointers(), output.getNumChannels(), buffer.getNumSamples(), values,
                   sidechain.getArrayOfReadPointers(), sidechain.getNumChannels(),
                   displayVisible.load(std::memory_order_relaxed));
    outputPeakHold.update(engine.getPeak());
    reductionHold.update(engine.getMaximumReduction());
}

void StillAudioProcessor::processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) { process(buffer, false); }
void StillAudioProcessor::processBlockBypassed(juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) { process(buffer, true); }
juce::AudioProcessorEditor* StillAudioProcessor::createEditor() { return new StillAudioProcessorEditor(*this); }
bool StillAudioProcessor::hasEditor() const { return true; }
const juce::String StillAudioProcessor::getName() const { return "ADI Still"; }
bool StillAudioProcessor::acceptsMidi() const { return false; }
bool StillAudioProcessor::producesMidi() const { return false; }
bool StillAudioProcessor::isMidiEffect() const { return false; }
double StillAudioProcessor::getTailLengthSeconds() const
{
    return static_cast<double>(engine.getTailSamples()) / juce::jmax(8000.0, getSampleRate());
}
int StillAudioProcessor::getNumPrograms() { return 1; }
int StillAudioProcessor::getCurrentProgram() { return 0; }
void StillAudioProcessor::setCurrentProgram(int) {}
const juce::String StillAudioProcessor::getProgramName(int) { return "Default"; }
void StillAudioProcessor::changeProgramName(int, const juce::String&) {}
juce::AudioProcessorParameter* StillAudioProcessor::getBypassParameter() const { return parameters.getParameter("bypass"); }

void StillAudioProcessor::selectComparisonSlot(int slot)
{
    const auto before = comparison;
    auto after = comparison;
    std::vector<float> values;
    if (!after.switchSlot(slot, *this, values))
        return;
    comparison = after;
    std::vector<juce::RangedAudioParameter*> targets;
    const auto& params = getParameters();
    targets.reserve(static_cast<size_t>(params.size()));
    for (auto* parameter : params)
        if (auto* ranged = dynamic_cast<juce::RangedAudioParameter*>(parameter))
            targets.push_back(ranged);
    auto gesture = history.begin(slot == 1 ? "Compare B" : "Compare A", targets);
    const auto count = std::min(static_cast<size_t>(params.size()), values.size());
    for (size_t index = 0; index < count; ++index)
        if (auto* ranged = dynamic_cast<juce::RangedAudioParameter*>(params[static_cast<int>(index)]))
            gesture->setValue(*ranged, ranged->convertFrom0to1(values[index]));
    gesture->setStateChange([this, before, after](bool undo)
    {
        comparison = undo ? before : after;
    });
}

void StillAudioProcessor::getStateInformation(juce::MemoryBlock& destination)
{
    auto tree = parameters.copyState();
    comparison.writeToTree(tree, *this);
    if (const auto xml = tree.createXml())
        copyXmlToBinary(*xml, destination);
}

bool StillAudioProcessor::restoreState(const void* data, int sizeInBytes)
{
    const auto xml = getXmlFromBinary(data, sizeInBytes);
    if (!xml || !xml->hasTagName(parameters.state.getType()))
        return false;
    auto state = juce::ValueTree::fromXml(*xml);
    adi::ParameterComparisonSlots::Restored restoredComparison;
    if (!adi::ParameterComparisonSlots::readFromTree(state, *this, restoredComparison))
        return false;
    auto hasOversampling = false;
    for (const auto& child : state)
        hasOversampling = hasOversampling || child.getProperty("id").toString() == "oversampling";
    if (!hasOversampling)
    {
        juce::ValueTree oversampling("PARAM");
        oversampling.setProperty("id", "oversampling", nullptr);
        oversampling.setProperty("value", 0.0f, nullptr);
        state.appendChild(oversampling, nullptr);
    }
    state.setProperty("schemaVersion", 3, nullptr);
    history.clearForRestore([this, &state, &restoredComparison]
    {
        parameters.replaceState(state);
        comparison.applyRestored(restoredComparison, *this);
    });
    return true;
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new StillAudioProcessor(); }
