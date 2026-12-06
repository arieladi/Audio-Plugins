#include "MidiLearn.h"
#include "PluginProcessor.h"
#include <cmath>
#include <iostream>
#include <stdexcept>

namespace
{
void requireMidi(bool condition, const char* message)
{
    if (!condition) throw std::runtime_error(message);
}

void testMidiMappingCore()
{
    std::atomic<uint64_t> entry { (static_cast<uint64_t>(8) << 32) | 3 };
    requireMidi(!adiq::midi_detail::storeForGeneration(entry, (static_cast<uint64_t>(7) << 32) | 2)
        && entry.load() == ((static_cast<uint64_t>(8) << 32) | 3),
        "An old controller generation must never replace a newly restored binding");
    requireMidi(adiq::midi_detail::storeForGeneration(entry, static_cast<uint64_t>(9) << 32),
        "Restored unmapped entries retain their future generation tombstone");
    requireMidi(!adiq::midi_detail::storeForGeneration(entry, (static_cast<uint64_t>(8) << 32) | 2)
        && entry.load() == (static_cast<uint64_t>(9) << 32),
        "An old pending learn must not overwrite a newer cancel or unmapped entry");
    requireMidi(adiq::midi_detail::storeForGeneration(entry, (static_cast<uint64_t>(9) << 32) | 6),
        "The current generation remains writable after restore");
    adiq::MidiLearn learning;
    requireMidi(learning.armedParameter() == -1 && learning.mappingFor(7) == -1,
        "MIDI mapping starts empty and unarmed");
    requireMidi(!learning.arm(-1, 8) && !learning.arm(8, 8), "MIDI arm rejects invalid parameters");
    requireMidi(learning.arm(3, 8), "MIDI arm accepts a real parameter");
    requireMidi(learning.controller(128, 64, 8).parameterIndex == -1 && learning.armedParameter() == 3,
        "Invalid controller cannot consume a pending learn");
    auto change = learning.controller(7, 127, 8);
    requireMidi(change.parameterIndex == 3 && change.normalised == 1.0f && learning.armedParameter() == -1,
        "The next valid CC learns, applies and disarms");
    requireMidi(learning.controller(7, 0, 8).normalised == 0.0f, "CC minimum maps to normalized zero");
    requireMidi(learning.controller(8, 64, 8).parameterIndex == -1, "Unmapped controllers are ignored");
    learning.arm(5, 8);
    change = learning.controller(7, 64, 8);
    requireMidi(change.parameterIndex == 5 && std::abs(change.normalised - 64.0f / 127.0f) < 1.0e-7f,
        "Relearning a controller replaces its mapping");
    learning.arm(2, 8);
    learning.cancel();
    requireMidi(learning.controller(8, 127, 8).parameterIndex == -1, "Cancel prevents a pending binding");
    const auto saved = learning.snapshot();
    learning.arm(1, 8);
    learning.clear();
    requireMidi(learning.armedParameter() == -1 && learning.mappingFor(7) == -1
        && learning.controller(8, 127, 8).parameterIndex == -1, "Clear invalidates mappings and pending learn");
    learning.restore(saved);
    requireMidi(learning.mappingFor(7) == 5 && learning.mappingFor(8) == -1, "Mapping snapshots restore exactly");
    requireMidi(learning.controller(7, 64, 3).parameterIndex == -1, "A mapping cannot access beyond parameter count");
    learning.arm(2, 8);
    learning.controller(127, 127, 8);
    learning.arm(1, 8);
    learning.controller(0, 0, 8);
    requireMidi(learning.mappingFor(127) == 2 && learning.mappingFor(0) == 1,
        "The complete CC0 through CC127 domain is supported");
    std::cout << "PASS fixed atomic MIDI CC learning, cancellation, replacement and snapshot semantics\n";
}

void testMidiProcessingAndState()
{
    auto processor = std::make_unique<ADIQAudioProcessor>();
    auto* gain = processor->parameters.getParameter("gain0");
    auto* quality = processor->parameters.getParameter("q0");
    requireMidi(processor->acceptsMidi() && !processor->producesMidi(), "The effect must advertise MIDI input only");
    requireMidi(gain != nullptr && quality != nullptr && !processor->armMidiLearn("missing"),
        "MIDI learning resolves real parameter IDs only");
    processor->prepareToPlay(48000.0, 32);
    juce::AudioBuffer<float> audio(2, 32);
    juce::AudioBuffer<double> doubleAudio(2, 32);
    juce::MidiBuffer midi;
    processor->armMidiLearn("gain0");
    midi.addEvent(juce::MidiMessage::noteOn(1, 69, static_cast<juce::uint8>(100)), 0);
    audio.clear();
    processor->processBlock(audio, midi);
    requireMidi(processor->midiLearnParameter() == gain->getParameterIndex(), "Notes do not consume CC learn");
    midi.clear();
    midi.addEvent(juce::MidiMessage::controllerEvent(16, 7, 127), 8);
    processor->processBlock(audio, midi);
    requireMidi(gain->getValue() == 1.0f && processor->midiLearnParameter() == -1
        && processor->midiMappingForController(7) == gain->getParameterIndex(),
        "Float processing learns and applies a channel16 controller");
    midi.clear();
    midi.addEvent(juce::MidiMessage::controllerEvent(1, 7, 0), 0);
    doubleAudio.clear();
    processor->processBlock(doubleAudio, midi);
    requireMidi(gain->getValue() == 0.0f, "Learned CC responds on another MIDI channel in double precision");
    midi.clear();
    midi.addEvent(juce::MidiMessage::controllerEvent(2, 7, 64), 0);
    processor->processBlockBypassed(audio, midi);
    requireMidi(std::abs(gain->getValue() - 64.0f / 127.0f) < 0.001f,
        "MIDI control remains active while float processing is bypassed");
    processor->armMidiLearn("q0");
    midi.clear();
    midi.addEvent(juce::MidiMessage::controllerEvent(3, 74, 127), 0);
    processor->processBlockBypassed(doubleAudio, midi);
    requireMidi(quality->getValue() == 1.0f, "Double bypass processing supports MIDI learning");
    requireMidi(!processor->history.canUndo(), "Realtime MIDI does not allocate plugin undo transactions");

    juce::MemoryBlock state;
    processor->getStateInformation(state);
    processor->clearMidiMappings();
    processor->armMidiLearn("gain0");
    processor->setStateInformation(state.getData(), static_cast<int>(state.getSize()));
    requireMidi(processor->midiMappingForController(7) == gain->getParameterIndex()
        && processor->midiMappingForController(74) == quality->getParameterIndex()
        && processor->midiLearnParameter() == -1, "Host state restores bindings and cancels pending learn");

    const auto validText = juce::String::fromUTF8(static_cast<const char*>(state.getData()), static_cast<int>(state.getSize()));
    auto invalid = juce::JSON::parse(validText);
    auto* entries = invalid.getDynamicObject()->getProperty("midiMappings").getArray();
    requireMidi(entries != nullptr && entries->size() == 2, "Host state serializes exact learned mappings");
    entries->add(entries->getFirst().clone());
    const auto invalidText = juce::JSON::toString(invalid);
    gain->setValueNotifyingHost(0.25f);
    processor->setStateInformation(invalidText.toRawUTF8(), static_cast<int>(invalidText.getNumBytesAsUTF8()));
    requireMidi(std::abs(gain->getValue() - 0.25f) < 0.001f
        && processor->midiMappingForController(7) == gain->getParameterIndex(),
        "Duplicate controller state is rejected atomically before parameters or mappings change");

    auto oldDocument = juce::JSON::parse(validText);
    oldDocument.getDynamicObject()->removeProperty("midiMappings");
    const auto oldText = juce::JSON::toString(oldDocument);
    processor->setStateInformation(oldText.toRawUTF8(), static_cast<int>(oldText.getNumBytesAsUTF8()));
    requireMidi(processor->midiMappingForController(7) == -1 && processor->midiMappingForController(74) == -1,
        "Older host states remain valid and clear newer mappings");
    processor->armMidiLearn("freq0");
    midi.clear();
    midi.addEvent(juce::MidiMessage::controllerEvent(1, 20, 0), 0);
    processor->processBlock(audio, midi);
    requireMidi(std::abs(processor->parameters.getRawParameterValue("freq0")->load() - 10.0f) < 0.01f,
        "Frequency MIDI minimum matches the visible 10Hz range");
    midi.clear();
    midi.addEvent(juce::MidiMessage::controllerEvent(1, 20, 127), 0);
    processor->processBlock(audio, midi);
    requireMidi(std::abs(processor->parameters.getRawParameterValue("freq0")->load() - 30000.0f) < 0.1f,
        "Frequency MIDI maximum matches the visible 30kHz range rather than host headroom");
    midi.clear();
    midi.addEvent(juce::MidiMessage::controllerEvent(1, 20, 64), 0);
    processor->processBlock(audio, midi);
    const auto frequencyRange = zlp::getLogMidRange(10.0f, 30000.0f, 1000.0f, 0.0f);
    requireMidi(std::abs(processor->parameters.getRawParameterValue("freq0")->load()
        - frequencyRange.convertFrom0to1(64.0f / 127.0f)) < 0.05f,
        "Frequency MIDI interpolation matches the panel logarithmic-midpoint control");
    processor->releaseResources();
    std::cout << "PASS MIDI input processing, bypass, precision, channels and validated host-state persistence\n";
}
}

void runADIQMidiLearnTests()
{
    testMidiMappingCore();
    testMidiProcessingAndState();
}
