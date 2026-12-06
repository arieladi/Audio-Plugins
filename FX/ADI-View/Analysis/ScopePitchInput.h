// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "ScopePitch.h"
#include "ScopeShapeAnchor.h"
#include "upstream/adi/mix/filters/FlushDenormals.hpp"
#include "upstream/adi/dsp/biquad.hpp"
#include <cstdint>
#include <optional>

namespace adiview {
struct TrackedScopePitch {
    double hertz{};
    double origin{};   // fractional source sample of a rising crossing
    std::uint64_t generation{};
    double shapeOrigin{};
};

struct TimeDomainScopePitch {
    static constexpr std::size_t samples=1536;
    ScopePitch operator()(std::span<const float,samples> frame) const noexcept {
        return findScopePitch(frame);
    }
};

struct ScopePitchFilterSection {
    adi::dsp::Biquad c;
    double a{},b{};
    double next(double x) noexcept {
        const auto y=c.b0*x+a;
        a=c.b1*x+b-c.a1*y;
        b=c.b2*x-c.a2*y;
        return y;
    }
};

template<class Estimator>
class TunedScopePitchInput {
    template<class> friend class TunedScopePitchInput;
public:
    const TrackedScopePitch& current() const noexcept { return tracked; }
    void matchWaveform(bool enabled) noexcept {
        if (enabled && !shape) {
            shape.emplace();
            shapeHasOrigin=false;
        } else if (!enabled) shape.reset();
    }
    void reset(double newRate,std::int64_t first) noexcept {
        rate=newRate;
        filters[0]={adi::dsp::lowPass(rate,2500.,.541196100146197),0.,0.};
        filters[1]={adi::dsp::lowPass(rate,2500.,1.30656296487638),0.,0.};
        count=write=0; untilEstimate=window.size(); silenceHops=refinementHops=0;
        phase=lastFiltered=lastUnfiltered=0.; active={}; expected=first;
        tracked={0.,0.,tracked.generation+1};
        if (shape) shape->reset();
        shapeHasOrigin=false;
    }
    // Each observer receives the clock valid for [start,end). Recalibration
    // at a detector hop affects only following samples.
    template<class Observer>
    void visit(std::span<const float> signal,std::int64_t first,double sourceRate,Observer&& observe) {
        if (signal.empty() || !(sourceRate >= 8000. && sourceRate <= 768000.)) return;
        [[maybe_unused]] adi::mix::filters::FlushDenormals flush;
        if (rate!=sourceRate || first!=expected) reset(sourceRate,first);
        std::size_t start=0;
        resample(signal,[&](float filtered,float raw,std::size_t i,double fraction) {
            accept(filtered,raw,i,fraction,first,start,observe);
        });
        if (start<signal.size()) observe(start,signal.size(),tracked);
        expected=first+static_cast<std::int64_t>(signal.size());
    }

