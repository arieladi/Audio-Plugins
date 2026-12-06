// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "ScopePitch.h"
#include "upstream/adi/dsp/spectrum.hpp"
#include <complex>
#include <numbers>
#include <numeric>

namespace adiview {

// Estimate the fundamental from resolved spectral peaks. A strong second
// harmonic can obscure the fundamental, and a harmonic pair can identify a
// missing fundamental. A pure tone must not be reported as a subharmonic.
class SpectralScopePitch {
public:
    static constexpr std::size_t samples=2048;

    SpectralScopePitch() {
        for (std::size_t i=0;i<samples;++i)
            window[i]=static_cast<float>(.5-.5*std::cos(2.*std::numbers::pi*double(i)/(samples-1.)));
        for (std::size_t i=1;i<weights.size();++i) weights[i]=std::pow(static_cast<double>(i),-.10);
        windowSum=std::accumulate(window.begin(),window.end(),0.);
    }

    ScopePitch operator()(std::span<const float,samples> input) noexcept {
        double dc=0.;
        for (std::size_t i=0;i<samples;++i) dc+=static_cast<double>(input[i])*window[i];
        dc/=windowSum;
        for (std::size_t i=0;i<samples;++i)
            frame[i]=static_cast<float>((input[i]-dc)*window[i]);
        if (!fft.forward(frame,bins)) return {};
        double energy=0.;
        float greatest=0.f;
        for (std::size_t i=0;i<bins.size();++i) {
            power[i]=std::norm(bins[i]);
            energy+=power[i];
            greatest=std::max(greatest,power[i]);
        }
        if (!(energy>.0016)) return {};

        std::array<Peak,12> peaks{};
        std::size_t count=0;
        const float floor=greatest*.0025f;
        constexpr std::size_t lastBin=1152; // 3.6 kHz at this analysis clock
        for (std::size_t bin=4;bin<=lastBin;++bin) {
            const auto magnitude=power[bin];
            if (magnitude<floor || magnitude<=power[bin-1] || magnitude<power[bin+1] ||
                (count==peaks.size() && magnitude<=peaks.back().power)) continue;
            const auto a=std::log(std::max(1.e-30f,power[bin-1]));
            const auto b=std::log(magnitude);
            const auto c=std::log(std::max(1.e-30f,power[bin+1]));
            const double offset=std::clamp(double(.5f*(a-c)/(a-2.f*b+c)),-.5,.5);
            const Peak peak{(static_cast<double>(bin)+offset)*binHz,magnitude};
            auto index=std::min(count,peaks.size()-1);
            while (index>0 && peaks[index-1].power<magnitude) {
                peaks[index]=peaks[index-1]; --index;
            }
            peaks[index]=peak;
            count=std::min(peaks.size(),count+1);
        }
        double topEnergy=0.;
        for (std::size_t i=0;i<std::min<std::size_t>(4,count);++i) topEnergy+=peaks[i].power;
        if (topEnergy<energy*.056) return {};
        ScopePitch best;
        for (std::size_t i=0;i<std::min<std::size_t>(count,6);++i) {
            for (int divisor=1;divisor<=8;++divisor) {
                const double hz=peaks[i].hertz/divisor;
                if (hz<19.7 || hz>1010.) continue;
                const auto candidate=score(peaks,count,hz,energy);
                if (candidate.confidence>best.confidence) best=candidate;
            }
        }
        return best.confidence>.059 ? best : ScopePitch{};
    }
private:
    struct Peak { double hertz{}; float power{}; };
    static constexpr int fftSize=4096;
    static constexpr double binHz=12800./fftSize;
    adi::dsp::RealFft fft{fftSize};
    std::array<float,samples> window{};
    double windowSum{};
    std::array<float,fftSize> frame{}; // The second half remains zero padded.
    std::array<std::complex<float>,fftSize/2+1> bins{};
    std::array<float,fftSize/2+1> power{};
    std::array<double,10> weights{};

    ScopePitch score(const std::array<Peak,12>& peaks,std::size_t count,double hz,double energy) const noexcept {
        std::array<double,10> strengths{},frequencies{};
        for (std::size_t i=0;i<count;++i) {
            const auto& peak=peaks[i];
            const auto multiple=static_cast<int>(std::round(peak.hertz/hz));
            if (multiple<1 || multiple>9 || std::abs(peak.hertz-hz*multiple)>std::max(1.,.014*peak.hertz)) continue;
            const auto h=static_cast<std::size_t>(multiple);
            const double detuning=std::abs(1200.*std::log2(peak.hertz/(hz*multiple)));
            const double strength=peak.power*(1.-std::min(detuning,25.)/100.);
            if (strength>strengths[h]) {
                strengths[h]=strength;
                frequencies[h]=peak.hertz/multiple;
            }
        }
        std::size_t divisor=0;
        double weighted=0.,total=0.,confidence=0.;
        for (std::size_t h=1;h<strengths.size();++h) {
            if (strengths[h]<=0.) continue;
            divisor=std::gcd(divisor,h);
            const double amount=strengths[h]*static_cast<double>(h);
            weighted+=frequencies[h]*amount;
            total+=amount;
            confidence+=strengths[h]*weights[h];
        }
        if (divisor!=1 || total<=0.) return {};
        return {std::clamp(weighted/total,20.,1000.),confidence/energy};
    }
};
}
