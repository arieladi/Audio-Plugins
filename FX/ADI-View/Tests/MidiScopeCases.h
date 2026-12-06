#pragma once
#include "../Source/MidiScopeTimeline.h"
#include "../Source/Processor.h"

namespace adi::view::tests {
inline bool midiScopeRouting(double rate) {
    Processor receiver(false,juce::File::createTempFile("adiview-test-layout"));
    receiver.prepareToPlay(rate,257);
    auto storage=LocalMapping::create("midi-scope-test-"+std::to_string(receiver.liveId),SendRing::bytesFor(rate),MappingScope::module);
    if (!SendRing::initialise(storage.memory(),rate)) return false;
    SendRing tap(storage.memory());
    tap.listen(true);
    receiver.attachLocal(&tap);
    const juce::ScopeGuard detach([&]{receiver.attachLocal(nullptr);});
    juce::MidiBuffer events;
    juce::AudioBuffer<float> audio(2,257);
    for (int i=0;i<257;++i) { audio.setSample(0,i,static_cast<float>(i)); audio.setSample(1,i,-static_cast<float>(i)); }
    const auto run=[&](std::initializer_list<std::pair<int,int>> expected) {
        receiver.processBlock(audio,events);
        if (!events.isEmpty() || tap.queuedPackets()!=expected.size()) return false;
        int offset=0;
        for (const auto& [count,note]:expected) {
            bool good=false;
            if (!tap.read([&](const auto& stamp,auto,auto left,auto right) {
                good=static_cast<int>(stamp.scopeNotePlusOne)-1==note &&
                    static_cast<int>(left.first.size()+left.second.size())==count &&
                    left.first.front()==static_cast<float>(offset) && right.first.front()==-static_cast<float>(offset);
            }) || !good) return false;
            offset+=count;
        }
        for (int i=0;i<257;++i)
            if (audio.getSample(0,i)!=static_cast<float>(i) || audio.getSample(1,i)!=-static_cast<float>(i)) return false;
        return offset==257;
    };
    events.addEvent(juce::MidiMessage::noteOn(1,69,.8f),31);
    if (!run({{257,-1}})) return false;
    receiver.requestScopeMidi(true);
    events.addEvent(juce::MidiMessage::noteOn(2,41,.8f),5);
    events.addEvent(juce::MidiMessage::noteOn(6,127,.8f),97);
    events.addEvent(juce::MidiMessage::allNotesOff(2),111);
    events.addEvent(juce::MidiMessage::noteOn(6,72,juce::uint8(0)),150);
    events.addEvent(juce::MidiMessage::noteOff(6,127),172);
    if (!run({{5,-1},{92,41},{160,127}}) || !run({{257,127}})) return false;
    events.addEvent(juce::MidiMessage::allSoundOff(6),41);
    if (!run({{41,127},{216,-1}})) return false;
    events.addEvent(juce::MidiMessage::noteOn(1,69,.8f),0);
    events.addEvent(juce::MidiMessage::noteOn(1,43,.8f),0);
    if (!run({{257,43}})) return false;
    receiver.requestScopeMidi(false); receiver.requestScopeMidi(true);
    if (!run({{257,-1}})) return false;
    MidiScopeTimeline timeline;
    timeline.append(-73,-73,3,69,true,rate,440.);
    timeline.append(101,-73,3,57,true,rate,440.);
    timeline.append(239,-73,3,57,true,rate,440.);
    timeline.append(301,-73,3,-1,true,rate,440.);
    int total=0;
    bool accurate=true;
    constexpr std::array<std::int64_t,3> starts{-73,101,239},ends{101,239,301};
    timeline.visit(-99,442,2,[&](auto from,auto to,const auto& cycle,auto serial) {
        const auto index=static_cast<std::size_t>(total++);
        accurate &= index<3 && from==starts[index] && to==ends[index] && serial>0 &&
            cycle.origin==static_cast<double>(starts[index]) && std::abs(cycle.samples-rate*2./(index?220.:440.))<1.e-8;
    });
    timeline.append(-500,-500,4,-1,false,rate,440.);
    timeline.visit(-500,442,1,[&](auto,auto,const auto&,auto){accurate=false;});
    return accurate && total==3 && timeline.latestNote()==-1;
}
}
