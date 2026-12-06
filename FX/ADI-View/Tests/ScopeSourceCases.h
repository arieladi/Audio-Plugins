#pragma once
#include <numbers>
#include "../Source/Worker.h"
#include "../Source/Layout.h"
#include <algorithm>
#include <chrono>
#include <iostream>
#include <source_location>
#include <thread>

namespace adi::view::tests {
inline bool classicSourceRouting(int hz) {
    struct Clock final : juce::AudioPlayHead {
        std::int64_t pos{};
        double rate=48000.,bpm=120.,origin=0.;
        int numerator=7,denominator=8;
        bool hasClock=false,playing=true;
        juce::Optional<PositionInfo> getPosition() const override {
            PositionInfo song; song.setIsPlaying(playing); song.setTimeInSamples(pos);
            if (hasClock) {
                const double ppq=origin+static_cast<double>(pos)*bpm/(rate*60.);
                const double length=numerator*4./denominator;
                const auto bar=static_cast<juce::int64>(std::floor(ppq/length));
                song.setPpqPosition(ppq); song.setTimeSignature(juce::AudioPlayHead::TimeSignature{numerator,denominator});
                song.setBpm(bpm); song.setBarCount(bar); song.setPpqPositionOfLastBarStart(length*static_cast<double>(bar));
            }
            return song;
        }
    } clock;
    clock.rate=hz;
    Processor receiver(false,juce::File::createTempFile("adiview-test-layout"));
    receiver.setPlayHead(&clock);
    receiver.prepareToPlay(hz,257);
    const auto sourceId=receiver.liveId ^ 0x527aU;
    SendTransport transport(receiver.hostFamily,sourceId);
    EndpointInfo info;
    info.projectId=sourceId;
    info.targetId=receiver.endpoint().projectId;
    info.rate=hz;
    info.available=true;
    receiver.edit([&](auto& state) {state.setProperty("shown",juce::String::toHexString(static_cast<juce::int64>(sourceId)),nullptr);});
    Worker worker(receiver);
    auto requests=std::make_shared<ClassicRequests>();
    auto values=defaultClassicValues;
    values[Smexoscope::kTimeWindow]=.30f;
    requests->emplace("master",ClassicRequest{values,0});
    requests->emplace("send",ClassicRequest{values,sourceId});
    worker.setClassic(requests);
    worker.setDemand(classicScopeDemand);
    std::array<float,257> sent{},sentR{};
    sent.fill(-.75f); sentR.fill(.5f);
    juce::AudioBuffer<float> own(2,257);
    juce::MidiBuffer midi;
    AudioStamp stamp;
    stamp.transportEpoch=1;
    stamp.playing=stamp.hasSongSample=true;
    bool keyed=false,classicSignal=false;
    int pitchSignal=0;
    // Offer about 5 ms of audio per wait at every device rate. A single 257-frame
    // callback at 768 kHz cannot feed a complete musical sweep on a busy worker.
    const int blocksPerTick=std::max(1,static_cast<int>(std::lround(hz*.005/own.getNumSamples())));
    const auto runUntil=[&](const auto& matches,std::int64_t sampleBudget=0,const std::source_location where=std::source_location::current()) {
        const auto initial=clock.pos;
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(sampleBudget ? 60 : 10);
        do {
            transport.refresh(info,Processor::nowMs());
            for (int block=0;block<blocksPerTick;++block) {
                for(int ch=0;ch<2;++ch) std::fill_n(own.getWritePointer(ch),own.getNumSamples(),ch==0?.5f:.25f);
                if (classicSignal) for (int j=0;j<own.getNumSamples();++j) {
                    const auto osc=float(.65*std::sin(2.*std::numbers::pi*double((clock.pos+j)%32)/32.));
                    own.setSample(0,j,osc);
                    sent[static_cast<std::size_t>(j)]=osc*.5f;
                }
                if (keyed) for (int j=0;j<own.getNumSamples();++j)
                    own.setSample(0,j,(clock.pos+j)%121<60 ? .1f : .8f);
                if (pitchSignal) for (int j=0;j<own.getNumSamples();++j) {
                    const auto stage=2.*std::numbers::pi*double(clock.pos+j)/hz;
                    const float selfSample=static_cast<float>(.7*std::sin(110.*stage));
                    const float sendSample=pitchSignal==1?static_cast<float>(.4*std::sin(220.*stage)):0.f;
                    own.setSample(0,j,selfSample); own.setSample(1,j,-selfSample);
                    sent[static_cast<std::size_t>(j)]=sentR[static_cast<std::size_t>(j)]=sendSample;
                }
                receiver.processBlock(own,midi);
                stamp.songSample=clock.pos; stamp.playing=clock.playing;
                transport.write(hz,stamp,sent,sentR);
                clock.pos+=own.getNumSamples();
            }
            if (const auto frame=worker.frame();frame && frame->classic.contains("master") && frame->classic.contains("send")) {
                const auto& local=*frame->classic.at("master");
                const auto& chosen=*frame->classic.at("send");
                if (local.rate==hz && chosen.rate==hz && matches(local,chosen)) return true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        } while(std::chrono::steady_clock::now()<deadline && (!sampleBudget || clock.pos-initial<sampleBudget));
        std::cerr<<"Scope source check at line "<<where.line()<<" after "<<(clock.pos-initial)
                 <<" frames at "<<hz<<" Hz\n";
        if (const auto frame=worker.frame()) {
            for (const auto& [request,layers]:frame->scopeCaptures) {
                std::cerr<<"pitchHz "<<frame->pitchHz(request)<<" source "<<(request.pitchSource?std::to_string(*request.pitchSource):"sum")<<" duration "<<int(request.duration)<<" edge "<<int(request.edge)<<" grid "<<request.grid;
                for (const auto& layer:layers) if (layer.picture && !layer.picture->scope.empty()) {
                    const auto& trace=layer.picture->scope;
                    std::cerr<<" ["<<trace.size()<<": "<<trace.front().firstSample<<","<<trace.back().lastSample<<"]";
                }
                std::cerr<<"\n";
            }
        }
        return false;
    };
    const auto above=[](const ClassicPicture& picture) {
        return std::count_if(picture.trace.begin(),picture.trace.end(),[](auto point){return point.y<OSC_CENTER/1.5;});
    };
    const auto below=[](const ClassicPicture& picture) {
        return std::count_if(picture.trace.begin(),picture.trace.end(),[](auto point){return point.y>OSC_CENTER*1.5;});
    };
    if (!runUntil([&](const auto& local,const auto& other){return above(local)>128 && below(other)>128 && above(other)==0;})) return false;
    auto coloured=std::make_shared<ClassicRequests>(*requests);
    const AnalysisBand rejectCarrier{0.,200.},passCarrier{300.,0.};
    coloured->emplace("high",ClassicRequest{values,0,passCarrier});
    coloured->emplace("copy",ClassicRequest{values,0,passCarrier});
    coloured->emplace("low",ClassicRequest{values,0,rejectCarrier});
    coloured->emplace("remoteHigh",ClassicRequest{values,sourceId,passCarrier});
    worker.setClassic(coloured);
    classicSignal=true;
    if (!runUntil([&](const auto& master,const auto&) {
        const auto frame=worker.frame();
        if (!frame->classic.contains("high") || !frame->classic.contains("copy") || !frame->classic.contains("low") ||
            !frame->classic.contains("remoteHigh")) return false;
        const auto countAbove=[](const ClassicPicture& trace,double fraction) {
            return std::count_if(trace.trace.begin(),trace.trace.end(),[&](auto pt){return std::abs(pt.y-OSC_CENTER)>fraction*OSC_CENTER;});
        };
        const auto& hi=*frame->classic.at("high"),&lo=*frame->classic.at("low"),&remote=*frame->classic.at("remoteHigh");
        return countAbove(master,.40)>100 && countAbove(hi,.40)>100 && countAbove(lo,.08)==0 &&
            countAbove(remote,.18)>100 && countAbove(remote,.40)==0 && hi.trace==frame->classic.at("copy")->trace;
    })) return false;
    auto frozenClassic=std::make_shared<ClassicRequests>(*coloured);
    for (auto& item:*frozenClassic) item.second.values[Smexoscope::kFreeze]=1.f;
    worker.setClassic(frozenClassic);
    worker.setDemand(0);
    if (!runUntil([&](const auto&,const auto&){
        const auto frame=worker.frame();
        return !transport.hasListener() && frame->classic.contains("remoteHigh") &&
            above(*frame->classic.at("high"))>0;
    })) return false;
    const auto heldMaster=worker.frame()->classic.at("high")->trace;
    const auto heldClassicSend=worker.frame()->classic.at("remoteHigh")->trace;
    info.available=false;
    clock.pos+=hz;
    if (!runUntil([&](const auto&,const auto&) {
        const auto frame=worker.frame();
        const bool disconnected=std::any_of(frame->sources.begin(),frame->sources.end(),[&](const auto& peer){
            return peer.liveId==sourceId && !peer.info.available;
        });
        return disconnected && !transport.hasListener() && frame->classic.contains("remoteHigh") &&
            frame->classic.at("high")->trace==heldMaster && frame->classic.at("remoteHigh")->trace==heldClassicSend;
    })) return false;
    info.available=true;
    worker.setDemand(classicScopeDemand);
    classicSignal=false;
    sent.fill(-.75f);
    worker.setClassic(requests);
    if (!runUntil([&](const auto& local,const auto& other){return !worker.frame()->classic.contains("high") &&
        above(local)>128 && below(other)>128;})) return false;
    const AnalysisBand lowPass{0.,400.},highPass{400.,0.};
    worker.setBands(std::make_shared<BandRequests>(BandRequests{{lowPass,adiview::Phase},{highPass,adiview::Phase}}));
    worker.setDemand(classicScopeDemand|adiview::Phase|filteredAnalysisDemand);
    const auto filteredPhase=[](const LayerPicture& record,float l,float r) {
        if (!record.picture || record.picture->phase.size()<8) return false;
        const auto& phase=record.picture->phase;
        return std::all_of(phase.end()-8,phase.end(),[&](auto point){
            return std::abs(point.left-l)<.0001f && std::abs(point.right-r)<.0001f;
        });
    };
    if (!runUntil([&](const auto&,const auto&) {
        const auto frame=worker.frame();
        if (!frame->bandPictures.contains(lowPass) || !frame->bandPictures.contains(highPass) || frame->layers.size()!=2) return false;
        const auto& pass=frame->bandPictures.at(lowPass);
        const auto& reject=frame->bandPictures.at(highPass);
        return pass.size()==2 && reject.size()==2 && pass[0].liveId==0 && pass[1].liveId==sourceId &&
            filteredPhase(pass[0],.5f,.25f) && filteredPhase(pass[1],-.75f,.5f) &&
            filteredPhase(reject[0],0.f,0.f) && filteredPhase(reject[1],0.f,0.f) &&
            filteredPhase(frame->layers[0],.5f,.25f) && filteredPhase(frame->layers[1],-.75f,.5f);
    })) return false;
    constexpr unsigned meterAndHistory=adiview::Levels|adiview::MeterK|adiview::Loudness|
        adiview::LoudnessHistory|adiview::Spectrogram;
    worker.setBands(std::make_shared<BandRequests>(BandRequests{{lowPass,meterAndHistory},{highPass,adiview::Spectrogram}}));
    if (!runUntil([&](const auto&,const auto&) {
        const auto frame=worker.frame();
        const auto passed=frame->bandPictures.find(lowPass),rejected=frame->bandPictures.find(highPass);
        if (passed==frame->bandPictures.end() || rejected==frame->bandPictures.end()) return false;
        const auto& layers=passed->second;
        if (layers.size()!=2 || rejected->second.size()!=1 || rejected->second.front().liveId!=0 ||
            layers[0].liveId!=0 || layers[1].liveId!=sourceId || !layers[0].picture || !layers[1].picture)
            return false;
        const auto& self=*layers[0].picture;
        const auto& send=*layers[1].picture;
        return !self.spectrogram.empty() && send.spectrogram.empty() &&
            !self.loudnessHistory.empty() && !send.loudnessHistory.empty() &&
            std::abs(self.peakDb[0]-float(20.*std::log10(.5)))<.1f &&
            std::abs(send.peakDb[0]-float(20.*std::log10(.75)))<.1f;
    })) return false;
    worker.setBands(nullptr);
    worker.setDemand(classicScopeDemand);
    if (!runUntil([&](const auto&,const auto&){return worker.frame()->bandPictures.empty();})) return false;
    info.available=false;
    if (!runUntil([&](const auto& local,const auto& other){return above(local)>128 && above(other)==0 && below(other)==0;})) return false;
    worker.setBands(std::make_shared<BandRequests>(BandRequests{{lowPass,adiview::Phase}}));
    worker.setDemand(classicScopeDemand|filteredAnalysisDemand);
    if (!runUntil([&](const auto&,const auto&) {
        const auto frame=worker.frame();
        const auto it=frame->bandPictures.find(lowPass);
        return it!=frame->bandPictures.end() && it->second.size()==1 && it->second.front().liveId==0 && filteredPhase(it->second.front(),.5f,.25f);
    })) return false;
    worker.setBands(nullptr);
    worker.setDemand(classicScopeDemand);
    info.available=true;
    if (!runUntil([&](const auto&,const auto& other){return below(other)>128;})) return false;
    auto back=std::make_shared<ClassicRequests>(*requests);
    back->at("send").source=0;
    worker.setClassic(back);
    if (!runUntil([&](const auto& local,const auto& other){return above(local)>128 && above(other)>128 && below(other)==0;})) return false;
    worker.setDemand(classicScopeDemand|adiview::Scope|sumScopeDemand|differenceScopeDemand);
    const auto captures=[](const auto& columns,float value){
        return columns.size()>=32 && columns[columns.size()/2].minimum==value && columns[columns.size()/2].maximum==value;
    };
    const auto signedWave=[](const ScopeWaveLayer& stored,float left,float right) {
        const auto& audio=stored.wave;
        if (!audio || audio->end()<=audio->begin()) return false;
        const auto mid=audio->begin()+(audio->end()-audio->begin())/2;
        return audio->visit(mid,mid+1,[&](auto l,auto r){return l[0]==left && r[0]==right;});
    };
    ScopeWaveLayer heldSend;
    if (!runUntil([&](const auto&,const auto&){
        const auto frame=worker.frame();
        if (frame->layers.size()!=2 || !frame->differenceScope || !frame->sumScope) return false;
        heldSend=frame->layers[1].wave;
        return signedWave(frame->layers[0].wave,.5f,.25f) && signedWave(heldSend,-.75f,.5f) &&
               signedWave(frame->combinedWave[0],-.25f,.75f) && signedWave(frame->combinedWave[1],1.25f,-.25f) &&
               captures(frame->layers[0].picture->scope,.5f) && captures(frame->layers[0].picture->scopeRight,.25f) &&
               captures(frame->layers[1].picture->scope,-.75f) && captures(frame->layers[1].picture->scopeRight,.5f) &&
               captures(frame->differenceScope->scopeRight,-.25f) && captures(frame->sumScope->scopeRight,.75f);
    })) return false;
    receiver.edit([&](auto& state){
        state.setProperty(scopeChannelKey(0),static_cast<int>(adiview::ScopeChannel::Mid),nullptr);
        state.setProperty(scopeChannelKey(sourceId),static_cast<int>(adiview::ScopeChannel::Side),nullptr);
    });
    if (!runUntil([&](const auto&,const auto&){
        const auto frame=worker.frame();
        if (frame->layers.size()!=2 || !frame->differenceScope || !frame->sumScope) return false;
        return captures(frame->layers[0].picture->scope,.375f) && captures(frame->layers[1].picture->scope,-.625f) &&
               frame->layers[0].picture->scopeRight.empty() && frame->sumScope->scopeRight.empty() &&
               captures(frame->differenceScope->scope,1.f) && captures(frame->sumScope->scope,-.25f);
    })) return false;
    ScopeAcquisition fast,longer,plus,minus;
    fast.windowMs=5; longer.windowMs=20;
    plus=minus=fast; plus.mix=ScopeMix::sum; minus.mix=ScopeMix::difference;
    auto scopes=std::make_shared<ScopeRequests>(ScopeRequests{fast,longer,plus,minus,fast});
    worker.setScopes(scopes);
    worker.setDemand(classicScopeDemand|configuredScopeDemand);
    if (!runUntil([&](const auto&,const auto&) {
        const auto frame=worker.frame();
        const auto find=[&](const ScopeAcquisition& key,float value,std::size_t source) {
            auto found=frame->scopeCaptures.find(key);
            if (found==frame->scopeCaptures.end() || source>=found->second.size()) return false;
            const auto& columns=found->second[source].picture->scope;
            const auto& recorded=found->second[source].wave;
            if (columns.empty() || !recorded.wave || recorded.wave->begin()!=columns.front().firstSample ||
                recorded.wave->end()!=columns.back().lastSample+1) return false;
            if (!captures(columns,value)) return false;
            const auto length=columns.back().lastSample-columns.front().firstSample+1;
            return std::llabs(length-std::llround(key.windowMs*hz*.001))<=2;
        };
        return frame->scopeCaptures.size()==4 && find(fast,.375f,0) && find(fast,-.625f,1) &&
               find(longer,.375f,0) && find(plus,-.25f,0) && find(minus,1.f,0);
    })) return false;
    auto keyedScope=fast;
    keyedScope.edge=adiview::ScopeTrigger::Rising; keyedScope.levelPercent=50;
    receiver.edit([&](auto& state){
        state.setProperty(scopeChannelKey(0),static_cast<int>(adiview::ScopeChannel::Stereo),nullptr);
        state.setProperty(scopeChannelKey(sourceId),static_cast<int>(adiview::ScopeChannel::Stereo),nullptr);
    });
    keyed=true;
    worker.setScopes(std::make_shared<ScopeRequests>(ScopeRequests{keyedScope}));
    if (!runUntil([&](const auto&,const auto&) {
        const auto frame=worker.frame();
        const auto it=frame->scopeCaptures.find(keyedScope);
        if (it==frame->scopeCaptures.end() || it->second.size()!=2) return false;
        const auto& m=*it->second[0].picture; const auto& k=*it->second[1].picture;
        if (m.scope.size()<32 || m.scopeRight.empty() || k.scope.empty() || k.scopeRight.empty()) return false;
        const auto t=m.scope.front().firstSample;
        return t%121==60 && t==m.scopeRight.front().firstSample && t==k.scope.front().firstSample &&
               t==k.scopeRight.front().firstSample && captures(k.scope,-.75f) && captures(k.scopeRight,.5f);
    })) return false;
    ScopeAcquisition grid;
    receiver.edit([&](auto& state){
        state.setProperty(scopeChannelKey(0),int(adiview::ScopeChannel::MidSide),nullptr);
        state.setProperty(scopeChannelKey(sourceId),int(adiview::ScopeChannel::MidSide),nullptr);
    });
    if (!runUntil([&](const auto&,const auto&) {
        const auto frame=worker.frame(); const auto it=frame->scopeCaptures.find(keyedScope);
        if (it==frame->scopeCaptures.end() || it->second.size()!=2) return false;
        const auto& master=*it->second[0].picture; const auto& send=*it->second[1].picture;
        if (!master.scopeMidSide || !send.scopeMidSide || master.scope.empty() || master.scopeRight.empty() ||
            send.scope.empty() || send.scopeRight.empty()) return false;
        const auto start=master.scope.front().firstSample;
        return start%121==60 && master.scopeRight.front().firstSample==start &&
               send.scope.front().firstSample==start && send.scopeRight.front().firstSample==start &&
               captures(send.scope,-.125f) && captures(send.scopeRight,-.625f);
    })) return false;
    grid.duration=ScopeDuration::sixteenth; grid.grid=true;
    worker.setScopes(std::make_shared<ScopeRequests>(ScopeRequests{grid}));
    const auto missingClock=[&](const auto&,const auto&) {
        auto f=worker.frame();const auto i=f->scopeCaptures.find(grid);
        return !f->hasMusicalClock && i!=f->scopeCaptures.end() && i->second.empty();
    };
    if (!runUntil(missingClock)) return false;
    clock.hasClock=true; clock.bpm=600.; clock.origin=.125;
    const auto gridReady=[&](const auto&,const auto&) {
        const auto frame=worker.frame(); const auto found=frame->scopeCaptures.find(grid);
        if (!frame->hasMusicalClock || found==frame->scopeCaptures.end() || found->second.size()!=2) return false;
        const auto& l=found->second.front().picture->scope; const auto& r=found->second.back().picture->scope;
        if (l.size()!=512 || r.size()!=512) return false;
        const auto t=l.front().firstSample;
        const double q=clock.origin+static_cast<double>(t)*clock.bpm/(clock.rate*60.);
        const auto samplesPerWindow=clock.rate*60./clock.bpm*.25;
        return std::abs((q*4.-std::round(q*4.))*samplesPerWindow)<.501 &&
               std::abs(static_cast<double>(l.back().lastSample-t+1)-samplesPerWindow)<=2. &&
               t==r.front().firstSample && l.back().lastSample==r.back().lastSample;
    };
    if (!runUntil(gridReady)) return false;
    const auto changePos=clock.pos;
    clock.origin+=static_cast<double>(clock.pos)*(clock.bpm-523.)/(clock.rate*60.); clock.bpm=523.;
    if (!runUntil([&](const auto& local,const auto& remote) {
        if (!gridReady(local,remote)) return false;
        return worker.frame()->scopeCaptures.at(grid).front().picture->scope.front().firstSample>=changePos;
    })) return false;
    clock.playing=false;
    const auto stopPos=clock.pos;
    const auto savedFirst=worker.frame()->scopeCaptures.at(grid).front().picture->scope.front().firstSample;
    if (!runUntil([&](const auto&,const auto&) {
        auto f=worker.frame(); const auto found=f->scopeCaptures.find(grid);
        if (clock.pos-stopPos<hz*.05 || found==f->scopeCaptures.end() || found->second.empty()) return false;
        const auto& trace=found->second.front().picture->scope;
        return !trace.empty() && trace.front().firstSample>=savedFirst && trace.front().firstSample<stopPos;
    })) return false;
    clock.hasClock=false; clock.playing=true;
    if (!runUntil(missingClock)) return false;
    ScopeAcquisition tuned;
    tuned.duration=ScopeDuration::frequency; tuned.grid=true; tuned.milliHz=440000; tuned.cycles=8;
    worker.setScopes(std::make_shared<ScopeRequests>(ScopeRequests{tuned}));
    const auto tunedReady=[&](const auto&,const auto&) {
        const auto f=worker.frame(); const auto it=f->scopeCaptures.find(tuned);
        if (receiver.wantsMusicalClock.load() || it==f->scopeCaptures.end() || it->second.size()!=2) return false;
        const auto& first=it->second.front().picture->scope;
        const auto& second=it->second.back().picture->scope;
        if (first.size()!=512 || second.size()!=first.size()) return false;
        const double period=hz*8./440.;
        const auto at=first.front().firstSample;
        return std::abs(static_cast<double>(at)-std::round(static_cast<double>(at)/period)*period)<.501 &&
               first.back().lastSample==second.back().lastSample && at==second.front().firstSample &&
               std::abs(static_cast<double>(first.back().lastSample-at+1)-period)<2.;
    };
    if (!runUntil(tunedReady)) return false;
    ScopeAcquisition pitch=tuned;
    pitch.duration=ScopeDuration::midi;
    auto noteSum=pitch,noteDifference=pitch;
    noteSum.mix=ScopeMix::sum; noteDifference.mix=ScopeMix::difference;
    worker.setScopes(std::make_shared<ScopeRequests>(ScopeRequests{pitch,noteSum,noteDifference}));
    if (!runUntil([&](const auto&,const auto&) {
        auto f=worker.frame(); return f->scopeCaptures.contains(pitch) && f->scopeMidiNote<0;
    })) return false;
    const auto noteStart=clock.pos+137;
    midi.addEvent(juce::MidiMessage::noteOn(1,60,.75f),13);
    midi.addEvent(juce::MidiMessage::noteOn(2,69,.75f),137);
    midi.addEvent(juce::MidiMessage::noteOff(2,69),199);
    if (!runUntil([&](const auto&,const auto&) {
        const auto f=worker.frame(); if (f->scopeMidiNote!=69) return false;
        for (const auto& request:{pitch,noteSum,noteDifference}) {
            const auto it=f->scopeCaptures.find(request);
            if (it==f->scopeCaptures.end() || it->second.size()!=(request.mix==ScopeMix::layers ? 2u : 1u)) return false;
            for (const auto& layer:it->second) {
                const auto& values=layer.picture->scope;
                if (values.size()!=512) return false;
                const auto start=values.front().firstSample;
                if (start<noteStart) return false;
                const double period=hz*8./440.;
                const double age=static_cast<double>(start-noteStart);
                if (std::abs(age-std::round(age/period)*period)>.501 ||
                    std::abs(static_cast<double>(values.back().lastSample-start+1)-period)>2.) return false;
            }
        }
        return true;
    })) return false;
    midi.addEvent(juce::MidiMessage::allNotesOff(2),41);
    if (!runUntil([&](const auto&,const auto&){return worker.frame()->scopeMidiNote<0;})) return false;
    worker.setScopes({});
    worker.setDemand(classicScopeDemand);
    if (!runUntil([&](const auto&,const auto&){return worker.frame()->scopeCaptures.empty() && !receiver.wantsMusicalClock.load();})) return false;

    // A named detector sets one sample clock for every trace in its pane.
    receiver.edit([&](auto& state) {
        state.setProperty(scopeChannelKey(0),int(adiview::ScopeChannel::Left),nullptr);
        state.setProperty(scopeChannelKey(sourceId),int(adiview::ScopeChannel::Right),nullptr);
    });
    ScopeAcquisition detected=tuned;
    detected.duration=ScopeDuration::detected;
    auto remotePitch=detected, diffPitch=detected,shownSumPitch=detected;
    shownSumPitch.pitchSource.reset();
    remotePitch.pitchSource=sourceId;
    diffPitch.mix=ScopeMix::difference; diffPitch.pitchSource=sourceId;
    auto fftRemote=remotePitch,fftSum=shownSumPitch;
    fftRemote.duration=fftSum.duration=ScopeDuration::spectral;
    auto shapeRemote=remotePitch,shapeSum=fftSum,unaligned=remotePitch;
    shapeRemote.alignment=shapeSum.alignment=adiview::PitchAlignment::waveform;
    unaligned.alignment=adiview::PitchAlignment::off;
    pitchSignal=1;
    worker.setScopes(std::make_shared<ScopeRequests>(ScopeRequests{detected,remotePitch,diffPitch,shownSumPitch,fftRemote,fftSum,shapeRemote,shapeSum,unaligned}));
    worker.setDemand(classicScopeDemand|configuredScopeDemand);
    const auto toneStart=clock.pos;
    std::int64_t firstTracked=-1,firstAligned=-1,stable=-1,lastComplete=-1;
    int consecutive=0;
    if (!runUntil([&](const auto&,const auto&) {
        const auto frame=worker.frame();
        const bool haveTime=std::abs(frame->pitchHz(detected)-110.)<=1. && std::abs(frame->pitchHz(remotePitch)-220.)<=2.
                         && std::abs(frame->pitchHz(shownSumPitch)-110.)<=1.;
        const bool haveSpectral=std::abs(frame->pitchHz(fftRemote)-220.)<=2. && std::abs(frame->pitchHz(fftSum)-110.)<=1.;
        if (!haveTime || !haveSpectral) { consecutive=0; return false; }
        if (firstTracked<0) firstTracked=clock.pos-toneStart;
        std::int64_t complete=std::numeric_limits<std::int64_t>::max();
        const auto aligned=[&] {
            for (const auto& request:{detected,remotePitch,diffPitch,shownSumPitch,fftRemote,fftSum,shapeRemote,shapeSum,unaligned}) {
                const auto found=frame->scopeCaptures.find(request);
                if (found==frame->scopeCaptures.end() || found->second.size()!=(request.mix==ScopeMix::layers ? 2u : 1u)) return false;
                std::int64_t start=-1;
                for (const auto& layer:found->second) {
                    const auto& trace=layer.picture->scope;
                    if (trace.size()!=512) return false;
                    const double length=hz*request.cycles/frame->pitchHz(request);
                    if (std::abs(double(trace.back().lastSample-trace.front().firstSample+1)-length)>2. ||
                        (start>=0 && trace.front().firstSample!=start)) return false;
                    start=trace.front().firstSample;
                    complete=std::min(complete,trace.back().lastSample);
                }
            }
            return true;
        };
        if (!aligned()) { consecutive=0; return false; }
        if (firstAligned<0) firstAligned=clock.pos-toneStart;
        if (complete>lastComplete) {
            lastComplete=complete;
            if (++consecutive>=3) { stable=clock.pos-toneStart; return true; }
        }
        return false;
    },static_cast<std::int64_t>(hz)*2)) return false;
    std::cout<<"pitch publication at "<<hz<<" Hz: first tracked "<<firstTracked<<", aligned "<<firstAligned
             <<", three complete windows "<<stable<<" input frames"<<std::endl;
    // A pane can keep the named spectral detector without keeping an
    // unsubscribed time-domain history or clearing another source.
    worker.setScopes(std::make_shared<ScopeRequests>(ScopeRequests{detected,fftRemote}));
    if (!runUntil([&](const auto&,const auto&) {
        const auto frame=worker.frame();
        return frame->pitchHz(fftRemote)>200. && !frame->detectedPitchHz.contains(sourceId)
            && frame->detectedPitchHz.contains(0) && frame->spectralPitchHz.size()==1;
    })) return false;
    worker.setScopes(std::make_shared<ScopeRequests>(ScopeRequests{detected,remotePitch,fftRemote}));
    pitchSignal=2;
    if (!runUntil([&](const auto&,const auto&) {
        const auto frame=worker.frame();
        return frame->detectedPitchHz.contains(sourceId) && frame->detectedPitchHz.at(sourceId)==0. &&
               frame->detectedPitchHz.at(0)>100. && frame->scopeCaptures.at(remotePitch).empty() && frame->scopeCaptures.at(fftRemote).empty();
    })) return false;
    pitchSignal=1;
    if (!runUntil([&](const auto&,const auto&) {
        const auto frame=worker.frame();
        return frame->detectedPitchHz.contains(sourceId) && frame->detectedPitchHz.at(sourceId)>200.;
    })) return false;
    info.available=false;
    if (!runUntil([&](const auto&,const auto&) {
        const auto frame=worker.frame();
        return frame->detectedPitchHz.contains(sourceId) && frame->detectedPitchHz.at(sourceId)==0. &&
               frame->scopeCaptures.at(remotePitch).empty() && frame->detectedPitchHz.at(0)>100.;
    })) return false;
    worker.setDemand(classicScopeDemand);
    if (!runUntil([&](const auto&,const auto&) {
        const auto frame=worker.frame();
        return frame->detectedPitchHz.empty() && frame->spectralPitchHz.empty() && frame->scopeCaptures.empty();
    })) return false;
    pitchSignal=0;
    info.available=true;keyed=false;
    sent.fill(-.75f);sentR.fill(.5f);
    clock.origin=0.;clock.numerator=1;clock.denominator=4;clock.bpm=600.;clock.hasClock=true;
    receiver.edit([&](auto& state) {
        state.setProperty(scopeChannelKey(0),int(adiview::ScopeChannel::Stereo),nullptr);
        state.setProperty(scopeChannelKey(sourceId),int(adiview::ScopeChannel::Stereo),nullptr);
    });
    ScopeAcquisition phrase;phrase.duration=ScopeDuration::bar;phrase.grid=true;
    auto longerPhrase=phrase;longerPhrase.duration=ScopeDuration::twoBars;
    auto longestPhrase=phrase;longestPhrase.duration=ScopeDuration::fourBars;
    worker.setScopes(std::make_shared<ScopeRequests>(ScopeRequests{phrase,longerPhrase,longestPhrase}));
    worker.setDemand(classicScopeDemand|configuredScopeDemand);
    auto fullPhrase=[&](const auto&,const auto&) {
        const auto frame=worker.frame();
        for (const auto& request:{phrase,longerPhrase,longestPhrase}) {
            const auto found=frame->scopeCaptures.find(request);
            if (found==frame->scopeCaptures.end() || found->second.size()!=2) return false;
            for (const auto& lane:found->second) {
                const auto& raw=lane.picture->phraseFrame;
                if (!raw) return false;
                const auto reading=adiview::summarizePhrase(adiview::measureFrozenPhrase(*raw));
                const float expected=lane.liveId==0 ? .375f : .125f;
                if (reading.burstCount!=1 || reading.gapCount!=0 || std::abs(reading.loudest50Db-20.f*std::log10(expected))>.001f)
                    return false;
            }
        }
        return true;
    };
    if (!signedWave(heldSend,-.75f,.5f)) return false;
    if (!runUntil(fullPhrase,static_cast<std::int64_t>(hz)*2)) return false;
    // Microphone input may have neither song position nor tempo.
    receiver.setPlayHead(nullptr);
    receiver.edit([](auto& state){state.removeProperty("shown",nullptr);});
    worker.setClassic({});
    worker.setScopes(std::make_shared<ScopeRequests>(ScopeRequests{tuned}));
    worker.setDemand(configuredScopeDemand);
    std::optional<std::int64_t> initialCycle;
    bool freeRunning=false;
    const auto limit=std::chrono::steady_clock::now()+std::chrono::seconds(5);
    do {
        for (int i=0;i<blocksPerTick;++i) receiver.processBlock(own,midi);
        const auto frame=worker.frame();
        if (frame && !receiver.wantsMusicalClock.load()) {
            const auto found=frame->scopeCaptures.find(tuned);
            if (found!=frame->scopeCaptures.end() && found->second.size()==1) {
                const auto& trace=found->second.front().picture->scope;
                if (trace.size()==512) {
                    const auto at=trace.front().firstSample;
                    const double samples=hz*8./440.;
                    if (std::abs(static_cast<double>(at)-std::round(static_cast<double>(at)/samples)*samples)>.501)
                        return false;
                    if (initialCycle && at>*initialCycle) { freeRunning=true; break; }
                    initialCycle=at;
                }
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    } while (std::chrono::steady_clock::now()<limit);
    if (!freeRunning) {
        std::cerr<<"Live input frequency scope did not advance without a host clock at "<<hz<<" Hz\n";
        return false;
    }
    worker.setScopes(std::make_shared<ScopeRequests>(ScopeRequests{pitch}));
    const auto midiDeadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
    bool sentNote=false,heardMidi=false;
    while (std::chrono::steady_clock::now()<midiDeadline) {
        const auto frame=worker.frame();
        if (frame && frame->scopeCaptures.contains(pitch)) {
            if (!sentNote) { midi.addEvent(juce::MidiMessage::noteOn(3,57,.8f),93); sentNote=true; }
            const auto& layers=frame->scopeCaptures.at(pitch);
            if (frame->scopeMidiNote==57 && layers.size()==1 && !layers.front().picture->scope.empty()) {
                const auto& trace=layers.front().picture->scope;
                if (std::abs(double(trace.back().lastSample-trace.front().firstSample+1)-hz*8./220.)<=2.) { heardMidi=true; break; }
            }
        }
        for (int i=0;i<blocksPerTick;++i) receiver.processBlock(own,midi);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    if (!heardMidi) { std::cerr<<"Live input MIDI scope did not receive the held pitch at "<<hz<<" Hz\n"; return false; }
    worker.setScopes(std::make_shared<ScopeRequests>(ScopeRequests{detected}));
    std::int64_t microphoneSample=0;
    const auto pitchDeadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
    while (std::chrono::steady_clock::now()<pitchDeadline) {
        for (int i=0;i<blocksPerTick;++i) {
            for (int j=0;j<own.getNumSamples();++j) {
                const auto value=static_cast<float>(.65*std::sin(static_cast<double>(microphoneSample+j)*2.*std::numbers::pi*330./hz));
                own.setSample(0,j,value); own.setSample(1,j,-value);
            }
            receiver.processBlock(own,midi); microphoneSample+=own.getNumSamples();
        }
        auto frame=worker.frame();
        if (frame && frame->detectedPitchHz.contains(0) && std::abs(frame->detectedPitchHz.at(0)-330.)<2. &&
            frame->scopeCaptures.contains(detected) && frame->scopeCaptures.at(detected).size()==1 &&
            frame->scopeCaptures.at(detected).front().picture->scope.size()==512) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    std::cerr<<"Live input pitch detector did not advance without transport at "<<hz<<" Hz\n";
    return false;
}
}
