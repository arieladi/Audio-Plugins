// SPDX-License-Identifier: AGPL-3.0-or-later
#include "ScopePitchInput.h"
#include "SpectralScopePitch.h"
#include <array>
#include <cmath>
#include <iostream>
#include <numbers>

namespace {
constexpr auto tau=2.*std::numbers::pi;

template<class Estimator>
bool tracksSameCycle(int hz,double frequency,double turn,double& crossingExcursion) {
    adiview::TunedScopePitchInput<Estimator> detector,ordinary;
    detector.matchWaveform(true);
    std::array<float,257> block;
    double firstPhase{},worst{};
    int captured=0;
    std::int64_t first=0;
    while (first<hz) {
        for (std::size_t i=0;i<block.size();++i) {
            const auto time=(static_cast<double>(first)+i)/hz;
            const auto phase=tau*(frequency*time+(time>=.54 ? turn : 0.));
            block[i]=static_cast<float>(.3+.4*(std::sin(phase)+1.1*std::sin(2.*phase+.65)));
        }
        ordinary.visit(block,first,hz,[](auto,auto,const auto&){});
        detector.visit(block,first,hz,[](auto,auto,const auto&){});
        const auto a=detector.current(),b=ordinary.current();
        if (a.hertz!=b.hertz || a.origin!=b.origin || b.shapeOrigin!=0.) return false;
        const double time=static_cast<double>(first)/hz;
        if (((time>.34 && time<.53) || time>.78) && std::abs(a.hertz-frequency)<frequency*.01) {
            const double shift=time>.78 ? turn : 0.;
            // The pane extrapolates from its anchor with the published pitch.
            // Inspect the edge actually displayed in the current audio, including
            // any accumulated frequency bias in an older clock origin.
            const double period=hz/a.hertz;
            const auto visibleEdge=[&](double origin) {
                return std::fma(std::round((static_cast<double>(first)-origin)/period),period,origin);
            };
            const double phase=visibleEdge(a.shapeOrigin)*frequency/hz+shift;
            if (captured++==0) firstPhase=phase;
            worst=std::max(worst,std::abs(std::remainder(phase-firstPhase,1.)));
            const double edge=visibleEdge(a.origin)*frequency/hz+shift;
            crossingExcursion=std::max(crossingExcursion,std::abs(std::remainder(edge-firstPhase,1.)));
        }
        first+=static_cast<std::int64_t>(block.size());
    }
    if (captured<3 || worst>.045) {
        std::cerr<<"rate "<<hz<<" input "<<frequency<<" Hz, phase shift "<<turn<<", frames "<<captured<<" max phase error "
                 <<worst<<", second crossing "<<crossingExcursion<<'\n';
        return false;
    }
    block.fill(0.f);
    const auto end=first+hz/3;
    while(first<end) {
        detector.visit(block,first,hz,[](auto,auto,const auto&){});
        first+=static_cast<std::int64_t>(block.size());
    }
    if (detector.current().hertz!=0. || detector.current().shapeOrigin!=0.) return false;
    // A real silence releases the old template. The first new cycle starts
    // from its own rising edge, including when the new tone has two edges.
    const auto resumeUntil=first+hz/3;
    while (first<resumeUntil) {
        for (std::size_t i=0;i<block.size();++i) {
            const double phase=tau*(frequency*(static_cast<double>(first)+i)/hz+.37);
            block[i]=static_cast<float>(.55*std::sin(phase)+.7*std::sin(2.*phase-.2));
        }
        detector.visit(block,first,hz,[](auto,auto,const auto&){});
        const auto next=detector.current();
        if (next.hertz>0.) return next.shapeOrigin==next.origin;
        first+=static_cast<std::int64_t>(block.size());
    }
    return false;
}
template<class Estimator>
bool tracksAllEdits(int hz,double frequency) {
    double crossingExcursion=0.;
    bool stable=true;
    for (double turn : {.29,-.29,.43,-.43})
        if (!tracksSameCycle<Estimator>(hz,frequency,turn,crossingExcursion)) stable=false;
    // The edge detector can keep the correct crossing on some edits. At
    // least one edit must demonstrate the ambiguity at each pitch and rate.
    if (crossingExcursion<.30)
        std::cerr<<"No competing crossing at "<<hz<<" Hz, input "<<frequency<<" Hz\n";
    return stable && crossingExcursion>=.30;
}

}

int main() {
    int passed=0,failed=0;
    for(int rate:{44100,48000,88200,96000,176400,192000,352800,384000,705600,768000}) {
        for(double frequency:{31.7,110.13,221.7,443.1}) {
            tracksAllEdits<adiview::TimeDomainScopePitch>(rate,frequency) ? ++passed : ++failed;
            tracksAllEdits<adiview::SpectralScopePitch>(rate,frequency) ? ++passed : ++failed;
        }
    }
    std::cout<<passed<<" passed "<<failed<<" failed\n";
    return failed==0 ? 0 : 1;
}
