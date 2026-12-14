#include "../Source/Processor.h"
#include "../../../Shared/ComparisonSlots.h"
#include <algorithm>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <vector>

namespace
{
using namespace adig;
void require(bool success, const char* message)
{
    if (!success) throw std::runtime_error(message);
}

void set(Processor& p, Control id, float physical)
{
    auto* value = p.state.getParameter(ids[id]);
    value->setValueNotifyingHost(value->convertTo0to1(physical));
}

void prepare(Processor& p)
{
    p.clearMidiMappings();
    set(p, style, 0);
    set(p, threshold, -18);
    set(p, ratio, 10);
    set(p, range, 60);
    set(p, attack, 0);
    set(p, hold, 0);
    set(p, release, 1);
    set(p, midi, 1);
    p.setRateAndBufferSizeDetails(48000, 256);
    p.prepareToPlay(48000, 256);
}
std::vector<float> render(Processor& p, int count, juce::MidiBuffer events = {})
{
    juce::AudioBuffer<float> audio(2, count);
    for (int ch=0; ch<2; ++ch) std::fill_n(audio.getWritePointer(ch),count,.01f);
    p.processBlock(audio,events);
    require(events.isEmpty(),"Gate consumed MIDI");
    if (count == 0) return {};
    return {audio.getReadPointer(0), audio.getReadPointer(0)+count};
}
juce::MidiBuffer event(juce::MidiMessage message, int position=0)
{
    juce::MidiBuffer events;
    events.addEvent(message,position);
    return events;
}
void settle(Processor& p)
{
    for (int i=0;i<40;++i) render(p,256);
}

void verifyLearnAndState()
{
    Processor whole, divided;
    prepare(whole);prepare(divided);settle(whole);settle(divided);
    auto* target=whole.state.getParameter(ids[output]);
    const float initial=target->getValue();
    const auto cc = juce::MidiMessage::controllerEvent(3,74,112);
    whole.armMidiLearn(output);divided.armMidiLearn(output);
    render(whole,0);render(divided,0);
    require(whole.pendingMidiLearn()==output && whole.midiControllerFor(output)<0,"Empty callback consumed MIDI Learn");
    require(target->getValue()==initial && whole.published.load()==0,"Empty callback wrote parameter or display");
    const auto actual=render(whole,256,event(cc,37));
    auto expected=render(divided,37);
    require(divided.pendingMidiLearn()==output,"Learn changed before the CC sample");
    const auto tail=render(divided,219,event(cc));
    expected.insert(expected.end(),tail.begin(),tail.end());
    require(actual==expected,"CC automation differs across the event block boundary");
    require(whole.midiControllerFor(output)==74 && whole.pendingMidiLearn()<0 && std::abs(target->getValue()-112.f/127.f)<1.e-5f,
            "Controller was not learned at its value");
    set(whole,midi,0);render(whole,32,event(juce::MidiMessage::controllerEvent(3,74,3)));
    require(std::abs(target->getValue()-112.f/127.f)<1.e-5f,"Disabled MIDI changed output");
    set(whole,midi,1);
    juce::MemoryBlock saved;
    whole.getStateInformation(saved);
    Processor restored;prepare(restored);
    require(restored.restoreState(saved.getData(),static_cast<int>(saved.getSize())),"Valid mapped project rejected");
    require(restored.midiControllerFor(output)==74,"Learned mapping lost on recall");
    render(restored,33,event(juce::MidiMessage::controllerEvent(3,74,21),9));
    auto* recalled=restored.state.getParameter(ids[output]);
    const float value=recalled->getValue();
    require(std::abs(value-21.f/127.f)<1.e-5f,"Recalled mapping did not control output");
    require(!restored.restoreState(saved.getData(),3),"Invalid state accepted");
    auto xml = juce::AudioProcessor::getXmlFromBinary(saved.getData(),static_cast<int>(saved.getSize()));
    require(xml != nullptr && xml->getChildByName("MidiMappings") != nullptr,"State did not store mapping");
    xml->getChildByName("MidiMappings")->setAttribute("cc74","obsoleteParameter");
    juce::MemoryBlock invalidMapping;
    juce::AudioProcessor::copyXmlToBinary(*xml,invalidMapping);
    require(!restored.restoreState(invalidMapping.getData(),static_cast<int>(invalidMapping.getSize())),"Unknown mapped target accepted");
    require(restored.midiControllerFor(output)==74 && recalled->getValue()==value,"Rejection modified mapping or parameter");
    restored.clearMidiMapping(output);
    require(restored.midiControllerFor(output)<0,"Individual clear failed");
    restored.armMidiLearn(threshold);restored.cancelMidiLearn();require(restored.pendingMidiLearn()<0,"Cancel failed");
}
void verifyParameterRecall()
{
    Processor source, recalled;
    std::uint32_t seed = 1130;
    for (int pass = 0; pass < 48; ++pass)
    {
        for (auto* parameter : source.getParameters())
        {
            seed = seed * 1664525u + 1013904223u;
            const float normalised = pass < 2 ? static_cast<float>(pass)
                                               : static_cast<float>(seed >> 8) / 16777216.f;
            parameter->setValueNotifyingHost(normalised);
        }
        juce::MemoryBlock saved, opened;
        source.getStateInformation(saved);
        require(recalled.restoreState(saved.getData(), static_cast<int>(saved.getSize())),
                "A saved gate parameter was outside its own range");
        recalled.getStateInformation(opened);
        require(opened == saved, "A gate parameter changed on project recall");
    }
}

// A song saved by version 0.1 carries its stored A/B slots next to the parameters. It opens
// with every parameter as saved; a damaged A/B block is refused as version 0.1 refused it.
void verifySongFromVersionOne()
{
    Processor source, recalled;
    set(source, style, 3);
    set(source, threshold, -31);
    set(source, output, .5f);
    juce::MemoryBlock plain;
    source.getStateInformation(plain);
    auto xml = juce::AudioProcessor::getXmlFromBinary(plain.getData(), static_cast<int>(plain.getSize()));
    require(xml != nullptr, "State is not XML");
    auto tree = juce::ValueTree::fromXml(*xml);
    adi::ParameterComparisonSlots slots;
    slots.initialize(source);
    slots.writeToTree(tree, source);
    require(tree.getChildWithName("Comparison").isValid(), "No A/B block written");
    const auto binary = [](const juce::ValueTree& t)
    {
        juce::MemoryBlock block;
        if (auto x = t.createXml())
            juce::AudioProcessor::copyXmlToBinary(*x, block);
        return block;
    };
    const auto old = binary(tree);
    require(recalled.restoreState(old.getData(), static_cast<int>(old.getSize())),
            "A song saved by version 0.1 with A/B slots was refused");
    juce::MemoryBlock reopened;
    recalled.getStateInformation(reopened);
    require(reopened == plain, "A song saved by version 0.1 changed a parameter on recall");
    auto damaged = tree.createCopy();
    damaged.getChildWithName("Comparison").setProperty("active", 2, nullptr);
    const auto bad = binary(damaged);
    require(!recalled.restoreState(bad.getData(), static_cast<int>(bad.getSize())), "A damaged A/B block was accepted");
}

// Every bus layout the plug-in offers, at three rates and three block sizes: it prepares, runs
// and gives finite audio.
void verifyLayouts()
{
    const auto channelSet = [](int count)
    {
        return count == 1 ? juce::AudioChannelSet::mono()
                          : count == 2 ? juce::AudioChannelSet::stereo() : juce::AudioChannelSet::disabled();
    };
    for (const double rate : {44100.0, 48000.0, 96000.0})
        for (const int block : {16, 512, 4096})
            for (int mainChannels = 1; mainChannels <= 2; ++mainChannels)
                for (int keyChannels = 0; keyChannels <= 2; ++keyChannels)
                {
                    Processor processor;
                    juce::AudioProcessor::BusesLayout layout;
                    layout.inputBuses.add(channelSet(mainChannels));
                    layout.inputBuses.add(channelSet(keyChannels));
                    layout.outputBuses.add(channelSet(mainChannels));
                    require(processor.setBusesLayout(layout), "A bus layout the gate offers was refused");
                    set(processor, expert, 1);
                    set(processor, external, keyChannels > 0 ? 1.f : 0.f);
                    processor.setRateAndBufferSizeDetails(rate, block);
                    processor.prepareToPlay(rate, block);
                    juce::AudioBuffer<float> audio(mainChannels + keyChannels, block);
                    juce::MidiBuffer events;
                    for (int pass = 0; pass < 4; ++pass)
                    {
                        for (int channel = 0; channel < audio.getNumChannels(); ++channel)
                            for (int i = 0; i < block; ++i)
                                audio.setSample(channel, i, .25f * std::sin(.01f * float((i + 1) * (channel + 2) * (pass + 1))));
                        processor.processBlock(audio, events);
                        for (int channel = 0; channel < mainChannels; ++channel)
                            for (int i = 0; i < block; ++i)
                                require(std::isfinite(audio.getSample(channel, i)), "The gate gave a non-finite sample");
                    }
                    require(processor.getLatencySamples() >= 0, "The gate reported a negative latency");
                    processor.releaseResources();
                }
}

void verifyMeterClock()
{
    for (const int rate : {44100, 48000, 88200, 96000, 176400, 192000, 352800, 384000, 705600, 768000})
    {
        Processor processor;
        constexpr int block = 257;
        set(processor, aheadOn, 0);
        set(processor, quality, 0);
        processor.setRateAndBufferSizeDetails(rate, block);
        processor.prepareToPlay(rate, block);
        processor.watchMeters.store(true);
        set(processor, display, 1);
        set(processor, bypass, 1);
        juce::AudioBuffer<float> buffer(2, block);
        juce::MidiBuffer events;
        int first = 0;
        // One tenth of a second must fill exactly twelve columns, including at 44.1 kHz.
        while (first < rate / 10)
        {
            const int count = std::min(block, rate / 10 - first);
            for (int channel = 0; channel < 2; ++channel)
                std::fill_n(buffer.getWritePointer(channel), count, channel == 0 ? 0.25f : -0.5f);
            juce::AudioBuffer<float> part(buffer.getArrayOfWritePointers(), 2, count);
            processor.processBlock(part, events);
            first += count;
        }
        require(processor.published.load() == 12, "Gate display clock lost its physical time scale");
        for (unsigned index = 0; index < 12; ++index)
        {
            const auto& sample = processor.history[index];
            require(sample.inputL.load() == 0.25f && sample.inputR.load() == 0.5f,
                    "Gate display changed the input peak");
            require(sample.outputL.load() == 0.25f && sample.outputR.load() == 0.5f,
                    "Gate display changed the dry output peak");
        }
        processor.watchMeters.store(false);
        for (int i = 0; i <= rate / (120 * block) + 1; ++i)
            processor.processBlock(buffer, events);
        require(processor.published.load() == 12, "Hidden gate published new meter columns");
    }
}

// A note that arrives inside a host block must act from its own sample on: one block with the
// note at sample 71 gives the same audio as two blocks split there. (What a held note does to
// the sound is the sound core's business and is not checked here.)
void verifyNoteBoundary()
{
    Processor whole, divided;
    prepare(whole);prepare(divided);
    settle(whole);settle(divided);
    render(whole,256);render(divided,256);
    const auto on=juce::MidiMessage::noteOn(1,60,(juce::uint8)100);
    const auto off=juce::MidiMessage::noteOff(1,60);
    const auto actual=render(whole,256,event(on,71));
    auto expected=render(divided,71);
    auto rest=render(divided,185,event(on));
    expected.insert(expected.end(),rest.begin(),rest.end());
    require(actual==expected,"Note on shifted across callback boundary");
    for(int i=0;i<6;++i)render(whole,256);
    render(whole,256,event(off,145));settle(whole);
    require(whole.published.load()==0,"Hidden gate produced UI history");
}
}
int main()
{
    try
    {
        const juce::ScopedJuceInitialiser_GUI juceEnvironment;
        verifyLearnAndState();
        verifyParameterRecall();
        verifySongFromVersionOne();
        verifyNoteBoundary();
        verifyLayouts();
        verifyMeterClock();
        std::cout<<"ADI-G shell checks passed: MIDI learn, sample boundaries, recall, songs of version 0.1, bus layouts, display clock\n";
        return 0;
    }
    catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}

