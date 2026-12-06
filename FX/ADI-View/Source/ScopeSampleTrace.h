// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "ScopeWaveFile.h"
#include "ScopeWaveHistory.h"
#include <numbers>
#if defined(__SSE2__) || defined(_M_X64)
#include <emmintrin.h>
#endif

namespace adi::view {
enum class ScopeLine { Steps, Straight, Smooth, Cubic, Adaptive, Lanczos };

// Reused on the editor thread. A wide overview keeps the measured extrema;
// close views read the projected physical samples and their actual neighbours.
class ScopeSampleTrace {
public:
    bool read(const ScopeWaveLayer& layer,bool partner,ScopeAudioRange range,int width,ScopeLine form=ScopeLine::Smooth) {
        if (!layer.wave || range.empty() || range.first<layer.wave->begin() || range.end>layer.wave->end() ||
            range.end-range.first>std::clamp(width,2,16384)) return false;
        const auto begin=layer.wave->begin(),end=layer.wave->end();
        count=static_cast<int>(range.end-range.first);
        const bool circular=form==ScopeLine::Smooth || form==ScopeLine::Lanczos || form==ScopeLine::Cubic;
        const int margin=form==ScopeLine::Smooth ? 15 : form==ScopeLine::Lanczos ? 7 :
                         form==ScopeLine::Cubic || form==ScopeLine::Adaptive ? 2 : 0;
        const auto preceding=range.first-begin,remaining=end-range.end;
        // An intersample marker needs actual neighbours on both sides.
        // The line may wrap a period for presentation, while the peak estimate
        // must never infer an overshoot across a discontinuous capture edge.
        phasePosition=static_cast<int>((range.first%33+33)%33);
        peakBegin=static_cast<int>(std::max<std::int64_t>(0,15-preceding));
        peakEnd=count-1-static_cast<int>(std::max<std::int64_t>(0,14-remaining));
        const int leading=circular ? margin : static_cast<int>(std::min<std::int64_t>(margin,preceding));
        const int trailing=circular ? margin : static_cast<int>(std::min<std::int64_t>(margin,remaining));
        samples.resize(static_cast<std::size_t>(count+leading+trailing));
        initial=leading;
        const auto period=end-begin;
        auto relative=preceding-leading;
        if (relative<0) relative=(relative%period+period)%period;
        std::size_t used=0;
        while (used<samples.size()) {
            const auto size=std::min<std::int64_t>(period-relative,static_cast<std::int64_t>(samples.size()-used));
            if (!layer.wave->visit(begin+relative,begin+relative+size,[&](auto l,auto r) {
                auto destination=std::span(samples).subspan(used,l.size());
                const auto values=adiview::scopeProjection(l,r,layer.channel,partner,destination);
                if (values.data()!=destination.data()) {
                    for (std::size_t i=0;i<values.size();++i) destination[i]=static_cast<float>(adiview::finiteScopeValue(values[i]));
                }
                used+=l.size();
                return true;
            })) return false;
            relative=0;
        }
        return true;
    }
    // Call after a Smooth read so that both physical endpoints and their
    // surrounding samples are available. Two points inside each interval
    // locate signed reconstructed peaks independently of the drawn line.
    template<class Emit>
    void intersamplePeaks(double minimumExcess,Emit emit) const {
        if (count<2 || initial<15) return;
        if (minimumExcess>=0. && std::all_of(samples.begin(),samples.end(),[](float value){return value==0.f;})) return;
        // The fractional lookup uses hundredth-sample bins on a 33-sample
        // ring. Anchor its phase to the source time so panning a held trace
        // cannot move a mark or change its level.
        static constexpr auto phases=[] {
            std::array<std::array<int,2>,33> output{};
            for (int i=0;i<33;++i) {
                const auto index=[i](double fraction) {
                    return static_cast<int>((static_cast<float>(i+fraction)-static_cast<float>(i))*100.f);
                };
                output[static_cast<std::size_t>(i)]={index(.4),index(.6)};
            }
            return output;
        }();
#if defined(__SSE2__) || defined(_M_X64)
        const auto& pairedWeights=peakCoefficients();
#else
        const auto& filters=coefficients<16>();
#endif
        int position=(phasePosition+peakBegin)%33;
        const double scale=1./(count-1);
        for (int i=peakBegin;i<peakEnd;++i) {
            const auto& bins=phases[static_cast<std::size_t>(position)];
            if (++position==33) position=0;
            const int sample=initial+i;
            const float a=samples[sample],b=samples[sample+1];
            const auto* input=samples.data()+sample-15;
#if defined(__SSE2__) || defined(_M_X64)
            // One lane per fractional position retains each sum's tap order.
            const auto id=static_cast<std::size_t>(2*(bins[0]-39)+(bins[1]-59));
            const auto& weights=pairedWeights[id];
            __m128d sum=_mm_setzero_pd();
            for (std::size_t k=0;k<weights.size();++k)
                sum=_mm_add_pd(sum,_mm_mul_pd(_mm_set1_pd(input[k]),_mm_load_pd(weights[k].phases.data())));
            alignas(16) std::array<double,2> values;
            _mm_store_pd(values.data(),sum);
            const double first=values[0],second=values[1];
#else
            const auto& firstFilter=filters[static_cast<std::size_t>(bins[0])];
            const auto& secondFilter=filters[static_cast<std::size_t>(bins[1])];
            double first=0.,second=0.;
            for (std::size_t k=0;k<firstFilter.size();++k) {
                first+=double(input[k])*firstFilter[k];
                second+=double(input[k])*secondFilter[k];
            }
#endif
            const double highest=std::max(std::abs(a),std::abs(b));
            const auto marker=[&](double value,double phase) {
                emit((i+phase)*scale,static_cast<float>(std::clamp(value,-double(std::numeric_limits<float>::max()),
                                                                         double(std::numeric_limits<float>::max()))));
            };
            if (first>=second) {
                if (first>highest+minimumExcess) marker(first,.4);
                if (second<-highest-minimumExcess) marker(second,.6);
            } else {
                if (first<-highest-minimumExcess) marker(first,.4);
                if (second>highest+minimumExcess) marker(second,.6);
            }
        }
    }
    template<class Emit>
    void visiblePeaks(const ScopeWaveLayer& layer,bool partner,ScopeAudioRange range,int width,
                      ScopeLine currentLine,double minimumExcess,Emit emit) {
        for (const auto& entry:peakCache) {
            if (entry.first==range.first && entry.end==range.end && entry.threshold==minimumExcess &&
                entry.channel==layer.channel && entry.partner==partner && entry.wave.lock()==layer.wave) {
                for (const auto& point:entry.points) emit(point.fraction,point.level);
                return;
            }
        }
        if (currentLine!=ScopeLine::Smooth && !read(layer,partner,range,width,ScopeLine::Smooth)) return;
        auto& entry=peakCache[nextPeakCache];
        nextPeakCache=(nextPeakCache+1)%peakCache.size();
        entry.wave=layer.wave;
        entry.first=range.first;
        entry.end=range.end;
        entry.channel=layer.channel;
        entry.partner=partner;
        entry.threshold=minimumExcess;
        entry.points.clear();
        intersamplePeaks(minimumExcess,[&](double fraction,float level) {
            entry.points.push_back({static_cast<float>(fraction),level});
            emit(fraction,level);
        });
    }
    std::optional<float> peakNear(const ScopeWaveLayer& layer,bool partner,ScopeAudioRange range,
                                  double fraction,double tolerance,double threshold) const {
        for (const auto& entry:peakCache) {
            if (entry.first!=range.first || entry.end!=range.end || entry.channel!=layer.channel ||
                entry.partner!=partner || entry.threshold!=threshold || entry.wave.lock()!=layer.wave) continue;
            std::optional<float> result;
            auto it=std::lower_bound(entry.points.begin(),entry.points.end(),fraction-tolerance,
                                     [](const auto& point,double value){return point.fraction<value;});
            for (;it!=entry.points.end() && it->fraction<=fraction+tolerance;++it) {
                if (!result || std::abs(it->level)>std::abs(*result)) result=it->level;
            }
            if (result) return result;
        }
        return {};
    }
    template<class Emit>
    void points(ScopeLine line,int width,Emit emit) const {
        if (count<1) return;
        emit(0.,samples[initial]);
        if (count==1) {emit(1.,samples[initial]);return;}
        const double scale=1./(count-1);
        const auto steps=line!=ScopeLine::Steps && line!=ScopeLine::Straight ? std::clamp(static_cast<int>(std::ceil(width*scale)),2,32) : 1;
        for (int i=0;i<count-1;++i) {
            const double x=(i+1)*scale;
            if (line==ScopeLine::Steps) emit(x,samples[initial+i]);
            for (int j=1;j<steps;++j) {
                const double fraction=double(j)/steps;
                emit((i+fraction)*scale,reconstruct(line,initial+i,fraction,j*100/steps));
            }
            emit(x,samples[initial+i+1]);
        }
    }
private:
#if defined(__SSE2__) || defined(_M_X64)
    struct alignas(16) PeakCoefficients { std::array<double,2> phases; };
    using PhaseTables=std::array<std::array<PeakCoefficients,31>,4>;
    static const PhaseTables& peakCoefficients() {
        // The float ring coordinates address phase 39 or 40 and 59 or 60.
        // All panes and callback specialisations share this read-only table.
        static const PhaseTables weights=[] {
            const auto& table=coefficients<16>();
            PhaseTables result;
            for (std::size_t p=0;p<result.size();++p)
                for (std::size_t k=0;k<result[p].size();++k)
                    result[p][k]={{table[39+p/2][k],table[59+p%2][k]}};
            return result;
        }();
        return weights;
    }
#endif
    template<int Radius>
    static const std::array<std::array<float,2*Radius-1>,100>& coefficients() {
        static const auto table=[] {
            std::array<std::array<float,2*Radius-1>,100> result{};
            result[0][Radius-1]=1.f;
            for (int p=1;p<100;++p) for (int k=1-Radius;k<Radius;++k) {
                const double x=k-double(p)/100;
                const double angle=std::numbers::pi*x;
                const double taper=Radius==8 ? std::sin(angle/Radius)/(angle/Radius) : .5+.5*std::cos(angle/Radius);
                result[p][k+Radius-1]=static_cast<float>(taper*std::sin(angle)/angle);
            }
            return result;
        }();
        return table;
    }
    template<int Radius>
    double filtered(int i,int phase) const {
        const auto* input=samples.data()+i-(Radius-1);
        const auto& filter=coefficients<Radius>()[phase];
        double result=0.;
        for (std::size_t k=0;k<filter.size();++k) result+=double(filter[k])*input[k];
        return result;
    }
    float reconstruct(ScopeLine form,int i,double t,int phase) const {
        double result;
        if (form==ScopeLine::Lanczos) result=filtered<8>(i,phase);
        else if (form==ScopeLine::Smooth) result=filtered<16>(i,phase);
        else {
            const double a=samples[std::max(0,i-1)],b=samples[i],c=samples[i+1];
            const double d=samples[std::min(i+2,static_cast<int>(samples.size())-1)];
            if (form==ScopeLine::Cubic) {
                result=b+.5*t*((c-a)+t*((2*a-5*b+4*c-d)+t*(3*(b-c)+d-a)));
            } else {
                const bool forward=std::abs(d-b)>std::abs(c-a);
                if (i==0) {
                    // At the start the two lower abscissas coincide.
                    const double start=forward ? c : b,next=forward ? d : c;
                    const double u=forward ? t-1. : t;
                    result=start+.5*(next-start)*u*u;
                } else {
                    const double start=forward ? b : a,middle=forward ? c : b,last=forward ? d : c;
                    const double u=forward ? t : t+1.;
                    result=start+(middle-start)*u+.5*(last-2*middle+start)*u*(u-1.);
                }
            }
        }
        return static_cast<float>(std::clamp(result,-double(std::numeric_limits<float>::max()),double(std::numeric_limits<float>::max())));
    }
    struct PeakPoint {float fraction{},level{};};
    struct PeakList {
        std::weak_ptr<const adiview::ScopeAudioWindow> wave;
        std::int64_t first{},end{};
        adiview::ScopeChannel channel=adiview::ScopeChannel::Stereo;
        bool partner{};
        double threshold{};
        std::vector<PeakPoint> points;
    };
    // Retain a few recently painted projections. A frozen view can repaint
    // through other panes without reconstructing the same peak markers.
    std::array<PeakList,8> peakCache;
    std::size_t nextPeakCache{};
    std::vector<float> samples;
    int initial{},count{},peakBegin{},peakEnd{},phasePosition{};
};
}
