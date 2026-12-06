#pragma once
#include "../Analysis/ViewAnalysis.h"
#include "../Analysis/ScopeShapeAnchor.h"
#include "MusicalScopeClock.h"
#include <juce_data_structures/juce_data_structures.h>
#include <array>
#include <compare>
#include <set>

namespace adi::view {
enum class ScopeMix { layers, sum, difference };

struct ScopeAcquisition {
    inline static constexpr std::array windows {5,10,20,50,100,200,500,1000};
    inline static constexpr std::array thresholds {-75,-50,-25,0,25,50,75};
    inline static constexpr std::array periods {1,2,4,8,16,32};
    int windowMs=50;
    adiview::ScopeTrigger edge=adiview::ScopeTrigger::Free;
    int levelPercent=0;
    ScopeMix mix=ScopeMix::layers;
    ScopeDuration duration=ScopeDuration::fixed;
    bool grid=false;
    int milliHz=440000,cycles=1;
    std::optional<std::uint64_t> pitchSource=0; // An empty value selects the shown sum.
    adiview::PitchAlignment alignment=adiview::PitchAlignment::rising;
    auto operator<=>(const ScopeAcquisition&) const = default;

    bool ordinary() const noexcept { return duration==ScopeDuration::fixed && windowMs==50 && edge==adiview::ScopeTrigger::Free; }
    std::optional<MusicalCycle> period(const MusicalClock& transport,double rate) const noexcept {
        if (duration!=ScopeDuration::frequency) return MusicalCycle::from(transport,duration);
        if (!std::isfinite(rate) || rate<=0. || milliHz<1000 || milliHz>20000000 ||
            std::find(periods.begin(),periods.end(),cycles)==periods.end()) return {};
        const double samples=rate*(1000.*cycles)/milliHz;
        if (samples<2.) return {};
        return MusicalCycle{samples,0.};
    }

    adiview::ScopeSettings settings(adiview::ScopeChannel channel,double musicalSeconds=0.) const noexcept {
        adiview::ScopeSettings result;
        result.seconds=duration==ScopeDuration::fixed ? windowMs/1000. : musicalSeconds;
        result.clockEdges=grid;
        result.completeWindow=true;
        result.phrase=duration==ScopeDuration::bar || duration==ScopeDuration::twoBars || duration==ScopeDuration::fourBars;
        result.trigger=grid ? adiview::ScopeTrigger::Rising : edge;
        result.channel=channel;
        result.threshold=grid ? .5f : static_cast<float>(levelPercent)*.01f;
        return result;
    }
    static ScopeAcquisition read(const juce::ValueTree& pane) {
        ScopeAcquisition result;
        const int ms=pane.getProperty("scopeWindowMs",50);
        if (std::find(windows.begin(),windows.end(),ms)!=windows.end()) result.windowMs=ms;
        const int unit=pane.getProperty("scopeDuration",0);
        if (unit>=1 && unit<=static_cast<int>(ScopeDuration::spectral)) {
            result.duration=static_cast<ScopeDuration>(unit); result.windowMs=50;
        }
        if (result.duration==ScopeDuration::frequency) {
            const int tune=pane.getProperty("scopeMilliHz",440000);
            if (tune>=1000 && tune<=20000000) result.milliHz=tune;
        }
        if (detectsAudioPitch(result.duration)) {
            const auto source=pane["scopePitchSource"].toString();
            if (source=="sum") result.pitchSource.reset();
            else result.pitchSource=static_cast<std::uint64_t>(source.getHexValue64());
        }
        if (result.duration==ScopeDuration::frequency || result.duration==ScopeDuration::midi || detectsAudioPitch(result.duration)) {
            const int count=pane.getProperty("scopeCycles",1);
            if (std::find(periods.begin(),periods.end(),count)!=periods.end()) result.cycles=count;
        }
        const int edgeId=pane.getProperty("scopeTrigger",0);
        result.grid=edgeId==3 && result.duration!=ScopeDuration::fixed;
        if (result.grid && detectsAudioPitch(result.duration)) {
            const int alignment=pane.getProperty("scopePitchAlignment",int(adiview::PitchAlignment::rising));
            if (alignment>=0 && alignment<=int(adiview::PitchAlignment::waveform))
                result.alignment=static_cast<adiview::PitchAlignment>(alignment);
        }
        if (edgeId==1 || edgeId==2) {
            result.edge=static_cast<adiview::ScopeTrigger>(edgeId);
            const int percent=pane.getProperty("scopeLevel",0);
            if (std::find(thresholds.begin(),thresholds.end(),percent)!=thresholds.end()) result.levelPercent=percent;
        }
        const auto display=pane["scopeDisplay"].toString();
        if (display=="Sum") result.mix=ScopeMix::sum;
        if (display=="Difference") result.mix=ScopeMix::difference;
        return result;
    }
};
using ScopeRequests=std::set<ScopeAcquisition>;
}
