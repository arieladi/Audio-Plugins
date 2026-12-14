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
void ReferenceMonitor::resetReferenceAudio() noexcept
{
    same={1,1,0,0};
    cross={};
    wet={};
    section={};
    edge[0]=edge[1]=0.;
    goal[0]=goal[1]=0.;
    ratio[0]=ratio[1]=0.;
    steps[0]=steps[1]=0;
    used=0;
    bandBusy=false;
    countdown=0;
}
void ReferenceMonitor::resetAudio() noexcept
{
    listen.reset();
    resetReferenceAudio();
    meterCurrent={};
    meterPrevious={};
    meterFadeLeft=0;
    meterFadeTotal=0;
    meterFromReference=false;
    warmWeights=0;
    previousAudition=-1;
    drainSamples={};
    if (weights) weights->history={};
}
void ReferenceMonitor::prepare(double newRate) noexcept
{
    clearSelection();
    rate=newRate;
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
    const int modeRamp=std::max(1,static_cast<int>(std::lround(.015*rate)));
    const int bandRamp=std::max(1,static_cast<int>(std::lround(.005*rate)));
    const auto mode=static_cast<MonitorOptions::Mode>(value&3u);
    same.to(mode==MonitorOptions::Mode::stereo?1.:.5,modeRamp);
    cross.to(mode==MonitorOptions::Mode::stereo?0.:mode==MonitorOptions::Mode::mono?.5:-.5,modeRamp);
    const bool band=(value&4u)!=0;
    wet.to(band?1.:0.,bandRamp);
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
unsigned ReferenceMonitor::touchedMeterWeights(Selection selected) const noexcept
{
    unsigned mask=0;
    if (meterCurrent.filter>0) mask |= 1u << (meterCurrent.filter-1);
    if (meterFadeLeft>0 && meterPrevious.filter>0) mask |= 1u << (meterPrevious.filter-1);
    const int audible=selected.filterListen();
    if (audible>0) mask |= 1u << (audible-1);
    return mask;
}
std::pair<double,double> ReferenceMonitor::foldMeter(double l,double r,bool stereoBus,MeterSolo solo) noexcept
{
    if (!stereoBus)
    {
        const double v = solo == MeterSolo::side ? 0. : l;
        return {v, v};
    }
    switch (solo)
    {
        case MeterSolo::left: return {l, l};
        case MeterSolo::right: return {r, r};
        case MeterSolo::mid: { const double m = .5 * (l + r); return {m, m}; }
        case MeterSolo::side: { const double s = .5 * (l - r); return {s, s}; }
        default: return {l, r};
    }
}
std::pair<double,double> ReferenceMonitor::stepMeterFilter(int filterIdx,double inL,double inR,bool stereoBus) noexcept
{
    if (!weights || filterIdx<0 || filterIdx>=static_cast<int>(weights->filter.size())) return {inL,inR};
    const auto index=static_cast<std::size_t>(filterIdx);
    if (filterIdx>0 && (warmWeights & (1u << (filterIdx-1)))==0u)
    {
        weights->history[index]={};
        drainSamples[index]=0;
        warmWeights |= 1u << (filterIdx-1);
    }
    const auto& filter=weights->filter[index];
    const bool draining=drainSamples[index]>0;
    if (draining) --drainSamples[index];
    const auto apply=[&](double sample,std::size_t stream) {
        const double safe=std::isfinite(sample) ? sample : 0.;
        auto& state=weights->history[index][stream];
        return .45 * (draining ? filter.processTransition(safe,state) : filter.process(safe,state));
    };
    const double l=apply(inL,0);
    const double r=stereoBus ? apply(inR,1) : l;
    return {l,r};
}
std::pair<double,double> ReferenceMonitor::stepReferenceSample(double inL,double inR,bool stereoBus) noexcept
{
    const double direct=same.next(), other=cross.next();
    double first=direct*inL+other*inR, second=direct*inR+other*inL;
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
            const int channels=stereoBus?2:1;
            for(int stage=0;stage<6;++stage)
                for(int ch=0;ch<channels;++ch)
                    filtered[ch]=section[static_cast<size_t>(stage)].apply(filtered[ch],ch,stage<3);
            first+=mix*(filtered[0]-first);
            if (stereoBus) second+=mix*(filtered[1]-second);
        }
    }
    return {first, stereoBus ? second : first};
}
void ReferenceMonitor::process(juce::AudioBuffer<float>& audio,bool offline,Selection chosen) noexcept
{
    const auto value=chosen.bits;
    const MeterState desiredMeter{chosen.meterSolo(),chosen.filterListen()};
    const bool referenceBusy = used != 0 || same.left || cross.left || wet.left || bandBusy;
    const bool meterBusy = meterCurrent.active() || meterFadeLeft > 0;
    if (value == 0 && !referenceBusy && !meterBusy && !listen.active()) return;
    if (offline || rate<1000 || !std::isfinite(rate))
    {
        resetAudio();
        return;
    }
    if (audio.getNumChannels()==0 || audio.getNumSamples()==0) return;
    const auto reference = value & referenceMask;
    const auto audition = static_cast<std::uint32_t>((value & spectrumMask) >> listenShift);
    const bool sweepActive = audition != 0 || listen.active();
    juce::ScopedNoDenormals noDenormals;

    if (!desiredMeter.active() && !meterBusy)
    {
        if (reference != 0 || referenceBusy) processReference(audio, reference);
    }
    else
    {
        const int frames=audio.getNumSamples();
        const bool stereoBus=audio.getNumChannels()>1;
        auto* left=audio.getWritePointer(0);
        auto* right=stereoBus ? audio.getWritePointer(1) : nullptr;
        const int fadeSamples=std::max(1,static_cast<int>(std::lround(.005*rate)));
        const unsigned touchedAtStart=touchedMeterWeights(chosen);
        const unsigned keepWarm=visibleWeights.load(std::memory_order_relaxed);
        for (int i=0;i<frames;++i)
        {
            if (meterFadeLeft==0 && desiredMeter!=meterCurrent)
            {
                const bool refActive=used!=0 || same.left || cross.left || wet.left || bandBusy;
                const bool wasReference=!meterCurrent.active() && (refActive || reference!=0);
                meterPrevious=meterCurrent;
                meterCurrent=desiredMeter;
                meterFadeTotal=fadeSamples;
                meterFadeLeft=fadeSamples;
                meterFromReference=wasReference;
                if (!meterCurrent.active() && used!=reference) update(reference);
            }
            const double inL=left[i];
            const double inR=stereoBus ? right[i] : inL;
            unsigned stepped=0;
            const auto runFilter=[&](int idx) {
                if (idx>0) stepped |= 1u << (idx-1);
                return stepMeterFilter(idx,inL,inR,stereoBus);
            };
            const auto runReference=[&](bool allowUpdate) -> std::pair<double,double> {
                const bool refActive=used!=0 || same.left || cross.left || wet.left || bandBusy;
                if (allowUpdate && used!=reference) update(reference);
                if (!refActive && (!allowUpdate || reference==0)) return {inL,inR};
                return stepReferenceSample(inL,inR,stereoBus);
            };
            std::pair<double,double> out{inL,inR};
            if (meterFadeLeft>0)
            {
                const double alpha=static_cast<double>(meterFadeTotal-meterFadeLeft+1)/static_cast<double>(meterFadeTotal);
                std::pair<double,double> prevOut, currOut;
                if (meterPrevious.filter>=0 && meterPrevious.filter==meterCurrent.filter)
                {
                    const auto filtered=runFilter(meterCurrent.filter);
                    prevOut=foldMeter(filtered.first,filtered.second,stereoBus,meterPrevious.solo);
                    currOut=foldMeter(filtered.first,filtered.second,stereoBus,meterCurrent.solo);
                }
                else
                {
                    if (meterPrevious.active())
                    {
                        const auto src=meterPrevious.filter>=0 ? runFilter(meterPrevious.filter) : std::pair<double,double>{inL,inR};
                        prevOut=foldMeter(src.first,src.second,stereoBus,meterPrevious.solo);
                    }
                    else prevOut=meterFromReference ? runReference(false) : std::pair<double,double>{inL,inR};

                    if (meterCurrent.active())
                    {
                        const auto src=meterCurrent.filter>=0 ? runFilter(meterCurrent.filter) : std::pair<double,double>{inL,inR};
                        currOut=foldMeter(src.first,src.second,stereoBus,meterCurrent.solo);
                    }
                    else currOut=runReference(true);
                }
                out={prevOut.first+alpha*(currOut.first-prevOut.first),
                     prevOut.second+alpha*(currOut.second-prevOut.second)};
                if (--meterFadeLeft==0)
                {
                    if (meterCurrent.active() && meterFromReference) resetReferenceAudio();
                    meterFromReference=false;
                }
            }
            else if (meterCurrent.active())
            {
                const auto src=meterCurrent.filter>=0 ? runFilter(meterCurrent.filter) : std::pair<double,double>{inL,inR};
                out=foldMeter(src.first,src.second,stereoBus,meterCurrent.solo);
            }
            else
            {
                out=runReference(true);
            }
            left[i]=static_cast<float>(out.first);
            if (right) right[i]=static_cast<float>(out.second);
            const unsigned unstepped=touchedAtStart & ~stepped;
            if (unstepped)
            {
                for (int f=1;f<=3;++f)
                {
                    const unsigned bit=1u<<(f-1);
                    if ((unstepped & bit) && ((keepWarm & bit) || desiredMeter.filter==f))
                        (void)stepMeterFilter(f,inL,inR,stereoBus);
                }
            }
        }
    }
    if (sweepActive)
        listen.process(audio.getWritePointer(0), audio.getNumChannels() > 1 ? audio.getWritePointer(1) : nullptr,
                       audio.getNumSamples(), rate, audition);
}
void ReferenceMonitor::primeMeter(const juce::AudioBuffer<float>& audio,bool offline,Selection selected) noexcept
{
    // Only visible, non-flat local meters retain listening history. This lets
    // a listening switch open onto the current signal, including its filter tails.
    unsigned requested = visibleWeights.load(std::memory_order_relaxed);
    const unsigned touched = touchedMeterWeights(selected);
    const int audible=selected.filterListen();
    if (!requested && !touched && audible<0 && !warmWeights && previousAudition<0) return;
    requested |= touched;
    if (offline || !(rate>2000.)) { warmWeights=0; previousAudition=-1; return; }
    const unsigned newlyVisible = requested & ~warmWeights;
    if (audible==0 && previousAudition<0 && weights) {weights->history[0]={}; drainSamples[0]=0;}
    previousAudition=audible;
    warmWeights=requested;
    const unsigned priming = requested & ~touched;
    if (!priming && !newlyVisible) return;
    if (!weights) return;
    juce::ScopedNoDenormals noDenormals;
    for (unsigned i=0; i<3; ++i) {
        const unsigned bit=1u<<i;
        auto& states=weights->history[i+1];
        if (newlyVisible & bit) {states={}; drainSamples[i+1]=0;}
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
        const auto out=stepReferenceSample(left[i],right ? right[i] : left[i],right!=nullptr);
        left[i]=static_cast<float>(out.first);
        if(right)right[i]=static_cast<float>(out.second);
        if (!used && !same.left && !cross.left && !bandBusy) return;
    }
}
}
