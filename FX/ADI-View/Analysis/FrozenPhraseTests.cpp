// SPDX-License-Identifier: AGPL-3.0-or-later
#include "FrozenPhrase.h"
#include "PhraseCapture.h"
#include "ViewAnalysis.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <vector>

namespace {
unsigned checks{},failures{};
void expect(bool condition,const char* label) {
    ++checks;
    if (!condition) {++failures;std::cerr<<label<<'\n';}
}
void shortWindow(int rate) {
    adiview::AnalysisEngine engine;
    adiview::ScopeSettings scope;
    scope.phrase=true; scope.completeWindow=true; scope.seconds=.025;
    const bool ready=engine.prepare(rate) && engine.setScope(scope);
    expect(ready,"short bar configuration");
    if (!ready) return;
    engine.setDemand(adiview::Scope);
    std::array<float,127> audio;
    audio.fill(.5f);
    std::int64_t first=0;
    auto processTo=[&](std::int64_t until) {
        while (first<until) {
            const auto n=static_cast<std::size_t>(std::min<std::int64_t>(until-first,audio.size()));
            engine.process(std::span(audio).first(n),{},first,19);
            first+=static_cast<std::int64_t>(n);
        }
        engine.publish();
        return engine.snapshot();
    };
    auto partial=processTo(rate/100);
    expect(!partial->frozenPhrase && !partial->phraseFrame,"partial short bar was labelled complete");
    auto complete=processTo(rate/30);
    expect(complete->scope.size()==512 && !complete->phraseFrame && complete->frozenPhrase &&
           complete->frozenPhrase->burstCount==0 && complete->frozenPhrase->gapCount==0,
           "25 ms bar must have a completed empty readout without a phrase frame");
    scope.seconds=.05;
    engine.setScope(scope);
    complete=processTo(first+rate/14);
    expect(complete->phraseFrame &&
           adiview::measureFrozenPhrase(*complete->phraseFrame).bursts.size()==1,
           "50 ms is long enough for one continuous burst");
}
void sparseWindow() {
    constexpr int samples=1280;
    std::array<float,samples> audio;
    adiview::PhraseFrame expected;
    for (int i=0;i<samples;++i) {
        const float value=i%2==0 ? -.25f : .5f;
        audio[i]=value;
        expected.cells[(i*adiview::PhraseFrame::count)/samples]={std::abs(value),value,value};
    }
    adiview::PhraseCapture capture;
    capture.append(16000,.08,0,0,std::span(audio).first(509));
    capture.append(16000,.08,509,0,std::span(audio).subspan(509));
    const auto frame=capture.forWindow(0,samples);
    expect(frame && std::equal(frame->cells.begin(),frame->cells.end(),expected.cells.begin(),
        [](const auto& a,const auto& b){return a.rms==b.rms && a.minimum==b.minimum && a.maximum==b.maximum;}),
        "short low-rate window lost sparse signed columns");
    std::array<float,2047> rounded{};
    capture.reset();
    capture.append(16000,double(rounded.size())/16000.,0,0,rounded);
    expect(bool(capture.forWindow(0,2047)),"frame/rate roundtrip waited for a sample from the next bar");
}
void run(int rate) {
    constexpr int bars=1;
    const auto samples=rate*2*bars;
    constexpr double seconds=2.*bars;
    adiview::PhraseCapture capture;
    std::array<float,509> left{},right{};
    for (int i=0;i<samples;) {
        const int count=std::min<int>(static_cast<int>(left.size()),samples-i);
        for (int j=0;j<count;++j) {
            const auto fraction=double(i+j)/samples;
            left[j]=fraction>=.05 && fraction<.25 ? .5f : fraction>=.55 && fraction<.85 ? .125f : 0.f;
            right[j]=left[j];
        }
        capture.append(rate,seconds,i,0,std::span(left).first(count),std::span(right).first(count));
        i+=count;
    }
    const auto frame=capture.forWindow(0,samples);
    expect(bool(frame),"complete window missing");
    if (!frame) return;
    expect(!capture.forWindow(3,samples),"stale origin accepted");
    const auto result=adiview::measureFrozenPhrase(*frame);
    const auto summary=adiview::summarizePhrase(result);
    expect(summary.burstCount==2,"two stationary pulses");
    expect(summary.gapCount==1 && summary.shortestGapMs>590 && summary.shortestGapMs<605,"quiet interval duration");
    expect(std::abs(summary.loudest50Db+6.0206)<.0001,"stationary level");
    if (result.bursts.size()==2)
        expect(std::abs(result.bursts[1].loudest50Db+18.0618)<.0001,"second pulse level");
    std::array<float,20> quiet{};
    capture.append(rate,seconds,samples,samples,quiet);
    expect(capture.forWindow(0,samples)==frame,"held completed range changed on an incoming cycle");
    capture.reset();
    expect(!capture.forWindow(0,samples) && frame->cells[200].minimum==.5f,"held data changed during reset");
    adiview::AnalysisEngine engine;
    if (!engine.prepare(rate)) {expect(false,"real analyzer preparation");return;}
    adiview::ScopeSettings request;
    request.seconds=seconds;request.phrase=true;request.completeWindow=true;request.channel=adiview::ScopeChannel::Stereo;
    if (!engine.setScope(request)) {expect(false,"real scope configuration");return;}
    engine.setDemand(adiview::Scope);
    left.fill(.375f);right.fill(.125f);
    for (int i=0;i<samples+509;i+=509) {
        auto count=static_cast<std::size_t>(std::min(509,samples+509-i));
        engine.process(std::span(left).first(count),std::span(right).first(count),-950+i,11);
    }
    engine.publish();
    const auto published=engine.snapshot();
    expect(bool(published->phraseFrame),"real sweep and phrase window disagree");
    if (published->phraseFrame) {
        const auto first=published->scope.front().firstSample,last=published->scope.back().lastSample;
        expect(first==-950 && std::abs(last+1-first-samples)<=1,"seeked scope sample span");
        const auto reading=adiview::summarizePhrase(adiview::measureFrozenPhrase(*published->phraseFrame));
        expect(reading.burstCount==1 && std::abs(reading.loudest50Db+12.0412f)<.0002 && reading.gapCount==0,
               "stereo phrase reports mid energy");
    }
    engine.process(left,right,1510000,12);engine.publish();
    expect(!engine.snapshot()->phraseFrame,"previous epoch leaked");
    engine.setDemand(0);
    expect(!engine.snapshot()->phraseFrame,"hidden scope kept a phrase frame");
    adiview::PhraseFrame opposite;opposite.millisecondsPerCell=1000.*seconds/opposite.count;
    expect(adiview::measureFrozenPhrase(opposite).bursts.empty(),"silence produced a burst");
    for (auto& cell:opposite.cells) cell={.25f,-.9f,.5f};
    const auto steady=adiview::measureFrozenPhrase(opposite);
    expect(steady.bursts.size()==1 && steady.gaps.empty(),"uniform audio must read as continuous");
    if (!steady.bursts.empty())
        expect(std::abs(steady.bursts[0].peakDb+.91515f)<.0002 && std::abs(steady.bursts[0].loudest50Db+12.0412f)<.0002,
               "independent waveform peak and phrase energy");
}
}
int main() {
    sparseWindow();
    for (int rate:{44100,48000,88200,96000,176400,192000,352800,384000,705600,768000}) {run(rate);shortWindow(rate);}
    std::cout<<checks-failures<<" passed "<<failures<<" failed\n";
    return failures ? 1 : 0;
}
