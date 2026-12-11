#include "Processor.h"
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
    comparison.initialize(*this);
}
Controls Processor::controls() const noexcept
{
    Controls v;
    for (std::size_t i = 0; i < v.size(); ++i)
        v[i] = raw[i]->load(std::memory_order_relaxed);
    return v;
}
void Processor::prepareToPlay(double rate, int maximumFrames)
{
    auto next = std::make_unique<GateAudio>();
    next->prepare(rate, maximumFrames);
    monoPlane.resize(static_cast<std::size_t>(next->capacity()));
    displayInput.setSize(4, next->capacity());
    displayGain.setSize(2, next->capacity());
    meterClock.prepare(rate);
    meterFrames = 0;
    meterInput = {};
    meterOutput = {};
    meterKey = 0;
    meterMin = meterMax = 1;
    held = {};
    noteCount = 0;
    setLatencySamples(next->configure(controls()));
    engine = std::move(next);
}
void Processor::releaseResources() { engine.reset(); }
void Processor::reset()
{
    if (engine)
        engine->reset();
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
    const Controls v = controls();
    adi::mix::gate::Settings s;
    s.style = static_cast<adi::mix::gate::Style>(static_cast<int>(v[style]));
    const bool up = s.style == adi::mix::gate::Style::Upward;
    s.thresholdDb = v[up ? upwardThreshold : threshold];
    s.ratio = v[up ? upwardRatio : ratio];
    s.kneeDb = v[knee];
    s.rangeDb = v[range];
    s.attackSeconds = v[attack] * .001f;
    s.releaseSeconds = v[release] * .001f;
    s.holdMs = v[hold];
    return inputDb + adi::mix::gate::targetGainDb(s, inputDb, previouslyOpen);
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
    auto configure = [&]
    {
        const int latency = engine->configure(v);
        if (latency != getLatencySamples())
            setLatencySamples(latency);
    };
    configure();
    const bool stereo = main.getNumChannels() == 2;
    const bool editorVisible = watchMeters.load(std::memory_order_relaxed);
    const int keys = getChannelCountOfBus(true, 1);
    auto ext = getBusBuffer(buffer, true, 1);
    auto render = [&](int first, int last)
    {
        const bool watching = editorVisible && v[display] > .5f;
        const bool bypassed = hostBypass || v[bypass] > .5f;
        while (first < last)
        {
            const int count = std::min(last - first, engine->capacity());
            float* data[2]{main.getWritePointer(0, first),
                           stereo ? main.getWritePointer(1, first) : monoPlane.data()};
            if (!stereo)
                std::copy_n(data[0], count, data[1]);
            const float* key[2]{keys ? ext.getReadPointer(0, first) : nullptr,
                                keys ? ext.getReadPointer(keys > 1 ? 1 : 0, first) : nullptr};
            GainTrace trace;
            const bool useKey = v[expert] > .5f && v[external] > .5f;
            if (watching)
            {
                trace = {displayGain.getWritePointer(0), displayGain.getWritePointer(1)};
                for (int ch = 0; ch < 2; ++ch)
                {
                    displayInput.copyFrom(ch, 0, data[ch], count);
                    if (useKey)
                    {
                        if (key[ch])
                            displayInput.copyFrom(2 + ch, 0, key[ch], count);
                        else
                            displayInput.clear(2 + ch, 0, count);
                    }
                }
            }
            engine->process(data, key, count, stereo, noteCount > 0, bypassed, trace);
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
                    std::min(meterMin, juce::FloatVectorOperations::findMinimum(trace.lowest + pos, window));
                meterMax =
                    std::max(meterMax, juce::FloatVectorOperations::findMaximum(trace.highest + pos, window));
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
void Processor::selectComparisonSlot(int slot)
{
    comparison.selectSlot(slot, *this, [this](const std::vector<float>& values)
    {
        adi::ParameterComparisonSlots::applyToState(*this, state, undo, values);
    });
}
void Processor::getStateInformation(juce::MemoryBlock& data)
{
    auto tree = state.copyState();
    tree.setProperty("version", 1, nullptr);
    storeMappings(tree);
    comparison.writeToTree(tree, *this);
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
    comparison.applyRestored(savedComparison, *this);
    recall.store(true);
    return true;
}
juce::AudioProcessorEditor* Processor::createEditor() { return new Editor(*this); }
} // namespace adig
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new adig::Processor(); }
