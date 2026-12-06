// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <compare>
#include <cstdint>
#include <numbers>
#include <span>
#if defined(_M_X64) || defined(__SSE2__)
#include <emmintrin.h>
#endif

namespace adi::view {

struct AnalysisBand {
    double lowCut {}, highCut {};
    auto operator<=>(const AnalysisBand&) const = default;
    bool enabled() const noexcept { return lowCut>0. || highCut>0.; }
};

// Filter only the copy consumed by a viewer. The original channels remain
// available for the audio output, other displays, and monitoring.
class AnalysisBandFilter {
    struct Section {
        double b0{}, b1{}, a1{}, a2{};
        std::array<double,2> z1{},z2{};

        void tune(double hz,double rate,bool highPass) {
            const auto k=std::tan(std::numbers::pi*std::clamp(hz,.001,.499*rate)/rate);
            const auto square=k*k;
            const auto damping=std::numbers::sqrt2*k;
            const auto norm=1./(1.+damping+square);
            b0=highPass ? norm : square*norm;
            b1=highPass ? -2.*b0 : 2.*b0;
            a1=2.*(square-1.)*norm;
            a2=(1.-damping+square)*norm;
        }
        double tick(double input,unsigned channel) {
            const auto output=b0*input+z1[channel];
            z1[channel]=(b1*input-a1*output)+z2[channel];
            z2[channel]=b0*input-a2*output;
            return output;
        }
        void clear() noexcept {z1={};z2={};}
        void flush() noexcept {
            for (unsigned ch=0;ch<2;++ch)
                if (std::abs(z1[ch])<1.e-28 && std::abs(z2[ch])<1.e-28) z1[ch]=z2[ch]=0.;
        }
    };
#if defined(_M_X64) || defined(__SSE2__)
    struct StereoSection {
        __m128d b0,b1,a1,a2,z1,z2;
        explicit StereoSection(const Section& stage) noexcept
            : b0(_mm_set1_pd(stage.b0)),b1(_mm_set1_pd(stage.b1)),
              a1(_mm_set1_pd(stage.a1)),a2(_mm_set1_pd(stage.a2)),
              z1(_mm_loadu_pd(stage.z1.data())),z2(_mm_loadu_pd(stage.z2.data())) {}
        __m128d tick(__m128d input) noexcept {
            const auto output=_mm_add_pd(_mm_mul_pd(b0,input),z1);
            z1=_mm_add_pd(_mm_sub_pd(_mm_mul_pd(b1,input),_mm_mul_pd(a1,output)),z2);
            z2=_mm_sub_pd(_mm_mul_pd(b0,input),_mm_mul_pd(a2,output));
            return output;
        }
        void save(Section& stage) const noexcept {
            _mm_storeu_pd(stage.z1.data(),z1);_mm_storeu_pd(stage.z2.data(),z2);
        }
    };
#endif
public:
    void setup(AnalysisBand next,double sampleRate) {
        if (next==band && rate==sampleRate) return;
        band=next;
        rate=sampleRate;
        hasLow=band.lowCut>0. && rate>0.;
        hasHigh=band.highCut>0. && band.highCut<.499*rate;
        if (hasLow) low.tune(band.lowCut,rate,true);
        if (hasHigh) high.tune(band.highCut,rate,false);
        reset();
    }
    void reset() noexcept {low.clear();high.clear();}
    void render(std::span<const float> left,std::span<const float> right,
                std::span<float> outLeft,std::span<float> outRight) noexcept {
        if (hasLow && hasHigh) process<true,true>(left,right,outLeft,outRight);
        else if (hasLow) process<true,false>(left,right,outLeft,outRight);
        else if (hasHigh) process<false,true>(left,right,outLeft,outRight);
        else {
            std::copy(left.begin(),left.end(),outLeft.begin());
            std::copy(right.begin(),right.end(),outRight.begin());
        }
    }
private:
    template<bool lowCut,bool highCut>
    void process(std::span<const float> left,std::span<const float> right,
                 std::span<float> outLeft,std::span<float> outRight) noexcept {
#if defined(_M_X64) || defined(__SSE2__)
        StereoSection highPass(low),lowPass(high);
        const auto exponent=_mm_set1_epi32(0x7f800000);
        for (std::size_t i=0;i<left.size();++i) {
            const auto lanes=_mm_castps_si128(_mm_unpacklo_ps(_mm_load_ss(left.data()+i),_mm_load_ss(right.data()+i)));
            const auto invalid=_mm_cmpeq_epi32(_mm_and_si128(lanes,exponent),exponent);
            auto pair=_mm_cvtps_pd(_mm_castsi128_ps(_mm_andnot_si128(invalid,lanes)));
            if constexpr(lowCut) pair=highPass.tick(pair);
            if constexpr(highCut) pair=lowPass.tick(pair);
            const auto samples=_mm_cvtpd_ps(pair);
            _mm_store_ss(outLeft.data()+i,samples);
            _mm_store_ss(outRight.data()+i,_mm_shuffle_ps(samples,samples,1));
        }
        if constexpr(lowCut) highPass.save(low);
        if constexpr(highCut) lowPass.save(high);
#else
        for (std::size_t i=0;i<left.size();++i) {
            double l=std::isfinite(left[i]) ? left[i] : 0.;
            double r=std::isfinite(right[i]) ? right[i] : 0.;
            if constexpr(lowCut) {l=low.tick(l,0);r=low.tick(r,1);}
            if constexpr(highCut) {l=high.tick(l,0);r=high.tick(r,1);}
            outLeft[i]=static_cast<float>(l);outRight[i]=static_cast<float>(r);
        }
#endif
        if constexpr(lowCut) low.flush();
        if constexpr(highCut) high.flush();
    }
    AnalysisBand band;
    double rate{};
    bool hasLow{},hasHigh{};
    Section low,high;
};
}
