#include "Processor.h"
#include "../../../Shared/ComparisonSlots.h"
#include "../../../Shared/DecimalFloat.h"
#include "Editor.h"
#include <algorithm>
#include <charconv>
#include <cmath>

namespace adig
{
Processor::Processor()
    : MidiMappedProcessor(BusesProperties()
                                .withInput("Input", juce::AudioChannelSet::stereo(), true)
                                .withOutput("Output", juce::AudioChannelSet::stereo(), true)
                                .withInput("External Key", juce::AudioChannelSet::stereo(), false)),
      state(*this, &undo, "ADIG", parameterLayout())
{
    for (std::size_t i = 0; i < raw.size(); ++i)
        raw[i] = state.getRawParameterValue(ids[i]);
    (void)revertMidiMappings();
}
Controls Processor::controls() const noexcept
{
    Controls v;
    for (std::size_t i = 0; i < v.size(); ++i)
        v[i] = raw[i]->load(std::memory_order_relaxed);
    return v;
}
UserSettings Processor::settings(const Controls& v) noexcept
{
    // Values are handed over as the controls hold them; nothing is combined here.
    UserSettings s;
    s.thresholdDb = v[threshold];
    s.upwardThresholdDb = v[upwardThreshold];
    s.ratio = v[ratio];
    s.upwardRatio = v[upwardRatio];
    s.rangeDb = v[range];
    s.style = static_cast<Style>(std::clamp(static_cast<int>(v[style]), 0, styleCount - 1));
    s.attackMs = v[attack];
    s.releaseMs = v[release];
    s.holdMs = v[hold];
    s.kneeDb = v[knee];
    s.lookaheadMs = v[ahead];
    s.lookaheadOn = v[aheadOn] > .5f;
    s.keyLevelLeftDb = v[keyLevelL];
    s.keyMixLeft = v[keyMixL];
    s.keyLevelRightDb = v[keyLevelR];
    s.keyMixRight = v[keyMixR];
    s.externalKey = v[external] > .5f;
    s.keyLowPassHz = v[lowPass];
    s.keyHighPassHz = v[highPass];
    s.listenToKey = v[listen] > .5f;
    s.wetAmplitude = v[wet];
    s.wetPan = v[wetPan];
    s.dryAmplitude = v[dry];
    s.dryPan = v[dryPan];
    s.midiTrigger = v[midi] > .5f;
    s.oversampling = std::clamp(static_cast<int>(v[quality]), 0, 2);
    s.expertMode = v[expert] > .5f;
    s.midSide = v[midSide] > .5f;
    s.inputAmplitude = v[input];
    s.inputPan = v[inputPan];
    s.outputAmplitude = v[output];
    s.outputPan = v[outputPan];
    s.bypass = v[bypass] > .5f;
    return s;
}
void Processor::prepareToPlay(double rate, int maximumFrames)
{
    blockCapacity = std::clamp(maximumFrames, 1, maxBlockSize);
    auto next = std::make_unique<path::PathState>();
    path::prepare(*next, rate, blockCapacity);
    for (auto& plane : keyCopy)
        plane.assign(static_cast<std::size_t>(blockCapacity), 0.f);
    displayInput.setSize(4, blockCapacity);
    displayGain.setSize(2, blockCapacity);
    meterClock.prepare(rate);
    meterFrames = 0;
    meterInput = {};
    meterOutput = {};
    meterKey = 0;
    meterMin = meterMax = 1;
    held = {};
    noteCount = 0;
    setLatencySamples(path::latencySamples(*next, settings(controls())));
    engine = std::move(next);
}
void Processor::releaseResources() { engine.reset(); }
void Processor::reset()
{
    if (engine)
        path::reset(*engine);
    meterClock.reset();
    held = {};
    noteCount = 0;
    meterFrames = 0;
    meterInput = {};
    meterOutput = {};
    meterKey = 0;
    meterMin = meterMax = 1;
}
float Processor::staticOutputDb(float inputDb, bool previouslyOpen) const noexcept
{
    return inputDb + gain::staticGainDb(settings(controls()), inputDb, previouslyOpen);
}
float Processor::keyFilterResponseDb(float frequencyHz) const noexcept
{
    return path::keyFilterResponseDb(settings(controls()), getSampleRate(), frequencyHz);
}
bool Processor::isBusesLayoutSupported(const BusesLayout& layout) const
{
    const auto main = layout.getMainInputChannelSet();
    if (main != layout.getMainOutputChannelSet() ||
        (main != juce::AudioChannelSet::mono() && main != juce::AudioChannelSet::stereo()))
        return false;
    if (layout.inputBuses.size() < 2)
        return true;
    const auto key = layout.getChannelSet(true, 1);
    return key.isDisabled() || key == juce::AudioChannelSet::mono() || key == juce::AudioChannelSet::stereo();
}
void Processor::note(const juce::MidiMessage& m) noexcept
{
    const int ch = m.getChannel() - 1;
    if (ch < 0 || ch >= 16)
        return;
    auto& down = held[static_cast<std::size_t>(ch)];
    if (m.isAllNotesOff() || m.isAllSoundOff())
    {
        noteCount -= static_cast<int>(down.count());
        down.reset();
        return;
    }
    if (m.isNoteOn() || m.isNoteOff())
    {
        const auto i = static_cast<std::size_t>(m.getNoteNumber());
        const bool on = m.isNoteOn();
        noteCount += static_cast<int>(on) - static_cast<int>(down.test(i));
        down.set(i, on);
    }
}
void Processor::process(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midiBuffer, bool hostBypass)
{
    juce::ScopedNoDenormals guard;
    auto main = getBusBuffer(buffer, false, 0);
    if (!engine || main.getNumChannels() == 0)
    {
        midiBuffer.clear();
        return;
    }
    if (recall.exchange(false))
        reset();
    Controls v = controls();
    UserSettings s = settings(v);
    auto configure = [&]
    {
        const int latency = path::latencySamples(*engine, s);
        if (latency != getLatencySamples())
            setLatencySamples(latency);
    };
    configure();
    const bool stereo = main.getNumChannels() >= 2;
    const bool editorVisible = watchMeters.load(std::memory_order_relaxed);
    const int keys = std::min(getChannelCountOfBus(true, 1), 2);
    auto ext = getBusBuffer(buffer, true, 1);
    auto render = [&](int first, int last)
    {
        const bool watching = editorVisible && v[display] > .5f;
        while (first < last)
        {
            const int count = std::min(last - first, blockCapacity);
            // The shell changes nothing in the audio: it hands the main bus over in place
            // and gives the key bus as its own copy, so the two never overlap.
            float* data[2]{main.getWritePointer(0, first), stereo ? main.getWritePointer(1, first) : nullptr};
            const float* key[2]{};
            for (int ch = 0; ch < keys; ++ch)
            {
                std::copy_n(ext.getReadPointer(ch, first), count, keyCopy[static_cast<std::size_t>(ch)].data());
                key[ch] = keyCopy[static_cast<std::size_t>(ch)].data();
            }
            path::Block block;
            block.main = data;
            block.key = keys > 0 ? key : nullptr;
            block.numChannels = stereo ? 2 : 1;
            block.keyChannels = keys;
            block.numSamples = count;
            block.notesHeld = noteCount > 0;
            block.hostBypassed = hostBypass;
            const bool useKey = v[expert] > .5f && v[external] > .5f;
            if (watching)
            {
                block.gainLow = displayGain.getWritePointer(0);
                block.gainHigh = displayGain.getWritePointer(1);
                for (int ch = 0; ch < 2; ++ch)
                {
                    displayInput.copyFrom(ch, 0, data[stereo ? ch : 0], count);
                    if (useKey)
                    {
                        if (keys > 0)
                            displayInput.copyFrom(2 + ch, 0, key[std::min(ch, keys - 1)], count);
                        else
                            displayInput.clear(2 + ch, 0, count);
                    }
                }
            }
            path::process(*engine, s, block);
            for (int pos = 0; watching && pos < count;)
            {
                const int window = std::min(count - pos, meterClock.length() - meterFrames);
                for (int ch = 0; ch < 2; ++ch)
                {
                    meterInput[ch] = std::max(meterInput[ch], displayInput.getMagnitude(ch, pos, window));
                    meterOutput[ch] =
                        std::max(meterOutput[ch], main.getMagnitude(stereo ? ch : 0, first + pos, window));
                    if (useKey)
                        meterKey = std::max(meterKey, displayInput.getMagnitude(2 + ch, pos, window));
                }
                if (!useKey)
                    meterKey = std::max(meterInput[0], meterInput[1]);
                if (noteCount > 0 && v[midi] > .5f)
                    meterKey = std::max(meterKey, 1.f);
                meterMin =
                    std::min(meterMin, juce::FloatVectorOperations::findMinimum(block.gainLow + pos, window));
                meterMax =
                    std::max(meterMax, juce::FloatVectorOperations::findMaximum(block.gainHigh + pos, window));
                meterFrames += window;
                pos += window;
                if (meterFrames == meterClock.length())
                {
                    auto sequence = published.load(std::memory_order_relaxed);
                    auto& c = history[sequence % columns];
                    c.in.store(std::max(meterInput[0], meterInput[1]), std::memory_order_relaxed);
                    c.out.store(std::max(meterOutput[0], meterOutput[1]), std::memory_order_relaxed);
                    c.inputL.store(meterInput[0], std::memory_order_relaxed);
                    c.inputR.store(meterInput[1], std::memory_order_relaxed);
                    c.outputL.store(meterOutput[0], std::memory_order_relaxed);
                    c.outputR.store(meterOutput[1], std::memory_order_relaxed);
                    c.key.store(meterKey, std::memory_order_relaxed);
                    c.gainMin.store(meterMin, std::memory_order_relaxed);
                    c.gainMax.store(meterMax, std::memory_order_relaxed);
                    published.store(sequence + 1, std::memory_order_release);
                    meterClock.advance();
                    meterFrames = 0;
                    meterInput = {};
                    meterOutput = {};
                    meterKey = 0;
                    meterMin = meterMax = 1;
                }
            }
            first += count;
        }
    };
    int position = 0;
    for (const auto event : midiBuffer)
    {
        const auto* bytes = event.data;
        if (event.numBytes < 3 || bytes == nullptr)
            continue;
        const int kind = bytes[0] & 0xf0;
        const bool cc = kind == 0xb0 && v[midi] > .5f
            && (pendingMidiLearn() >= 0 || mappings.mappingFor(bytes[1]) >= 0);
        if (!cc && kind != 0x80 && kind != 0x90 && !(kind == 0xb0 && (bytes[1] == 120 || bytes[1] == 123)))
            continue;
        const auto next = std::clamp(event.samplePosition, position, main.getNumSamples());
        render(position, next);
        if (cc && applyController(bytes[1], bytes[2]))
        {
            v = controls();
            s = settings(v);
            configure();
        }
        note(event.getMessage());
        position = next;
    }
    render(position, main.getNumSamples());
    midiBuffer.clear();
}
void Processor::processBlock(juce::AudioBuffer<float>& b, juce::MidiBuffer& m) { process(b, m, false); }
void Processor::processBlockBypassed(juce::AudioBuffer<float>& b, juce::MidiBuffer& m)
{
    process(b, m, true);
}
void Processor::getStateInformation(juce::MemoryBlock& data)
{
    auto tree = state.copyState();
    tree.setProperty("version", 1, nullptr);
    storeMappings(tree);
    if (auto xml = tree.createXml())
        copyXmlToBinary(*xml, data);
}
bool Processor::restoreState(const void* data, int size)
{
    if (data == nullptr || size <= 0 || size > 262144)
        return false;
    auto xml = getXmlFromBinary(data, size);
    if (!xml || !xml->hasTagName("ADIG") || xml->getStringAttribute("version") != "1")
        return false;
    auto tree = juce::ValueTree::fromXml(*xml);
    adi::MidiLearn::Mapping savedMappings;
    // Songs saved by version 0.1 may carry its stored A/B slots. They are checked as
    // before and set aside: this version keeps A/B in the window only.
    adi::ParameterComparisonSlots::Restored savedComparison;
    if (!readMappings(tree, savedMappings)
        || !adi::ParameterComparisonSlots::readFromTree(tree, *this, savedComparison)
        || tree.getNumChildren() != controlCount)
        return false;
    for (const char* id : ids)
    {
        auto child = tree.getChildWithProperty("id", id);
        if (!child.isValid() || !child.hasType("PARAM") || !child.hasProperty("value"))
            return false;
        const auto text = child["value"].toString().toStdString();
        float value = 0;
        auto parsed = adi::fromCharsFloat(text.data(), text.data() + text.size(), value);
        const auto& limits = state.getParameter(id)->getNormalisableRange();
        if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size() || !std::isfinite(value) ||
            value < limits.start || value > limits.end || limits.snapToLegalValue(value) != value)
            return false;
    }
    restoreProjectMappings(savedMappings);
    state.replaceState(tree);
    recall.store(true);
    return true;
}
juce::AudioProcessorEditor* Processor::createEditor() { return new Editor(*this); }
} // namespace adig
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new adig::Processor(); }
