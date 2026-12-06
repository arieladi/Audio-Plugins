#include "ReferenceMonitor.h"
#include <algorithm>
#include <bit>
#include <cmath>
#include <numbers>

namespace adi::view
{
ReferenceMonitor::ReferenceMonitor(bool receiver) : weights(receiver ? std::make_unique<FilterBank>() : nullptr) {}
void MonitorOptions::constrain() noexcept
{
    low = std::clamp(low,20,19801);
    high = std::clamp(high,static_cast<int>(std::ceil(low*1.01)),20000);
}
const char* MonitorOptions::name(Mode mode) noexcept
{
    switch (mode)
    {
        case Mode::mono: return "Mono";
        case Mode::side: return "Side";
        default: return "Stereo";
    }
}
void ReferenceMonitor::configure(MonitorOptions options) noexcept
{
    options.constrain();
    auto value=static_cast<std::uint64_t>(options.mode);
    if (options.band)
        value |= 4u | (static_cast<std::uint64_t>(options.low)<<3u) | (static_cast<std::uint64_t>(options.high)<<18u);
    publish(value, ~referenceMask);
}
void ReferenceMonitor::publish(std::uint64_t bits, std::uint64_t preserve) noexcept
{
    auto previous = desired.load(std::memory_order_relaxed);
    while (!desired.compare_exchange_weak(previous, (previous & preserve) | bits, std::memory_order_relaxed)) {}
}
void ReferenceMonitor::setMeterListen(MeterSolo channel,int weighting) noexcept
{
    const auto selection = static_cast<unsigned>(channel) + 5u * static_cast<unsigned>(std::clamp(weighting,-1,3)+1);
    publish(static_cast<std::uint64_t>(selection) << 59u, referenceMask | spectrumMask);
}
void ReferenceMonitor::listenTo(int centreHz, int widthStep) noexcept
{
    publish(static_cast<std::uint64_t>(SpectrumListen::selection(centreHz, widthStep)) << listenShift, ~spectrumMask);
}
void ReferenceMonitor::releaseListen() noexcept
{
    desired.fetch_and(~spectrumMask, std::memory_order_relaxed);
}
void ReferenceMonitor::clearSelection() noexcept
{
    desired.store(0, std::memory_order_relaxed);
}
void ReferenceMonitor::readSelection(MonitorOptions& options) const noexcept
{
    const auto value=desired.load(std::memory_order_relaxed);
    options.mode=static_cast<MonitorOptions::Mode>(value&3u);
    options.band=(value&4u)!=0;
}
void ReferenceMonitor::Ramp::to(double destination,int duration) noexcept
{
    if (target==destination) return;
    target=destination;
    left=duration;
    increment=(target-value)/duration;
}
double ReferenceMonitor::Ramp::next() noexcept
{
    if (left>0) value=--left==0 ? target : value+increment;
    return value;
}
double ReferenceMonitor::Section::apply(double input,int channel,bool highpass) noexcept
{
    const double v3=input-ic2[channel];
    const double v1=a1*ic1[channel]+a2*v3;
    const double v2=ic2[channel]+a2*ic1[channel]+a3*v3;
    ic1[channel]=2.*v1-ic1[channel];
    ic2[channel]=2.*v2-ic2[channel];
    return highpass ? input-damping*v1-v2 : v2;
}
void ReferenceMonitor::resetAudio() noexcept
{
    listen.reset();
    same={1,1,0,0};
    cross={};
    wet={};
    used=0;
    bandBusy=false;
    countdown=0;
}
void ReferenceMonitor::prepare(double newRate) noexcept
{
    releaseListen();
    setMeterSolo(MeterSolo::stereo);
    rate=newRate;
    warmWeights=0;
    previousAudition=-1;
    drainSamples={};
    if (weights) for (std::size_t i=0; i<weights->filter.size(); ++i) {
        const bool prepared=weights->filter[i].prepare(rate,static_cast<MeterFilter::Weighting>(i),MeterFilter::Purpose::Audition);
        if (prepared && i>0) weights->warmup[i-1].prepare(weights->filter[i],i==1 ? 4 : 2);
    }
    resetAudio();
}
void ReferenceMonitor::tuneEdge(int index,double dest) noexcept
{
    if (goal[index]==dest) return;
    goal[index]=dest;
    steps[index]=std::max(1,static_cast<int>(std::ceil(rate*.02/32.)));
    ratio[index]=std::pow(dest/edge[index],1./steps[index]);
    countdown=0;
}
void ReferenceMonitor::updateFilters() noexcept
{
    for(int side=0;side<2;++side)
    {
        const double g=std::tan(std::numbers::pi*edge[side]/rate);
        for(int n=0;n<3;++n)
        {
            auto& stage=section[static_cast<size_t>(3*side+n)];
            stage.a1=1./(1.+g*(g+stage.damping));
            stage.a2=g*stage.a1;
            stage.a3=g*stage.a2;
        }
    }
}
void ReferenceMonitor::update(std::uint64_t value) noexcept
{
    const int ramp=std::max(1,static_cast<int>(std::lround(.015*rate)));
    const auto mode=static_cast<MonitorOptions::Mode>(value&3u);
    same.to(mode==MonitorOptions::Mode::stereo?1.:.5,ramp);
    cross.to(mode==MonitorOptions::Mode::stereo?0.:mode==MonitorOptions::Mode::mono?.5:-.5,ramp);
    const bool band=(value&4u)!=0;
    wet.to(band?1.:0.,ramp);
    if (band)
    {
        const double ceiling=rate*.495;
        const double lo=std::min(static_cast<double>((value>>3u)&32767u),ceiling/1.01);
        const double hi=std::min(static_cast<double>((value>>18u)&32767u),ceiling);
        if (!bandBusy)
        {
            section={};
            for(int i=0;i<6;++i)
                section[static_cast<size_t>(i)].damping=2.*std::cos((2.*(i%3)+1.)*std::numbers::pi/12.);
            edge[0]=goal[0]=lo;
            edge[1]=goal[1]=hi;
            steps[0]=steps[1]=0;
            countdown=0;
            updateFilters();
            bandBusy=true;
        }
        else
        {
            tuneEdge(0,lo);
            tuneEdge(1,hi);
        }
    }
    used=value;
}
void ReferenceMonitor::process(juce::AudioBuffer<float>& audio,bool offline,Selection chosen) noexcept
{
    const auto value=chosen.bits;
    const bool referenceBusy = used != 0 || same.left || cross.left || wet.left;
    if (value == 0 && !referenceBusy && !listen.active()) return;
    if (offline || rate<1000 || !std::isfinite(rate))
    {
        resetAudio();
        return;
    }
    if (audio.getNumChannels()==0) return;
    const auto reference = value & referenceMask;
    const auto solo = chosen.meterSolo();
    if (chosen.filterListen() >= 0)
    {
        if (referenceBusy) resetAudio();
        filterMeter(audio, chosen.filterListen(), solo);
    }
    else if (solo != MeterSolo::stereo)
    {
        // Always listen to this track. Mid and Side both go to both speakers.
        if (referenceBusy) resetAudio();
        if (audio.getNumChannels() == 1)
        {
            if (solo == MeterSolo::side) audio.clear();
        }
        else
        {
            auto* left = audio.getWritePointer(0);
            auto* right = audio.getWritePointer(1);
            const int frames = audio.getNumSamples();
            if (solo == MeterSolo::left) juce::FloatVectorOperations::copy(right, left, frames);
            else if (solo == MeterSolo::right) juce::FloatVectorOperations::copy(left, right, frames);
            else
            {
                if (solo == MeterSolo::mid)
                    for (int i = 0; i < frames; ++i) left[i] = static_cast<float>(.5 * (double(left[i]) + right[i]));
                else
                    for (int i = 0; i < frames; ++i) left[i] = static_cast<float>(.5 * (double(left[i]) - right[i]));
                juce::FloatVectorOperations::copy(right, left, frames);
            }
        }
    }
    const auto audition = static_cast<std::uint32_t>((value & spectrumMask) >> listenShift);
    const bool sweepActive = audition != 0 || listen.active();
    if (chosen.localListen() && !sweepActive) return;
    juce::ScopedNoDenormals noDenormals;
    if (!chosen.localListen() && (reference != 0 || referenceBusy)) processReference(audio, reference);
    if (sweepActive)
        listen.process(audio.getWritePointer(0), audio.getNumChannels() > 1 ? audio.getWritePointer(1) : nullptr,
                       audio.getNumSamples(), rate, audition);
}
void ReferenceMonitor::primeMeter(const juce::AudioBuffer<float>& audio,bool offline,Selection selected) noexcept
{
    // Only visible, non-flat local meters retain listening history. This lets
    // a listening switch open onto the current signal, including its filter tails.
    unsigned requested = visibleWeights.load(std::memory_order_relaxed);
    const int audible=selected.filterListen();
    if (!requested && audible<0 && !warmWeights && previousAudition<0) return;
    if (audible>0) requested |= 1u << (audible-1);
    if (offline || !(rate>2000.)) { warmWeights=0; previousAudition=-1; return; }
    const unsigned newlyVisible = requested & ~warmWeights;
    const unsigned retired = warmWeights & ~requested;
    int carried = -1;
    const auto carry=[&](int from,int to) {
        weights->history[static_cast<std::size_t>(to)]=weights->history[static_cast<std::size_t>(from)];
        drainSamples[static_cast<std::size_t>(to)]=2;
        carried=to;
    };
    if (audible>=0 && previousAudition>=0 && audible!=previousAudition)
        carry(previousAudition,audible);
    else if (std::has_single_bit(newlyVisible) && std::has_single_bit(retired))
        carry(static_cast<int>(std::countr_zero(retired))+1,static_cast<int>(std::countr_zero(newlyVisible))+1);
    else if (audible==0 && previousAudition<0) {weights->history[0]={}; drainSamples[0]=0;}
    previousAudition=audible;
    warmWeights=requested;
    const unsigned priming = audible>0 ? requested & ~(1u << (audible-1)) : requested;
    if (!priming && !newlyVisible) return;
    juce::ScopedNoDenormals noDenormals;
    for (unsigned i=0; i<3; ++i) {
        const unsigned bit=1u<<i;
        auto& states=weights->history[i+1];
        if ((newlyVisible & bit) && carried!=static_cast<int>(i+1)) {states={}; drainSamples[i+1]=0;}
        if (!(priming & bit)) continue;
        const auto& filter=weights->filter[i+1];
        for (int ch=0; ch<std::min(2,audio.getNumChannels()); ++ch) {
            const auto* source=audio.getReadPointer(ch);
            auto& state=states[static_cast<std::size_t>(ch)];
            int n=0;
            for (;n<std::min(audio.getNumSamples(),drainSamples[i+1]);++n)
                (void)filter.processTransition(std::isfinite(source[n]) ? double(source[n]) : 0.,state);
            weights->warmup[i].advance(filter,state,source+n,audio.getNumSamples()-n);
        }
        drainSamples[i+1]=std::max(0,drainSamples[i+1]-audio.getNumSamples());
    }
}
void ReferenceMonitor::filterMeter(juce::AudioBuffer<float>& audio,int weighting,MeterSolo channel) noexcept
{
    const auto index=static_cast<std::size_t>(weighting);
    if (weighting>0 && (warmWeights & (1u << (weighting-1)))==0u) {
        weights->history[index]={};
        warmWeights |= 1u << (weighting-1);
    }
    juce::ScopedNoDenormals noDenormals;
    const auto& filter=weights->filter[static_cast<std::size_t>(weighting)];
    auto* left=audio.getWritePointer(0);
    auto* right=audio.getNumChannels()>1 ? audio.getWritePointer(1) : nullptr;
    // Keep both histories warm so changing channels retains the correct tails.
    const auto range = [&]<bool draining>(int start,int end) {
      const auto apply=[&](float input,std::size_t stream) {
          const double sample=std::isfinite(input) ? double(input) : 0.;
          auto& state=weights->history[index][stream];
          if constexpr (draining) return .45 * filter.processTransition(sample,state);
          else return .45 * filter.process(sample,state);
      };
      for (int i=start; i<end; ++i) {
        const double l=apply(left[i],0);
        const double r=right ? apply(right[i],1) : l;
        if (channel==MeterSolo::stereo) {
            left[i]=static_cast<float>(l);
            if (right) right[i]=static_cast<float>(r);
        } else {
            const double solo=channel==MeterSolo::left ? l : channel==MeterSolo::right ? r :
                              channel==MeterSolo::mid ? .5*(l+r) : .5*(l-r);
            left[i]=static_cast<float>(solo);
            if (right) right[i]=static_cast<float>(solo);
        }
      }
    };
    const int drain=std::min(drainSamples[index],audio.getNumSamples());
    if (drain) { range.operator()<true>(0,drain); drainSamples[index]-=drain; }
    range.operator()<false>(drain,audio.getNumSamples());
}
void ReferenceMonitor::processReference(juce::AudioBuffer<float>& audio, std::uint64_t value) noexcept
{
    if (used!=value) update(value);
    float* left=audio.getWritePointer(0);
    float* right=audio.getNumChannels()>1 ? audio.getWritePointer(1) : nullptr;
    if (!bandBusy && !same.left && !cross.left)
    {
        const bool side=static_cast<MonitorOptions::Mode>(used&3u)==MonitorOptions::Mode::side;
        if (!right)
        {
            if (side) audio.clear(0,0,audio.getNumSamples());
            return;
        }
        if (!used) return;
        for (int i=0;i<audio.getNumSamples();++i)
        {
            const double l=left[i], r=right[i];
            const auto sample=static_cast<float>(.5*(side ? l-r : l+r));
            left[i]=sample;
            right[i]=side ? -sample : sample;
        }
        return;
    }
    for(int i=0;i<audio.getNumSamples();++i)
    {
        const double direct=same.next(), other=cross.next();
        const double l=left[i], r=right ? right[i] : l;
        double first=direct*l+other*r, second=direct*r+other*l;
        if (bandBusy)
        {
            const double mix=wet.next();
            if (mix==0. && !wet.left) bandBusy=false;
            else
            {
                if (steps[0] || steps[1])
                {
                    if (countdown==0)
                    {
                        for(int side=0;side<2;++side)
                            if(steps[side]) edge[side]=--steps[side]==0 ? goal[side] : edge[side]*ratio[side];
                        updateFilters();
                        countdown=32;
                    }
                    --countdown;
                }
                double filtered[]={std::isfinite(first)?first:0.,std::isfinite(second)?second:0.};
                const int channels=right?2:1;
                for(int stage=0;stage<6;++stage)
                    for(int ch=0;ch<channels;++ch)
                        filtered[ch]=section[static_cast<size_t>(stage)].apply(filtered[ch],ch,stage<3);
                first+=mix*(filtered[0]-first);
                if (right)second+=mix*(filtered[1]-second);
            }
        }
        left[i]=static_cast<float>(first);
        if(right)right[i]=static_cast<float>(second);
        if (!used && !same.left && !cross.left && !bandBusy) return;
    }
}
}
