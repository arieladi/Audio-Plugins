// SPDX-License-Identifier: AGPL-3.0-or-later
#include "ScopePitchInput.h"
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <iostream>
#include <numbers>
#include <random>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>
using namespace adiview;
struct Lock {
    std::int64_t start{},end{}; TrackedScopePitch trace;
};
static std::vector<Lock> run(std::span<const float> source,double rate,bool odd) {
    ScopePitchInput input;
    constexpr std::array<std::size_t,8> chunks{1,183,511,29,197,2048,3,617};
    std::vector<Lock> records;
    std::size_t block=0;
    for (std::size_t start=0;start<source.size();++block) {
        const auto n=std::min(odd?chunks[block%chunks.size()]:size_t(256),source.size()-start);
        input.visit(source.subspan(start,n),static_cast<std::int64_t>(start),rate,
            [&](auto a,auto b,const auto& x) {
                if(records.empty() || (records.back().trace.generation!=x.generation || records.back().trace.origin!=x.origin))
                    records.push_back({static_cast<std::int64_t>(start+a),static_cast<std::int64_t>(start+b),x});
                else records.back().end=static_cast<std::int64_t>(start+b);
            });
        start+=n;
    }
    return records;
}
int main(){
    constexpr double tau=2.*std::numbers::pi;
    int good=0,failed=0;
    for (double rate:{44100.,48000.,88200.,96000.,176400.,192000.,352800.,384000.,705600.,768000.}) {
        std::vector<float> samples(static_cast<std::size_t>(std::round(rate*.29)));
        for(double hz:{20.,31.,50.,82.41,110.,170.,223.75,440.,749.,1000.}) for(int kind=0;kind<3;++kind){
            for (std::size_t i=0;i<samples.size();++i) {
                const double phase=tau*hz*i/rate+.34;
                const double value=kind==0?.8*std::sin(phase):kind==1?.32*std::sin(phase)+.75*std::sin(2*phase)+.25*std::sin(3*phase):.7*std::sin(2*phase)+.4*std::sin(3*phase);
                samples[i]=static_cast<float>(value+.1);
            }
            const auto a=run(samples,rate,false),b=run(samples,rate,true);
            bool ok=a.size()==b.size() && a.size()>=2 && a.back().trace.hertz>0 && std::abs(1200.*std::log2(a.back().trace.hertz/hz))<25;
            if(ok)for(std::size_t i=0;i<a.size();++i)ok &= a[i].start==b[i].start && a[i].end==b[i].end && a[i].trace.hertz==b[i].trace.hertz && a[i].trace.origin==b[i].trace.origin;
            if(kind==0 && ok){
                const auto phase=hz*a.back().trace.origin/rate+.34/tau;
                ok &= std::abs(phase-std::round(phase))<.012;
            }
            if(ok)++good;
            else {++failed;std::cout<<"fail "<<rate<<' '<<kind<<' '<<hz<<' '<<a.back().trace.hertz<<' '<<a.back().trace.origin<<' '<<a.size()<<'\n';}
        }
        for(double hz:{0.,2000.,13240.}) {
            for(std::size_t i=0;i<samples.size();++i)samples[i]=static_cast<float>(.7*std::sin(tau*hz*i/rate));
            const auto result=run(samples,rate,false);
            if(result.back().trace.hertz!=0.) {++failed;std::cout<<"false lock "<<rate<<' '<<hz<<' '<<result.back().trace.hertz<<'\n';}else ++good;
        }
    }
    // DC offsets must not disguise a large ultrasonic component when the
    // detector compares filtered and unfiltered periodic energy.
    for (double rate:{44100.,48000.,88200.,96000.,176400.,192000.,352800.,384000.,705600.,768000.}) {
        std::vector<float> mixture(static_cast<std::size_t>(rate*.31));
        for (std::size_t i=0;i<mixture.size();++i)
            mixture[i]=static_cast<float>(.1+.7*std::sin(tau*13240.*static_cast<double>(i)/rate));
        const auto captures=run(mixture,rate,true);
        if (std::any_of(captures.begin(),captures.end(),[](const auto& lock){return lock.trace.hertz>0.;})) {
            ++failed;std::cerr<<"ultrasonic tone with DC acquired false pitch at "<<rate<<" Hz\n";
        } else ++good;
    }
    std::mt19937 random(72319);
    for (double rate:{44100.,48000.,88200.,96000.,176400.,192000.,352800.,384000.,705600.,768000.}) {
        constexpr double frequency=110.;
        std::vector<float> shared(static_cast<std::size_t>(rate*.8));
        for (std::size_t i=0;i<shared.size();++i) {
            const auto phase=tau*frequency*static_cast<double>(i)/rate+.27;
            shared[i]=i<static_cast<std::size_t>(rate*.0617) ? .5f :
                static_cast<float>(.7*std::sin(phase)+.4*std::sin(2.*phase));
        }
        const auto captures=run(shared,rate,true);
        double anchor=0.,phaseError=0.;
        bool started=false;
        for (const auto& capture:captures) {
            if (capture.trace.hertz==0. || capture.end<rate*.3) continue;
            const auto phase=capture.trace.origin*frequency/rate;
            if (!started) { started=true; anchor=phase; }
            phaseError=std::max(phaseError,std::abs(std::remainder(phase-anchor,1.)));
        }
        const double measured=captures.back().trace.hertz;
        const double widthError=measured>0. ? std::abs(8.*rate*(1./measured-1./frequency)) : rate;
        if (started && phaseError<.03 && widthError<2.) ++good;
        else {++failed;std::cerr<<"harmonic edge moved "<<phaseError<<" cycles, sweep length error "
                                <<widthError<<" samples at "<<rate<<" Hz\n";}
    }
    std::uniform_real_distribution<float> sample(-.8f,.8f);
    for (double rate:{44100.,88200.,192000.,768000.}) {
        std::vector<float> stimulus(static_cast<std::size_t>(rate*.62));
        for(std::size_t i=0;i<stimulus.size();++i) {
            const double time=static_cast<double>(i)/rate;
            stimulus[i]=time<.28 ? float(.7*std::sin(tau*110.*time)) : 0.f;
        }
        const auto locked=run(stimulus,rate,true);
        if(locked.size()<3 || locked.back().trace.hertz!=0. ||
           std::none_of(locked.begin(),locked.end(),[](const auto& r){return std::abs(r.trace.hertz-110.)<.6;})) {
            std::cerr<<"release after a note at "<<rate<<"\n"; ++failed;
        } else ++good;
        for(float& x:stimulus)x=sample(random);
        for(auto at:{23,1337,9991}) stimulus[static_cast<std::size_t>(at)]=std::numeric_limits<float>::quiet_NaN();
        const auto noise=run(stimulus,rate,false);
        if(std::any_of(noise.begin(),noise.end(),[](const auto& r){return r.trace.hertz>0.;})) {
            std::cerr<<"noise must not publish a pitch at "<<rate<<"\n"; ++failed;
        } else ++good;
    }
    for (double rate:{48000.,768000.}) {
        constexpr double hz=749.3,shift=.24;
        std::vector<float> sustained(static_cast<std::size_t>(rate*2.4));
        for (std::size_t i=0;i<sustained.size();++i) {
            const double seconds=static_cast<double>(i)/rate;
            const auto phase=hz*seconds+shift*std::max(0.,seconds-1.2);
            sustained[i]=static_cast<float>(.8*std::sin(tau*phase+.34));
        }
        const auto trace=run(sustained,rate,true);
        const auto& lock=trace.back().trace;
        const double period=rate/lock.hertz;
        const auto edge=lock.origin+std::floor((sustained.size()-1.-lock.origin)/period)*period;
        const auto time=edge/rate;
        const double actualPhase=hz*time+shift*std::max(0.,time-1.2)+.34/tau;
        const auto error=std::abs(actualPhase-std::round(actualPhase));
        if (!(error<.025)) {++failed;std::cerr<<"sustained phase error "<<error<<" cycles at "<<rate<<" Hz\n";}
        else ++good;
    }
    std::cerr<<good<<" passed "<<failed<<" failed\n";return failed?1:0;
}
