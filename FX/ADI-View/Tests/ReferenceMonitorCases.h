#pragma once

#include "../Source/ReferenceMonitor.h"
#include "FileAuditionCases.h"
#include <cmath>
#include <cstring>
#include <iostream>
#include <numbers>

namespace adi::view::tests
{
inline bool meterSoloAtRate(int hz)
{
    const int fade = std::max(1, static_cast<int>(std::lround(.005 * hz)));
    const int frames = fade + 257;
    Processor view(false);
    view.prepareToPlay(hz,frames);
    juce::MidiBuffer midi;
    juce::MemoryBlock before;
    view.getStateInformation(before);
    for (int channels : {1,2})
    {
        juce::AudioBuffer<float> input(channels,frames);
        juce::Random random(9211 + channels);
        for (int ch=0; ch<channels; ++ch)
            for (int i=0; i<input.getNumSamples(); ++i) input.setSample(ch,i,random.nextFloat()*.75f-.375f);
        juce::AudioBuffer<float> actual;
        for (auto solo : {MeterSolo::stereo,MeterSolo::left,MeterSolo::right,MeterSolo::mid,MeterSolo::side})
        {
            view.referenceMonitor.setMeterSolo(solo);
            actual.makeCopyOf(input);
            view.processBlock(actual,midi);
            for (int i=fade; i<input.getNumSamples(); ++i)
            {
                const float l=input.getSample(0,i), r=input.getSample(channels-1,i);
                const float fold=solo==MeterSolo::left ? l : solo==MeterSolo::right ? r :
                    static_cast<float>(.5*(double(l)+(solo==MeterSolo::side ? -r : r)));
                for (int ch=0; ch<channels; ++ch)
                    if(actual.getSample(ch,i)!=(solo==MeterSolo::stereo ? input.getSample(ch,i) : fold)) return false;
            }
        }
        view.setNonRealtime(true);
        actual.makeCopyOf(input);
        view.processBlock(actual,midi);
        for (int ch=0; ch<channels; ++ch)
            if(std::memcmp(actual.getReadPointer(ch),input.getReadPointer(ch),static_cast<size_t>(frames)*sizeof(float))!=0) return false;
        view.setNonRealtime(false);
    }
    view.referenceMonitor.setMeterSolo(MeterSolo::left);
    view.referenceMonitor.listenTo(1000,100);
    view.referenceMonitor.releaseListen();
    if (view.referenceMonitor.selection().meterSolo()!=MeterSolo::left) return false;
    juce::MemoryBlock after;
    view.getStateInformation(after);
    if (after!=before || !view.restoreState(after.getData(),static_cast<int>(after.getSize()))) return false;
    return view.referenceMonitor.selection().meterSolo()==MeterSolo::stereo;
}
inline bool meterFilterWarmAtRate(int hz)
{
    const int fade = std::max(1, static_cast<int>(std::lround(.005 * hz)));
    const int fadeBlocks = (fade + 256) / 257 + 1;
    const int engageBlock = fadeBlocks + 16;
    ReferenceMonitor armed, continuous;
    armed.prepare(hz);
    continuous.prepare(hz);
    juce::Random random(714);
    juce::AudioBuffer<float> source(2,257),passive,wet;
    for (int weight=1; weight<=3; ++weight) {
        armed.setMeterSolo(MeterSolo::stereo);
        armed.requestMeterWeights(1u << (weight-1));
        continuous.setMeterListen(MeterSolo::stereo,weight);
        for (int block=0; block<engageBlock+fadeBlocks+2; ++block) {
            for (int ch=0; ch<2; ++ch)
                for (int i=0;i<257;++i) source.setSample(ch,i,random.nextFloat()*.5f-.25f);
            passive.makeCopyOf(source);
            wet.makeCopyOf(source);
            if (block==engageBlock) armed.setMeterListen(MeterSolo::stereo,weight);
            auto chosen=armed.selection();
            armed.primeMeter(passive,false,chosen);
            armed.process(passive,false,chosen);
            chosen=continuous.selection();
            continuous.primeMeter(wet,false,chosen);
            continuous.process(wet,false,chosen);
            for (int ch=0;ch<2;++ch) {
                if (block>=fadeBlocks && block<engageBlock) {
                    if (std::memcmp(passive.getReadPointer(ch),source.getReadPointer(ch),257*sizeof(float))) return false;
                } else if (block>=engageBlock+fadeBlocks) {
                    for (int i=0; i<257; ++i)
                        if (std::abs(passive.getSample(ch,i)-wet.getSample(ch,i))>3.e-8f) return false;
                }
            }
        }
    }
    return true;
}
inline bool meterFilterAtRate(int hz)
{
    const int fade = std::max(1, static_cast<int>(std::lround(.005 * hz)));
    ReferenceMonitor monitor;
    juce::AudioBuffer<float> audio(2,257);
    for (int weight=0;weight<=3;++weight) {
        monitor.prepare(hz);
        monitor.setMeterListen(MeterSolo::side,weight);
        double inputPower=0.,outputPower=0.;
        const int stop=hz/8;
        for (int start=0;start<stop;start+=audio.getNumSamples()) {
            for(int i=0;i<audio.getNumSamples();++i) {
                const auto value=static_cast<float>(.25*std::sin(2.*std::numbers::pi*1000.*(start+i)/hz));
                audio.setSample(0,i,value);
                audio.setSample(1,i,-value);
                if (start>stop/2) inputPower+=double(value)*value;
            }
            monitor.process(audio,false);
            for(int i=0;i<audio.getNumSamples();++i) {
                const float value=audio.getSample(0,i);
                if (!std::isfinite(value)) return false;
                if (start+i>=fade && audio.getSample(1,i)!=value) return false;
                if (start>stop/2) outputPower+=double(value)*value;
            }
        }
        if(std::abs(std::sqrt(outputPower/inputPower)-.45)>.0015) return false;
        audio.clear();audio.setSample(0,0,.75f);audio.setSample(1,0,-.5f);
        monitor.process(audio,true);
        if(audio.getSample(0,0)!=.75f || audio.getSample(1,0)!=-.5f) return false;
    }
    return true;
}
inline bool monitorFileRouting(const juce::File& file,int hz)
{
    Processor view(false), stereoReference(false);
    view.prepareToPlay(hz,127);
    stereoReference.prepareToPlay(hz,127);
    view.fileAudition.configure(file.getFullPathName(),hz,{1088,1472},true,false);
    stereoReference.fileAudition.configure(file.getFullPathName(),hz,{1088,1472},true,false);
    if(!waitReady(view.fileAudition,hz) || !waitReady(stereoReference.fileAudition,hz))
    { std::cerr<<"Reference file did not buffer\n"; return false; }
    MonitorOptions selection;
    selection.mode=MonitorOptions::Mode::mono;
    view.referenceMonitor.configure(selection);
    juce::AudioBuffer<float> audio(2,hz/20);
    juce::MidiBuffer midi;
    auto fill=[&]
    {
        std::fill_n(audio.getWritePointer(0),audio.getNumSamples(),.375f);
        std::fill_n(audio.getWritePointer(1),audio.getNumSamples(),.125f);
    };
    juce::AudioBuffer<float> stereo;
    const auto renderBoth=[&]
    {
        fill();
        stereo.makeCopyOf(audio);
        view.processBlock(audio,midi);
        stereoReference.processBlock(stereo,midi);
    };
    renderBoth();
    for(int n=hz/25;n<audio.getNumSamples();++n)
    {
        // Use the actual decoded stereo samples. A quantized, resampled
        // antiphase file can retain a small common-mode component.
        const auto mono=static_cast<float>(.5*(double(stereo.getSample(0,n))+stereo.getSample(1,n)));
        if(audio.getSample(0,n)!=mono || audio.getSample(1,n)!=mono)
        { std::cerr<<"File mono fold mismatch at frame "<<n<<"\n"; return false; }
    }
    selection.mode=MonitorOptions::Mode::side;
    view.referenceMonitor.configure(selection);
    renderBoth();
    if(audio.getMagnitude(0,hz/25,audio.getNumSamples()-hz/25)<.45f)
    { std::cerr<<"File side output did not reach the fixture peak\n"; return false; }
    for(int n=hz/25;n<audio.getNumSamples();++n)
    {
        const auto side=static_cast<float>(.5*(double(stereo.getSample(0,n))-stereo.getSample(1,n)));
        if(audio.getSample(0,n)!=side || audio.getSample(1,n)!=-side)
        { std::cerr<<"File side polarity mismatch at frame "<<n<<"\n"; return false; }
    }
    // A separate file reader can already hold audio. A meter solo must read the
    // live track from the first frame, crossfading out the prior monitor mode.
    const int fade = std::max(1, static_cast<int>(std::lround(.005 * hz)));
    view.referenceMonitor.setMeterSolo(MeterSolo::side);
    fill();
    view.processBlock(audio,midi);
    for (int i=fade; i<audio.getNumSamples(); ++i)
        if (audio.getSample(0,i)!=.125f || audio.getSample(1,i)!=.125f) return false;
    view.referenceMonitor.setMeterSolo(MeterSolo::stereo);
    view.setNonRealtime(true);
    fill();
    view.processBlock(audio,midi);
    for(int n=0;n<audio.getNumSamples();++n)
        if(audio.getSample(0,n)!=.375f || audio.getSample(1,n)!=.125f)
        { std::cerr<<"Offline output failed to pass the main signal\n"; return false; }
    juce::MemoryBlock state;
    selection.mode=MonitorOptions::Mode::side;
    selection.band=true;
    view.referenceMonitor.configure(selection);
    view.referenceMonitor.listenTo(8000, SpectrumListen::defaultWidth);
    view.getStateInformation(state);
    view.referenceMonitor.readSelection(selection);
    if(selection.mode!=MonitorOptions::Mode::side || !selection.band)
    { std::cerr<<"Transient monitor choices were lost before restore\n"; return false; }
    if(!view.restoreState(state.getData(),static_cast<int>(state.getSize())))
    { std::cerr<<"Saved state rejected\n"; return false; }
    view.referenceMonitor.readSelection(selection);
    if (selection.mode!=MonitorOptions::Mode::stereo || selection.band) return false;
    view.setNonRealtime(false);
    fill();
    view.processBlock(audio,midi);
    for(int n=0;n<audio.getNumSamples();++n)
        if(audio.getSample(0,n)!=.375f || audio.getSample(1,n)!=.125f) return false;
    return true;
}
inline bool spectrumListenAtRate(int hz)
{
    ReferenceMonitor monitor;
    monitor.prepare(hz);
    const int samples = hz / 5;
    juce::AudioBuffer<float> audio(2, samples);
    const auto fill = [&](double frequency)
    {
        for (int n = 0; n < samples; ++n)
        {
            const auto signal = static_cast<float>(std::cos(2. * std::numbers::pi * frequency * n / hz));
            audio.setSample(0, n, signal);
            audio.setSample(1, n, -signal);
        }
    };
    const auto compare = [&](double expected, bool nyquist)
    {
        double sum = 0.;
        for (int n = samples / 2; n < samples; ++n)
        {
            const double output = audio.getSample(0,n);
            if (!std::isfinite(output) || audio.getSample(1,n) != -output) return false;
            sum += output * output;
        }
        return std::abs(std::sqrt((nyquist ? 1. : 2.) * sum / (samples - samples / 2)) - expected) < 2.e-5;
    };
    for (int width : {12, 33, 100, 200, 700})
    {
        constexpr int centre = 8000;
        monitor.listenTo(centre, width);
        fill(centre);
        monitor.process(audio, false);
        if (!compare(1., false)) return false;
        fill(hz * .5);
        monitor.process(audio, false);
        const double ratio = std::exp2(SpectrumListen::bandwidth(width) * .5);
        const double band = 2. * (centre * ratio - centre / ratio) / hz;
        const double normalizedCentre = 2. * centre / hz;
        const double nyquistGain = band / std::hypot(1. - normalizedCentre * normalizedCentre, band);
        if (!compare(nyquistGain, true)) return false;
    }
    MonitorOptions opts;
    opts.mode = MonitorOptions::Mode::mono;
    monitor.configure(opts);
    fill(8000.);
    monitor.process(audio,false);
    if (audio.getMagnitude(0, samples / 2, samples / 2) > 1.e-6f) return false;
    monitor.releaseListen();
    monitor.readSelection(opts);
    if (opts.mode != MonitorOptions::Mode::mono || opts.band) return false;
    fill(8000.);
    monitor.process(audio,false);
    if (audio.getMagnitude(0,samples / 2,samples / 2) != 0.f) return false;
    monitor.clearSelection();
    monitor.listenTo(1000, 4);
    fill(80.);
    juce::AudioBuffer<float> dry;
    dry.makeCopyOf(audio);
    monitor.process(audio,true);
    for (int ch=0; ch<2; ++ch)
        if (std::memcmp(audio.getReadPointer(ch), dry.getReadPointer(ch), static_cast<size_t>(samples)*sizeof(float))) return false;
    monitor.listenTo(9000, 1);
    monitor.process(audio,false);
    monitor.releaseListen();
    audio.makeCopyOf(dry);
    monitor.process(audio,false);
    const auto end = samples / 2;
    for (int ch=0; ch<2; ++ch)
        if (std::memcmp(audio.getReadPointer(ch, end), dry.getReadPointer(ch, end),
                        static_cast<size_t>(samples-end)*sizeof(float))) return false;
    return true;
}

inline bool monitorAtRate(int hz)
{
    ReferenceMonitor monitor;
    monitor.prepare(hz);
    MonitorOptions options;
    const int ramp=static_cast<int>(std::lround(.015*hz));
    juce::AudioBuffer<float> buffer(2,ramp+3);
    auto constants=[&](float l,float r)
    {
        std::fill_n(buffer.getWritePointer(0),buffer.getNumSamples(),l);
        std::fill_n(buffer.getWritePointer(1),buffer.getNumSamples(),r);
    };
    for(auto mode:{MonitorOptions::Mode::mono,MonitorOptions::Mode::side,MonitorOptions::Mode::stereo})
    {
        options.mode=mode;
        monitor.configure(options);
        constants(.75f,-.25f);
        monitor.process(buffer,false);
        const float l=mode==MonitorOptions::Mode::mono?.25f:mode==MonitorOptions::Mode::side?.5f:.75f;
        const float r=mode==MonitorOptions::Mode::mono?.25f:mode==MonitorOptions::Mode::side?-.5f:-.25f;
        for (int n=ramp-1;n<ramp+3;++n)
            if(buffer.getSample(0,n)!=l || buffer.getSample(1,n)!=r) return false;
        for(int n=1;n<ramp;++n)
            if(std::abs(buffer.getSample(0,n)-buffer.getSample(0,n-1))>1.f/ramp ||
               std::abs(buffer.getSample(1,n)-buffer.getSample(1,n-1))>1.f/ramp) return false;
        constants(.75f,-.25f);
        monitor.process(buffer,false);
        for(int n=0;n<buffer.getNumSamples();++n)
            if(buffer.getSample(0,n)!=l || buffer.getSample(1,n)!=r)return false;
    }
    options.band=true;
    const int period=hz/10, frames=2*period;
    for(int frequency:{500,2000,3150,5000,10000})
    {
        monitor.prepare(hz);
        monitor.configure(options);
        buffer.setSize(2,frames);
        for(int n=0;n<frames;++n)
        {
            const auto tone=static_cast<float>(std::sin(2.*std::numbers::pi*n*frequency/hz));
            buffer.setSample(0,n,tone);
            buffer.setSample(1,n,-tone);
        }
        monitor.process(buffer,false);
        const auto warp=[&](int f){return std::tan(std::numbers::pi*f/hz);};
        const double expected=1./std::sqrt((1.+std::pow(warp(2000)/warp(frequency),12.))*
                                           (1.+std::pow(warp(frequency)/warp(5000),12.)));
        double square=0.;
        for(int n=period;n<frames;++n)
        {
            const double x=buffer.getSample(0,n);
            square+=x*x;
            if(buffer.getSample(1,n)!=-x) return false;
        }
        if (std::abs(std::sqrt(2.*square/period)-expected)>2e-5) return false;
    }
    options.low=20;
    options.high=20000;
    monitor.configure(options);
    constants(.25f,-.5f);
    monitor.process(buffer,false);
    for(int n=0;n<frames;++n)
        if(!std::isfinite(buffer.getSample(0,n)) || !std::isfinite(buffer.getSample(1,n))) return false;
    constants(.25f,-.5f);
    monitor.process(buffer,true);
    for(int n=0;n<frames;++n)
        if(buffer.getSample(0,n)!=.25f || buffer.getSample(1,n)!=-.5f) return false;
    options.mode=MonitorOptions::Mode::side;
    options.band=false;
    monitor.configure(options);
    buffer.setSize(1,ramp+3);
    std::fill_n(buffer.getWritePointer(0),buffer.getNumSamples(),.25f);
    monitor.process(buffer,false);
    return buffer.getSample(0,ramp)==0.f;
}
}
