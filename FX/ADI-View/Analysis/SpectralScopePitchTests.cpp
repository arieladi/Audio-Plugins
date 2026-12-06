// SPDX-License-Identifier: AGPL-3.0-or-later
#include "ScopePitchInput.h"
#include "SpectralScopePitch.h"
#include <array>
#include <cmath>
#include <iostream>
#include <numbers>
#include <random>
#include <vector>

int main() {
    int successes=0,failures=0;
    std::mt19937 random(126);
    std::uniform_real_distribution<float> noise(-.8f,.8f);
    constexpr double tau=2.*std::numbers::pi;
    for(double rate:{44100.,48000.,88200.,96000.,176400.,192000.,352800.,384000.,705600.,768000.}) {
        auto check=[&](double hz,int kind) {
            adiview::TunedScopePitchInput<adiview::SpectralScopePitch> detector;
            constexpr std::array<int,7> blocks{17,1,1023,479,255,80,34};
            std::array<float,1023> samples{};
            int first=0,index=0;
            const int frames=static_cast<int>(rate*.31);
            while(first<frames) {
                const auto count=std::min(blocks[static_cast<std::size_t>(index)%blocks.size()],frames-first);
                for(int i=0;i<count;++i){
                    const auto phase=tau*(first+i)*hz/rate+.34;
                    double value=.1;
                    switch(kind) {
                        case 0: value+=.78*std::sin(phase);break;
                        case 1: value+=.26*std::sin(phase)+std::sin(2*phase)+.30*std::sin(3*phase);break;
                        case 2: value+=std::sin(2*phase)+.5*std::sin(3*phase);break;
                        case 3: value+=.01*std::sin(phase)+.012*std::sin(2*phase)+.003*std::sin(3*phase);break;
                        case 4: value=noise(random);break;
                    }
                    samples[static_cast<std::size_t>(i)]=static_cast<float>(value);
                }
                detector.visit(std::span(samples).first(static_cast<std::size_t>(count)),first,rate,[](auto,auto,const auto&){});
                first+=count;++index;
            }
            const auto got=detector.current().hertz;
            const bool pitched=kind!=4 && hz>=20. && hz<=1000.;
            if(pitched ? (got>0. && std::abs(1200.*std::log2(got/hz))<30.) : got==0.) ++successes;
            else {++failures;std::cerr<<"spectral lock at "<<rate<<" Hz, input "<<hz<<" kind "<<kind<<" got "<<got<<'\n';}
        };
        for(double hz:{20.,23.7,32.3,44.2,75.,110.,161.,220.,440.,749.,920.,1000.})
            for(int kind=0;kind<4;++kind) check(hz,kind);
        check(0.,4);check(0.,0);check(2100.,0);check(13240.,0);
    }
    std::cerr<<successes<<" passed "<<failures<<" failed\n";
    return failures?1:0;
}