    template<class Other,class Observer,class OtherObserver>
    void visitAlongside(TunedScopePitchInput<Other>& other,std::span<const float> signal,
                        std::int64_t first,double sourceRate,Observer&& observe,OtherObserver&& observeOther) {
        if (signal.empty() || !(sourceRate>=8000. && sourceRate<=768000.)) return;
        if (rate!=sourceRate || first!=expected) reset(sourceRate,first);
        if (other.rate!=sourceRate || first!=other.expected) other.reset(sourceRate,first);
        // A pane opened later can have a different filter history or a different
        // resampling grid. Preserve both until the input states coincide.
        if (phase!=other.phase || lastFiltered!=other.lastFiltered || lastUnfiltered!=other.lastUnfiltered ||
            filters[0].a!=other.filters[0].a || filters[0].b!=other.filters[0].b ||
            filters[1].a!=other.filters[1].a || filters[1].b!=other.filters[1].b) {
            visit(signal,first,sourceRate,observe);
            other.visit(signal,first,sourceRate,observeOther);
            return;
        }
        [[maybe_unused]] adi::mix::filters::FlushDenormals flush;
        std::size_t start=0,otherStart=0;
        resample(signal,[&](float filtered,float raw,std::size_t i,double fraction) {
            accept(filtered,raw,i,fraction,first,start,observe);
            other.accept(filtered,raw,i,fraction,first,otherStart,observeOther);
        });
        other.filters=filters;
        other.phase=phase;
        other.lastFiltered=lastFiltered;
        other.lastUnfiltered=lastUnfiltered;
        if (start<signal.size()) observe(start,signal.size(),tracked);
        if (otherStart<signal.size()) observeOther(otherStart,signal.size(),other.tracked);
        expected=other.expected=first+static_cast<std::int64_t>(signal.size());
    }
private:
    template<class Sink>
    void resample(std::span<const float> signal,Sink&& emit) {
        for (std::size_t i=0;i<signal.size();++i) {
            const auto x=std::isfinite(signal[i]) ? std::clamp(double(signal[i]),-1.e12,1.e12) : 0.;
            const auto y=filters[1].next(filters[0].next(x));
            phase+=analysisRate;
            while (phase>=rate) {
                phase-=rate;
                const auto alpha=1.-phase/analysisRate;
                emit(static_cast<float>(std::lerp(lastFiltered,y,alpha)),
                     static_cast<float>(std::lerp(lastUnfiltered,x,alpha)),i,phase);
            }
            lastFiltered=y;
            lastUnfiltered=x;
        }
    }
    template<class Observer>
    void accept(float filtered,float raw,std::size_t i,double fraction,std::int64_t first,
                std::size_t& start,Observer& observe) {
        window[write]=filtered;
        rawWindow[write]=raw;
        write=(write+1)%window.size();
        count=std::min(window.size(),count+1);
        if (--untilEstimate!=0) return;
        untilEstimate=512;
        if (count!=window.size()) return;
        const auto until=i+1;
        observe(start,until,tracked);
        update(static_cast<double>(first)+static_cast<double>(i)-fraction/analysisRate);
        start=until;
    }
    static constexpr double analysisRate=12800.;
    std::array<ScopePitchFilterSection,2> filters{};
    Estimator estimator;
    std::array<float,Estimator::samples> window{},rawWindow{},active{};
    std::size_t write{},count{},untilEstimate=window.size();
    unsigned silenceHops{},refinementHops{};
    double pendingHz{};
    std::int64_t expected{};
    double rate{},phase{},lastFiltered{},lastUnfiltered{};
    TrackedScopePitch tracked{};
    std::optional<ScopeShapeAnchor> shape;
    bool shapeHasOrigin{};
    static double alignedOrigin(double previous,double candidate,double period) noexcept {
        const double cycles=std::round((candidate-previous)/period);
        const double error=candidate-std::fma(cycles,period,previous);
        return std::abs(error)>.008*period ? previous+error : previous;
    }
    void update(double lastPosition) noexcept {
        const auto remaining=window.size()-write;
        std::copy_n(window.begin()+static_cast<std::ptrdiff_t>(write),remaining,active.begin());
        std::copy_n(window.begin(),write,active.begin()+static_cast<std::ptrdiff_t>(remaining));
        // A loud ultrasonic tone may otherwise alias to a quiet, apparently
        // stable bass note after resampling. The filter already measures a
        // separate trace, so reject captures dominated by removed energy.
        double filteredPower=0.,rawPower=0.,filteredSum=0.,rawSum=0.;
        const double filteredBase=window[0],rawBase=rawWindow[0];
        for (std::size_t i=0;i<window.size();++i) {
            const double filtered=window[i]-filteredBase;
            const double raw=rawWindow[i]-rawBase;
            filteredPower+=filtered*filtered;
            rawPower+=raw*raw;
            filteredSum+=filtered;
            rawSum+=raw;
        }
        // Compare AC energy. A DC offset is preserved by the filter and
        // would otherwise allow a strong ultrasonic tone to alias as bass.
        filteredPower=std::max(0.,filteredPower-filteredSum*filteredSum/window.size());
        rawPower=std::max(0.,rawPower-rawSum*rawSum/window.size());
        const auto reading=filteredPower>=rawPower*1.e-5 ? estimator(active) : ScopePitch{};
        if (reading.frequencyHz<=0.) {
            refinementHops=0;
            // A phase discontinuity can reject several pitch estimates even
            // while the waveform remains loud. Keep its alignment template
            // until the input actually falls below the detector floor.
            if (shape && rawPower<=window.size()*1.e-10) shape->reset();
            if (tracked.hertz>0. && ++silenceHops>=2) {
                tracked={0.,0.,tracked.generation+1};
                shapeHasOrigin=false;
            }
            return;
        }
        silenceHops=0;

        // Convert the most recent rising crossing of the unfiltered trace to a
        // source-clock position, without adding the detector filter's group delay.
        const auto periodCells=analysisRate/reading.frequencyHz;
        const auto wholePeriods=std::max(1.,std::floor(double(rawWindow.size())/periodCells));
        const auto averaging=std::min(rawWindow.size(),static_cast<std::size_t>(std::llround(wholePeriods*periodCells)));
        double rawMean=0.;
        for (std::size_t i=0;i<averaging;++i)
            rawMean+=rawWindow[(write+rawWindow.size()-1-i)%rawWindow.size()];
        rawMean/=static_cast<double>(averaging);
        double origin=lastPosition;
        const auto crossingAge=[&](std::size_t age) {
            const auto index=(write+rawWindow.size()-1-age)%rawWindow.size();
            const double right=rawWindow[index]-rawMean;
            const double left=rawWindow[(index+rawWindow.size()-1)%rawWindow.size()]-rawMean;
            return left<=0. && right>0. ? static_cast<double>(age)+right/(right-left) : -1.;
        };
        double frequency=reading.frequencyHz;
        for (std::size_t age=0;age+1<rawWindow.size();++age) {
            auto recent=crossingAge(age);
            if (recent<0.) continue;
            // A strong overtone can give the same period two rising edges.
            // Follow the previously acquired edge while it is still present.
            if (tracked.hertz>0. && std::abs(frequency/tracked.hertz-1.)<.015) {
                const double period=rate/tracked.hertz;
                const auto distance=[&](double candidate) {
                    return std::abs(std::remainder((lastPosition-candidate*rate/analysisRate-tracked.origin)/period,1.));
                };
                auto error=distance(recent);
                if (error>.05) {
                    const auto bound=std::min(rawWindow.size()-2,age+static_cast<std::size_t>(std::ceil(periodCells*1.1)));
                    for (auto other=age+1;other<=bound && error>.008;++other) {
                        const auto candidate=crossingAge(other);
                        if (candidate<0.) continue;
                        const auto alternative=distance(candidate);
                        if (alternative<error) { recent=candidate; error=alternative; }
                    }
                }
            }
            origin=lastPosition-recent*rate/analysisRate;
            // Interpolation of a single YIN minimum can drift visibly on a
            // sustained note. Time two matching crossings many periods apart.
            const double periods=std::floor((double(rawWindow.size()-2)-recent)/periodCells);
            if (periods>=1.) {
                const double target=recent+periods*periodCells;
                const auto lo=static_cast<std::size_t>(std::max(0.,std::floor(target-.2*periodCells)));
                const auto hi=std::min(rawWindow.size()-2,static_cast<std::size_t>(std::ceil(target+.2*periodCells)));
                double best=0., distance=periodCells;
                for (auto i=lo;i<=hi;++i) {
                    const double candidate=crossingAge(i);
                    const double error=std::abs(candidate-target);
                    if (candidate>recent && error<distance) { best=candidate; distance=error; }
                }
                if (best>recent) {
                    const double refined=analysisRate*periods/(best-recent);
                    if (std::abs(refined/frequency-1.)<.006) frequency=std::clamp(refined,20.,1000.);
                }
            }
            break;
        }
        const bool samePitch=tracked.hertz>0. && std::abs(frequency/tracked.hertz-1.)<.003;
        const double period=rate/(samePitch?tracked.hertz:frequency);
        double shapeOrigin=origin;
        double measuredShapeOrigin=origin;
        if (shape) {
            const double cells=period*analysisRate/rate;
            const double edgeAge=(lastPosition-origin)*analysisRate/rate;
            if (edgeAge>=0. && edgeAge+cells+1.<rawWindow.size()) {
                const auto sampleAtAge=[&](double age) {
                    const auto whole=static_cast<std::size_t>(age);
                    const auto i=(write+rawWindow.size()-1-whole)%rawWindow.size();
                    return std::lerp(rawWindow[i],rawWindow[(i+rawWindow.size()-1)%rawWindow.size()],
                                     static_cast<float>(age-static_cast<double>(whole)));
                };
                shapeOrigin=origin+period*shape->locate(edgeAge,cells,sampleAtAge);
                measuredShapeOrigin=shapeOrigin;
                if (shapeHasOrigin && samePitch)
                    shapeOrigin=alignedOrigin(tracked.shapeOrigin,measuredShapeOrigin,period);
                shapeHasOrigin=true;
            }
        }
        if (samePitch) {
            // An onset can bias the first estimate while only part of its
            // window contains the note. Adopt a settled period once three
            // successive estimates agree. This preserves long sweeps during
            // small fluctuations and lets the displayed clock lose the bias.
            if (std::abs(frequency/tracked.hertz-1.)>1.e-5) {
                if (refinementHops>0 && std::abs(pendingHz/frequency-1.)<2.e-5) {
                    if (++refinementHops>=3) {
                        // The next clock uses a different period. Anchor it
                        // at the observed cycle, before folding to the old one.
                        tracked={frequency,origin,tracked.generation+1,shape ? measuredShapeOrigin : 0.};
                        refinementHops=0;
                        return;
                    }
                } else { pendingHz=frequency; refinementHops=1; }
            } else refinementHops=0;
            // Keep the sweep length and its multi-cycle grouping. Correct phase
            // drift against the incoming waveform without discarding a sweep
            // that spans several detector hops.
            tracked.origin=alignedOrigin(tracked.origin,origin,period);
            tracked.shapeOrigin=shape ? shapeOrigin : 0.;
            return;
        }
        refinementHops=0;
        tracked={frequency,origin,tracked.generation+1,shape ? shapeOrigin : 0.};
    }
};
using ScopePitchInput=TunedScopePitchInput<TimeDomainScopePitch>;
}
