// SPDX-License-Identifier: AGPL-3.0-or-later
#include "../Source/BandAnalysis.h"
#include <cmath>
#include <iostream>
#include <limits>
#include <numbers>
#include <stdexcept>
#include <vector>

namespace {
using namespace adi::view;
void check(bool pass,const char* why) { if (!pass) throw std::runtime_error(why); }

void response(double rate,AnalysisBand band,double frequency) {
    const int samples=static_cast<int>(std::ceil(.1*rate));
    const auto t=std::tan(std::numbers::pi*frequency/rate);
    const auto power=[](double ratio){return 1./(1.+std::pow(ratio,4));};
    const double predicted=std::sqrt(
        (band.lowCut ? power(std::tan(std::numbers::pi*band.lowCut/rate)/t) : 1.) *
        (band.highCut ? power(t/std::tan(std::numbers::pi*band.highCut/rate)) : 1.));
    AnalysisBandFilter filter;
    filter.setup(band,rate);
    std::array<float,257> l{},r{},outL{},outR{};
    double energy{},original{};
    for (int pos=0;pos<samples;) {
        const auto n=std::min(static_cast<int>(l.size()),samples-pos);
        for (int i=0;i<n;++i) {
            l[i]=static_cast<float>(.8*std::sin(2.*std::numbers::pi*frequency*(pos+i)/rate)); r[i]=-l[i];
        }
        filter.render(std::span(l).first(n),std::span(r).first(n),std::span(outL).first(n),std::span(outR).first(n));
        for (int i=0;i<n;++i) {
            check(outL[i]==-outR[i],"Stereo polarity changed");
            if (pos+i>=samples/2) {energy+=double(outL[i])*outL[i];original+=double(l[i])*l[i];}
        }
        pos+=n;
    }
    check(std::abs(std::sqrt(energy/original)-predicted)<.0008,"Physical frequency moved");
}
void nonfinite(double rate) {
    constexpr std::size_t count=257;
    std::array<float,count> clean{},invalid{},right{},expectedL{},expectedR{},gotL{},gotR{};
    for (std::size_t i=0;i<count;++i) {
        clean[i]=invalid[i]=float(i%17)*.03125f;
        right[i]=float(int(i%13)-6)*.015625f;
    }
    clean[11]=clean[26]=0.f;
    invalid[11]=std::numeric_limits<float>::quiet_NaN();invalid[26]=std::numeric_limits<float>::infinity();
    AnalysisBandFilter expected,actual;
    for (const auto band:{AnalysisBand{170.,0.},AnalysisBand{0.,2300.},AnalysisBand{170.,2300.}}) {
        expected.setup(band,rate);actual.setup(band,rate);
        expected.render(clean,right,expectedL,expectedR);actual.render(invalid,right,gotL,gotR);
        check(expectedL==gotL && expectedR==gotR,"Non-finite sample poisoned a filter or the other source channel");
    }
}
void metersAndHistory(double rate) {
    const AnalysisBand band{150.,3500.};
    constexpr unsigned mask=adiview::Levels|adiview::MeterA|adiview::MeterC|adiview::MeterK|
        adiview::Loudness|adiview::LoudnessHistory|adiview::Spectrogram;
    BandRequests request{{band,mask}};
    BandAnalysis capture;
    capture.subscribe(&request);
    adiview::AnalysisEngine checked;
    check(checked.prepare(rate),"Measurement reference prepare");
    checked.setDemand(mask);
    AnalysisBandFilter filter;
    filter.setup(band,rate);
    std::array<float,509> l{},r{},sampleL{},sampleR{};
    const int length=static_cast<int>(rate*.45);
    for (int frame=0;frame<length;) {
        const auto n=std::min(int(l.size()),length-frame);
        for (int i=0;i<n;++i) {
            const double phase=2.*std::numbers::pi*(frame+i)/rate;
            l[i]=float(.48*std::sin(phase*60.)+.17*std::sin(phase*980.));
            r[i]=float(-.35*std::sin(phase*6800.)-.24*std::sin(phase*650.));
        }
        const auto a=std::span(l).first(n),b=std::span(r).first(n);
        auto outL=std::span(sampleL).first(n),outR=std::span(sampleR).first(n);
        capture.process(0,rate,frame,1,a,b);capture.process(77,rate,frame,1,a,b);
        filter.render(a,b,outL,outR);checked.process(outL,outR,frame,1);
        frame+=n;
    }
    capture.publish();checked.publish();
    const auto expected=checked.snapshot();
    check(!expected->loudnessHistory.empty() && !expected->spectrogram.empty(),"No reference measurement history");
    for (const auto id:{0u,77u}) {
        bool seen=false;
        capture.pictures(id,[&](const auto&,const auto& got){
            seen=true;
            check(got->peakDb==expected->peakDb && got->rmsDb==expected->rmsDb &&
                  got->weightedRmsDb==expected->weightedRmsDb && got->truePeakDb==expected->truePeakDb,
                  "Filtered level and weighting readings moved");
            check(got->momentaryLufs==expected->momentaryLufs && got->integratedLufs==expected->integratedLufs &&
                  got->shortTermLufs==expected->shortTermLufs && got->loudnessHistory.size()==expected->loudnessHistory.size(),
                  "Filtered loudness readings moved");
            for (std::size_t i=0;i<got->loudnessHistory.size();++i)
                check(got->loudnessHistory[i].endSample==expected->loudnessHistory[i].endSample &&
                      got->loudnessHistory[i].momentaryLufs==expected->loudnessHistory[i].momentaryLufs,"Filtered loudness point moved");
            if (id) check(got->spectrogram.empty(),"Unseen Send spectrogram ran");
            else {
                check(got->spectrogram.size()==expected->spectrogram.size(),"Filtered spectrogram publication moved");
                for (std::size_t i=0;i<got->spectrogram.size();++i)
                    check(got->spectrogram[i]->level==expected->spectrogram[i]->level &&
                          got->spectrogram[i]->endSample==expected->spectrogram[i]->endSample,"Filtered spectrogram pixels moved");
            }
        });
        check(seen,"Missing filtered measurement source");
    }
    request[band]=adiview::Spectrogram;capture.subscribe(&request);
    capture.pictures(77,[](const auto&,const auto&){check(false,"Unused remote analysis survived");});
    capture.process(77,rate,0,2,l,r);
    check(!capture.publish(),"Remote-only packet woke a local-only spectrogram");
}
void routes(double rate) {
    const AnalysisBand band {360.,4300.};
    const std::size_t n=12289;
    std::vector<float> l(n),r(n),filteredL(n),filteredR(n);
    for (std::size_t i=0;i<n;++i) {
        l[i]=static_cast<float>(.36*std::sin(2.*std::numbers::pi*780.*i/rate));
        r[i]=static_cast<float>(.67*std::cos(2.*std::numbers::pi*4400.*i/rate));
    }
    AnalysisBandFilter serial;
    serial.setup(band,rate);
    serial.render(l,r,filteredL,filteredR);
    constexpr auto mask=adiview::Spectrum|adiview::Phase|adiview::Waveform;
    adiview::AnalysisEngine independent;
    check(independent.prepare(rate),"Test rate refused");
    independent.setDemand(mask);
    independent.process(filteredL,filteredR,728,2);
    independent.publish();
    const auto wanted=independent.snapshot();
    BandRequests requests{{band,mask}};
    BandAnalysis rack;
    check(rack.empty() && !rack.publish(),"Inactive analysis did work");
    rack.subscribe(&requests);
    for (const auto id:{std::uint64_t(19),std::uint64_t(0)}) {
        for (std::size_t index=0;index<n;) {
            const auto count=std::min<std::size_t>(n-index,id ? 131 : 509);
            rack.process(id,rate,728+static_cast<std::int64_t>(index),2,std::span(l).subspan(index,count),std::span(r).subspan(index,count));
            index+=count;
        }
    }
    check(rack.publish() && !rack.publish(),"Worker published without another packet");
    for (const auto id:{std::uint64_t(0),std::uint64_t(19)}) {
        bool received=false;
        rack.pictures(id,[&](const auto& selected,const auto& got) {
            received=true;
            check(selected==band && got && got->sampleRate==rate && got->firstSample==wanted->firstSample && got->endSample==wanted->endSample,"Filtered layer clock");
            check(got->spectrumDb==wanted->spectrumDb && got->phase.size()==wanted->phase.size() && got->waveform.size()==wanted->waveform.size(),"Filtered display data");
            for (std::size_t j=0;j<wanted->phase.size();++j)
                check(got->phase[j].left==wanted->phase[j].left && got->phase[j].right==wanted->phase[j].right,"Different filtered phase point");
            for (std::size_t j=0;j<wanted->waveform.size();++j)
                check(got->waveform[j].envelope==wanted->waveform[j].envelope && got->waveform[j].bands==wanted->waveform[j].bands,"Different filtered waveform");
        });
        check(received,"Requested layer missing");
    }
    // A seek must reinitialise both the filters and the display, including
    // when the host seeks back to the same position in a new transport epoch.
    rack.process(0,rate,728,4,l,r); rack.publish();
    rack.pictures(0,[&](const auto&,const auto& got){check(got->spectrumDb==wanted->spectrumDb,"Seek inherited filter state");});
    rack.keepSources(std::map<std::uint64_t,int>{{0,0}});
    rack.pictures(19,[](const auto&,const auto&){check(false,"Removed Send still visible");});
    rack.subscribe(nullptr);
    check(rack.empty() && !rack.publish(),"Hidden filtered viewer still publishes");
}
}
int main() {
    try {
        for (const double hz:{44100.,48000.,88200.,96000.,176400.,192000.,352800.,384000.,705600.,768000.}) {
            for (const auto band:{AnalysisBand{20.,0.},AnalysisBand{0.,20000.},AnalysisBand{1000.,5000.},AnalysisBand{}})
                for (double tone:{200.,1000.,5000.}) response(hz,band,tone);
            routes(hz);
            nonfinite(hz);
            metersAndHistory(hz);
        }
    } catch (const std::exception& error) {std::cerr<<error.what()<<'\n';return 1;}
    std::cout<<"Analysis cutoff response, source alignment, discontinuity and inactive subscriptions passed at all ten rates\n";
}
