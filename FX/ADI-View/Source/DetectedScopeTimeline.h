// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "../Analysis/ScopePitchInput.h"
#include "../Analysis/SpectralScopePitch.h"
#include <memory>
#include "../Analysis/ScopeChannel.h"
#include "MusicalScopeClock.h"
#include "SendRing.h"
#include <deque>

namespace adi::view {
template<class Detector>
class SourcePitchTimeline {
    template<class> friend class SourcePitchTimeline;
    struct Change {
        std::int64_t from{};
        adiview::TrackedScopePitch pitch;
    };
public:
    void clear() { configured=false; changes.clear(); }
    void matchWaveform(bool enabled) { detector.matchWaveform(enabled); }
    void prepare(adiview::ScopeChannel channel,std::int64_t first,std::int64_t earliest,std::uint64_t epoch,double rate) {
        if (!configured || epoch!=sourceEpoch || expected!=first || sampleRate!=rate || channel!=lastChannel) {
            detector.reset(rate,first);
            changes.clear();
            configured=true; sourceEpoch=epoch; sampleRate=rate; lastChannel=channel;
        }
        while (changes.size()>1 && changes[1].from<=earliest) changes.pop_front();
    }
    void consume(std::span<const float> input,std::int64_t first,double rate) {
        detector.visit(input,first,rate,observe(first));
        expected=first+static_cast<std::int64_t>(input.size());
    }
    template<class Other>
    void consumeWith(SourcePitchTimeline<Other>& other,std::span<const float> input,std::int64_t first,double rate) {
        detector.visitAlongside(other.detector,input,first,rate,observe(first),other.observe(first));
        expected=other.expected=first+static_cast<std::int64_t>(input.size());
    }
    double hertz() const noexcept { return changes.empty()?0.:changes.back().pitch.hertz; }
    template<class Visitor>
    void visit(std::int64_t first,std::int64_t end,int periods,adiview::PitchAlignment alignment,Visitor&& visitor) const {
        if (changes.empty() || first>=end) return;
        auto it=std::upper_bound(changes.begin(),changes.end(),first,
            [](auto at,const Change& point){return at<point.from;});
        if (it!=changes.begin()) --it;
        for (;it!=changes.end() && it->from<end;++it) {
            const auto next=std::next(it);
            const auto begin=std::max(first,it->from);
            const auto stop=next==changes.end()?end:std::min(end,next->from);
            if (stop>begin && it->pitch.hertz>0.) {
                const double origin=alignment==adiview::PitchAlignment::rising ? it->pitch.origin :
                    alignment==adiview::PitchAlignment::waveform ? it->pitch.shapeOrigin : 0.;
                const MusicalCycle cycle{sampleRate*periods/it->pitch.hertz,origin};
                visitor(begin,stop,cycle,it->pitch.generation);
            }
        }
    }
private:
    auto observe(std::int64_t first) {
        return [this,first](std::size_t begin,std::size_t,const auto& pitch) {
            if (changes.empty() || changes.back().pitch.generation!=pitch.generation ||
                changes.back().pitch.origin!=pitch.origin || changes.back().pitch.shapeOrigin!=pitch.shapeOrigin)
                changes.push_back({first+static_cast<std::int64_t>(begin),pitch});
        };
    }
    Detector detector;
    std::deque<Change> changes;
    bool configured{};
    std::uint64_t sourceEpoch{};
    double sampleRate{};
    adiview::ScopeChannel lastChannel{};
    std::int64_t expected{};
};

// A source can drive both detector modes. Keep each estimator, FFT plan and
// history only as long as at least one visible pane subscribes to its mode.
class DetectedScopeTimeline {
    using TimeDomain=SourcePitchTimeline<adiview::ScopePitchInput>;
    using Spectral=SourcePitchTimeline<adiview::TunedScopePitchInput<adiview::SpectralScopePitch>>;
    std::unique_ptr<TimeDomain> timeDomain;
    std::unique_ptr<Spectral> spectral;
public:
    std::optional<std::uint64_t> live;
    struct Subscription { bool enabled{},waveform{}; };
    void subscribe(Subscription time,Subscription spectrum) {
        if (!time.enabled) timeDomain.reset();
        else if (!timeDomain) timeDomain=std::make_unique<TimeDomain>();
        if (!spectrum.enabled) spectral.reset();
        else if (!spectral) spectral=std::make_unique<Spectral>();
        if (timeDomain) timeDomain->matchWaveform(time.waveform);
        if (spectral) spectral->matchWaveform(spectrum.waveform);
    }
    void clear() {
        if (timeDomain) timeDomain->clear();
        if (spectral) spectral->clear();
    }
    std::array<std::optional<double>,2> frequencies() const noexcept {
        return {timeDomain ? std::optional(timeDomain->hertz()) : std::nullopt,
                spectral ? std::optional(spectral->hertz()) : std::nullopt};
    }
    double hertz(ScopeDuration mode) const noexcept {
        return mode==ScopeDuration::spectral ? (spectral ? spectral->hertz() : 0.)
                                             : (timeDomain ? timeDomain->hertz() : 0.);
    }
    void feed(AudioParts left,AudioParts right,adiview::ScopeChannel channel,std::int64_t first,
              std::int64_t earliest,std::uint64_t epoch,double rate) {
        if (!timeDomain && !spectral) return;
        if (timeDomain) timeDomain->prepare(channel,first,earliest,epoch,rate);
        if (spectral) spectral->prepare(channel,first,earliest,epoch,rate);
        const auto append=[&](std::span<const float> l,std::span<const float> r) {
            std::array<float,512> folded;
            while (!l.empty()) {
                const auto n=std::min(l.size(),folded.size());
                const auto projected=adiview::scopeProjection(l.first(n),r.empty()?r:r.first(n),channel,false,folded);
                if (timeDomain && spectral) timeDomain->consumeWith(*spectral,projected,first,rate);
                else if (timeDomain) timeDomain->consume(projected,first,rate);
                else if (spectral) spectral->consume(projected,first,rate);
                first+=static_cast<std::int64_t>(n);
                l=l.subspan(n);
                if (!r.empty()) r=r.subspan(n);
            }
        };
        append(left.first,right.first);
        append(left.second,right.second);
    }
    template<class Visitor>
    void visit(ScopeDuration mode,std::int64_t first,std::int64_t end,int periods,
               adiview::PitchAlignment alignment,Visitor&& visitor) const {
        if (mode==ScopeDuration::spectral) {
            if (spectral) spectral->visit(first,end,periods,alignment,visitor);
        } else if (timeDomain) timeDomain->visit(first,end,periods,alignment,visitor);
    }
};
}
