#include "../Source/Processor.h"
#include <algorithm>
#include <clocale>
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
float mean(const std::vector<float>& values)
{
    double sum=0.;
    for (float value:values) sum+=std::abs(value);
    return static_cast<float>(sum/double(values.size()));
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
    require(std::abs(actual[36]-actual[250])>1.e-7f,"Mapped output gain had no audio effect");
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

void verifyNoteGate()
{
    Processor whole, divided;
    prepare(whole);prepare(divided);
    settle(whole);settle(divided);
    const float closed=mean(render(whole,256));render(divided,256);
    const auto on=juce::MidiMessage::noteOn(1,60,(juce::uint8)100);
    const auto off=juce::MidiMessage::noteOff(1,60);
    const auto actual=render(whole,256,event(on,71));
    auto expected=render(divided,71);
    auto rest=render(divided,185,event(on));
    expected.insert(expected.end(),rest.begin(),rest.end());
    require(actual==expected,"Note on shifted across callback boundary");
    for(int i=0;i<6;++i)render(whole,256);
    const float held=mean(render(whole,256));
    require(held>.009f && held>5.f*closed,"Held note did not open below-threshold audio");
    render(whole,256,event(off,145));settle(whole);
    require(mean(render(whole,256))<.2f*held,"Note release left the gate open");
    require(whole.published.load()==0,"Hidden gate produced UI history");
}
void verifySuiteBasics()
{
    auto findButton = [](juce::Component& root, const juce::String& label) -> juce::TextButton*
    {
        for (auto* child : root.getChildren())
            if (auto* b = dynamic_cast<juce::TextButton*>(child); b != nullptr && b->getButtonText() == label)
                return b;
        return nullptr;
    };
    auto findSlider = [](juce::Component& root, const juce::String& name) -> juce::Slider*
    {
        for (auto* child : root.getChildren())
        {
            if (auto* s = dynamic_cast<juce::Slider*>(child); s != nullptr && s->getName() == name)
                return s;
            for (auto* nested : child->getChildren())
                if (auto* s = dynamic_cast<juce::Slider*>(nested); s != nullptr && s->getName() == name)
                    return s;
        }
        return nullptr;
    };
    auto makeClick = [](juce::Component& target, juce::Point<float> pos, int mods)
    {
        const auto now = juce::Time::getCurrentTime();
        return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(), pos,
            juce::ModifierKeys(mods | juce::ModifierKeys::leftButtonModifier), 1.f, 0.f, 0.f, 0.f, 0.f,
            &target, &target, now, pos, now, 1, false);
    };
    Processor p;
    p.prepareToPlay(48000., 256);
    auto* thresh = p.state.getParameter(ids[threshold]);
    const float defaultNorm = thresh->getDefaultValue();
    std::unique_ptr<juce::AudioProcessorEditor> ui(p.createEditor());
    require(ui != nullptr && ui->getWantsKeyboardFocus(), "ADI-G editor wants keyboard focus");
    ui->setSize(1280, 800);
    auto* knob = findSlider(*ui, "Threshold");
    require(knob != nullptr, "ADI-G Threshold knob exists");
    p.state.copyState();
    p.undo.clearUndoHistory();
    p.undo.beginNewTransaction("Edit threshold");
    thresh->beginChangeGesture();
    thresh->setValueNotifyingHost(thresh->convertTo0to1(-36.f));
    thresh->endChangeGesture();
    p.state.copyState();
    require(ui->keyPressed(juce::KeyPress('z', juce::ModifierKeys::commandModifier, 0)) &&
            std::abs(thresh->getValue() - defaultNorm) < 1.e-5f,
            "ADI-G Ctrl/Cmd+Z undoes edit");
    require(ui->keyPressed(juce::KeyPress('Z', juce::ModifierKeys::commandModifier | juce::ModifierKeys::shiftModifier, 0)) &&
            std::abs(p.state.getRawParameterValue(ids[threshold])->load() + 36.f) < .05f,
            "ADI-G Ctrl/Cmd+Shift+Z redoes edit");
    knob->mouseDown(makeClick(*knob, knob->getLocalBounds().getCentre().toFloat(),
                              juce::ModifierKeys::commandModifier));
    require(std::abs(thresh->getValue() - defaultNorm) < 1.e-5f,
            "ADI-G Ctrl/Cmd+click resets knob to default");

    // Meter peak click reset.
    juce::Component* graphComp = nullptr;
    for (auto* child : ui->getChildren())
        if (child->getName() == "Gate transfer and history")
            graphComp = child;
    require(graphComp != nullptr, "ADI-G graph exists");
    p.watchMeters.store(true);
    juce::AudioBuffer<float> tone(2, 256);
    juce::MidiBuffer events;
    for (int block = 0; block < 24; ++block)
    {
        for (int ch = 0; ch < 2; ++ch)
            for (int i = 0; i < 256; ++i)
                tone.setSample(ch, i, .5f * std::sin(float(block * 256 + i) * .15f));
        p.processBlock(tone, events);
    }
    const auto beforeImg = graphComp->createComponentSnapshot(graphComp->getLocalBounds());
    const int meterW = std::clamp(graphComp->getWidth() / 8, 104, 154);
    const auto meterBox = graphComp->getLocalBounds().removeFromRight(meterW);
    const auto inner = meterBox.reduced(9, 5);
    const int col = inner.getWidth() / 3;
    const juce::Point<float> outPeakPos(float(inner.getX() + col + col / 2), float(inner.getBottom() - 10));
    graphComp->mouseDown(makeClick(*graphComp, outPeakPos, 0));
    const auto afterImg = graphComp->createComponentSnapshot(graphComp->getLocalBounds());
    int diffPixels = 0;
    for (int y = inner.getBottom() - 20; y < inner.getBottom(); ++y)
        for (int x = inner.getX() + col; x < inner.getX() + 2 * col; ++x)
            if (beforeImg.getPixelAt(x, y) != afterImg.getPixelAt(x, y)) ++diffPixels;
    require(diffPixels >= 8, "ADI-G clicking meter peak readout resets held peak");
    p.watchMeters.store(false);

    // A/B slots survive editor close/reopen and getStateInformation/restoreState.
    auto* btnA = findButton(*ui, "A");
    auto* btnB = findButton(*ui, "B");
    require(btnA != nullptr && btnB != nullptr, "ADI-G A/B buttons exist");
    thresh->setValueNotifyingHost(thresh->convertTo0to1(-30.f));
    btnB->onClick();
    require(std::abs(p.state.getRawParameterValue(ids[threshold])->load() + 18.f) < .05f,
            "ADI-G switching to B loads slot B");
    thresh->setValueNotifyingHost(thresh->convertTo0to1(-42.f));
    ui.reset();
    ui.reset(p.createEditor());
    btnA = findButton(*ui, "A");
    btnB = findButton(*ui, "B");
    require(btnB != nullptr && btnB->getToggleState(), "ADI-G active slot B survives editor reopen");
    btnA->onClick();
    require(std::abs(p.state.getRawParameterValue(ids[threshold])->load() + 30.f) < .05f,
            "ADI-G slot A survives editor close/reopen");
    btnB->onClick();
    juce::MemoryBlock savedAb;
    p.getStateInformation(savedAb);
    Processor restored;
    require(restored.restoreState(savedAb.getData(), static_cast<int>(savedAb.getSize())),
            "ADI-G state with A/B slots restores");
    std::unique_ptr<juce::AudioProcessorEditor> ui2(restored.createEditor());
    auto* btnA2 = findButton(*ui2, "A");
    auto* btnB2 = findButton(*ui2, "B");
    require(btnB2 != nullptr && btnB2->getToggleState() &&
            std::abs(restored.state.getRawParameterValue(ids[threshold])->load() + 42.f) < .05f,
            "ADI-G restored state preserves active slot B");
    btnA2->onClick();
    require(std::abs(restored.state.getRawParameterValue(ids[threshold])->load() + 30.f) < .05f,
            "ADI-G restored state preserves inactive slot A");
    auto xml = juce::AudioProcessor::getXmlFromBinary(savedAb.getData(), static_cast<int>(savedAb.getSize()));
    require(xml != nullptr && xml->getChildByName("Comparison") != nullptr, "ADI-G saves Comparison element");
    auto* cmp = xml->getChildByName("Comparison");
    cmp->setAttribute("active", "2");
    juce::MemoryBlock bad;
    juce::AudioProcessor::copyXmlToBinary(*xml, bad);
    require(!restored.restoreState(bad.getData(), static_cast<int>(bad.getSize())) &&
            std::abs(restored.state.getRawParameterValue(ids[threshold])->load() + 30.f) < .05f,
            "ADI-G malformed Comparison rejected transactionally");
    xml->removeChildElement(cmp, true);
    juce::MemoryBlock legacy;
    juce::AudioProcessor::copyXmlToBinary(*xml, legacy);
    require(restored.restoreState(legacy.getData(), static_cast<int>(legacy.getSize())),
            "ADI-G legacy state without Comparison restores");

    // Saved state with dot-decimal Comparison values must restore under comma-decimal LC_NUMERIC.
    {
        const char* current = std::setlocale(LC_NUMERIC, nullptr);
        const std::string savedLocale = current ? std::string(current) : std::string("C");
        bool commaActive = false;
        for (const char* name : {"de_DE.UTF-8", "de_DE.utf8", "fr_FR.UTF-8", "fr_FR.utf8", "German_Germany.1252", "de-DE"})
        {
            if (std::setlocale(LC_NUMERIC, name) != nullptr)
            {
                const auto* conv = std::localeconv();
                if (conv != nullptr && conv->decimal_point != nullptr && conv->decimal_point[0] == ',')
                {
                    commaActive = true;
                    break;
                }
            }
        }
        if (commaActive)
        {
            Processor commaProc;
            require(commaProc.restoreState(savedAb.getData(), static_cast<int>(savedAb.getSize())),
                    "ADI-G restores saved Comparison state under comma-decimal LC_NUMERIC");
            require(commaProc.activeComparisonSlot() == 1 &&
                    std::abs(commaProc.state.getRawParameterValue(ids[threshold])->load() + 42.f) < .05f,
                    "ADI-G comma-decimal restore keeps active slot B");
            commaProc.selectComparisonSlot(0);
            require(std::abs(commaProc.state.getRawParameterValue(ids[threshold])->load() + 30.f) < .05f,
                    "ADI-G comma-decimal restore keeps inactive slot A");
        }
        std::setlocale(LC_NUMERIC, savedLocale.c_str());
    }
    // Undo/Redo after A/B switch must restore active slot and never destroy Slot B.
    {
        p.selectComparisonSlot(0);
        p.selectComparisonSlot(1);
        require(p.activeComparisonSlot() == 1 &&
                std::abs(p.state.getRawParameterValue(ids[threshold])->load() + 42.f) < .05f,
                "ADI-G switched A->B before Undo");
        require(p.undo.undo(), "ADI-G undoes A/B switch");
        require(p.activeComparisonSlot() == 0 &&
                std::abs(p.state.getRawParameterValue(ids[threshold])->load() + 30.f) < .05f,
                "ADI-G Undo after A->B restores active slot A and its value");
        p.selectComparisonSlot(1);
        require(p.activeComparisonSlot() == 1 &&
                std::abs(p.state.getRawParameterValue(ids[threshold])->load() + 42.f) < .05f,
                "ADI-G Slot B survives Undo after A->B");
        require(p.undo.undo() && p.activeComparisonSlot() == 0 &&
                p.undo.redo() && p.activeComparisonSlot() == 1 &&
                std::abs(p.state.getRawParameterValue(ids[threshold])->load() + 42.f) < .05f,
                "ADI-G Redo restores active slot B and its value");
    }
}
}
int main()
{
    try
    {
        const juce::ScopedJuceInitialiser_GUI juceEnvironment;
        verifyLearnAndState();
        verifyParameterRecall();
        verifyNoteGate();
        verifyMeterClock();
        verifySuiteBasics();
        std::cout<<"MIDI learn, sample boundaries, recall, note gate, inactive history and suite basics passed\n";
        return 0;
    }
    catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}

