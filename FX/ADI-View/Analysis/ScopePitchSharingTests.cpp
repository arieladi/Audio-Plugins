// SPDX-License-Identifier: AGPL-3.0-or-later
#include "ScopePitchInput.h"
#include "SpectralScopePitch.h"
#include <array>
#include <iostream>
#include <limits>
#include <numbers>
#include <vector>

namespace {
struct Event {
    std::size_t begin,end;
    double hz,origin,shape;
    std::uint64_t generation;
    bool operator==(const Event&) const = default;
};
auto record(std::vector<Event>& out) {
    return [&out](auto begin,auto end,const adiview::TrackedScopePitch& pitch) {
        out.push_back({begin,end,pitch.hertz,pitch.origin,pitch.shapeOrigin,pitch.generation});
    };
}

bool compare(int rate,bool staggered,bool phaseMatch) {
    using Spectral=adiview::TunedScopePitchInput<adiview::SpectralScopePitch>;
    Spectral spectral,independentSpectral;
    adiview::ScopePitchInput time,independentTime;
    time.matchWaveform(phaseMatch); independentTime.matchWaveform(phaseMatch);
    spectral.matchWaveform(phaseMatch); independentSpectral.matchWaveform(phaseMatch);
    std::array<float,509> audio;
    constexpr std::array<std::size_t,5> lengths{509,3,257,33,401};
    std::vector<Event> expectedTime,sharedTime,expectedSpectral,sharedSpectral;
    bool locked=false;
    std::int64_t position=0;
    for (std::size_t block=0;position<static_cast<std::int64_t>(rate*.93);++block) {
        const auto count=lengths[block%lengths.size()];
        for (std::size_t i=0;i<count;++i) {
            const auto t=(static_cast<double>(position)+i)/rate;
            const auto phase=2.*std::numbers::pi*(110.07*t+std::max(0.,t-.32)*55.12);
            audio[i]=t>.75 ? 0.f : static_cast<float>(.5*std::sin(phase)+.3*std::sin(2.*phase+.5));
        }
        if (block==3) audio[0]=std::numeric_limits<float>::infinity();
        const auto part=std::span(audio).first(count);
        // Simulate a seek and a later-attached pane without changing the input.
        const auto absolute=position+(position>=rate/2?157:0);
        expectedTime.clear();
        sharedTime.clear();
        expectedSpectral.clear();
        sharedSpectral.clear();
        independentTime.visit(part,absolute,rate,record(expectedTime));
        if (staggered && block<27) {
            time.visit(part,absolute,rate,record(sharedTime));
        } else {
            independentSpectral.visit(part,absolute,rate,record(expectedSpectral));
            time.visitAlongside(spectral,part,absolute,rate,record(sharedTime),record(sharedSpectral));
            locked |= spectral.current().hertz>0. && time.current().hertz>0.;
        }
        if (expectedTime!=sharedTime || expectedSpectral!=sharedSpectral) {
            std::cerr<<rate<<" Hz, first unequal interval at "<<position<<" samples, staggered "
                     <<staggered<<", phase matching "<<phaseMatch<<'\n';
            return false;
        }
        position+=static_cast<std::int64_t>(count);
    }
    return locked;
}
}

int main() {
    int passed=0,failed=0;
    for(int hz:{44100,48000,88200,96000,176400,192000,352800,384000,705600,768000})
        for(bool staggered:{false,true}) for(bool match:{false,true})
            compare(hz,staggered,match) ? ++passed : ++failed;
    std::cout<<passed<<" passed "<<failed<<" failed\n";
    return failed==0 ? 0 : 1;
}
