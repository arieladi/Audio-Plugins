// SPDX-License-Identifier: AGPL-3.0-or-later
#include "ViewAnalysis.h"
#include "upstream/adi/dsp/spectrum.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <iostream>
#include <limits>
#include <numbers>
#include <stdexcept>
#include <thread>
using namespace adiview;
namespace {
void check(bool value, const char* reason) {
    if (!value) throw std::runtime_error(reason);
}
void sanitisedScopeInputs() {
    constexpr std::size_t size = 2049;
    std::array<float,size> rawLeft, rawRight, cleanLeft, cleanRight;
    const auto sanitise = [](float x) {
        return std::isfinite(x) ? std::clamp(x,-1.e12f,1.e12f) : 0.f;
    };
    for (std::size_t i=0;i<size;++i) {
        rawLeft[i] = i%7 == 0 ? -.75f : .5f;
        rawRight[i] = i%11 == 0 ? .625f : -.375f;
    }
    rawLeft[47] = std::numeric_limits<float>::quiet_NaN();
    rawLeft[1023] = -std::numeric_limits<float>::infinity();
    rawRight[1024] = std::numeric_limits<float>::infinity();
    rawRight[2048] = std::numeric_limits<float>::max();
    std::transform(rawLeft.begin(),rawLeft.end(),cleanLeft.begin(),sanitise);
    std::transform(rawRight.begin(),rawRight.end(),cleanRight.begin(),sanitise);
    const auto equalColumns = [](const auto& a,const auto& b) {
        return a.size()==b.size() && std::equal(a.begin(),a.end(),b.begin(),
            [](const auto& x,const auto& y) {
                return x.minimum==y.minimum && x.maximum==y.maximum &&
                       x.firstSample==y.firstSample && x.lastSample==y.lastSample;
            });
    };
    for (int edge=0;edge<3;++edge) {
        AnalysisEngine raw,clean;
        ScopeSettings settings;
        settings.channel=ScopeChannel::MidSide;
        settings.seconds=.002;
        settings.completeWindow=true;
        settings.trigger=ScopeTrigger::Rising;
        for (auto* engine : {&raw,&clean}) {
            check(engine->prepare(48000) && engine->setScope(settings),"sanitised capture setup");
            engine->setDemand(Scope|Levels);
        }
        std::array<float,size> separateRaw=rawRight, separateClean=cleanRight;
        const auto& rawEdge = edge==0 ? rawLeft : edge==1 ? rawRight : separateRaw;
        const auto& cleanEdge = edge==0 ? cleanLeft : edge==1 ? cleanRight : separateClean;
        raw.process(rawLeft,rawRight,0,8,rawEdge);
        clean.process(cleanLeft,cleanRight,0,8,cleanEdge);
        raw.publish(); clean.publish();
        const auto a=raw.snapshot(), b=clean.snapshot();
        check(!a->scope.empty() && equalColumns(a->scope,b->scope) && equalColumns(a->scopeRight,b->scopeRight) &&
              a->peakDb==b->peakDb && a->rmsDb==b->rmsDb,"sanitise both channels and each edge source identically");
    }
}
void sourceChannels(double rate) {
    AnalysisEngine engine;
    check(engine.prepare(rate),"scope channel setup");
    engine.setDemand(Scope|Levels);
    std::array<float,257> left,right; left.fill(.75f); right.fill(-.25f);
    std::int64_t pos=-37;
    constexpr std::array modes{ScopeChannel::Stereo,ScopeChannel::Right,ScopeChannel::Mid,ScopeChannel::Side,ScopeChannel::Left,ScopeChannel::MidSide};
    constexpr std::array expected{.75f,-.25f,.25f,.5f,.75f,.25f};
    for (std::size_t i=0;i<modes.size();++i) {
        engine.setScopeChannel(modes[i]);
        const auto end=pos+static_cast<std::int64_t>(rate*.125);
        while (pos<end) {
            engine.process(left,right,pos,1); pos+=static_cast<std::int64_t>(left.size());
        }
        engine.publish();
        const auto snapshot=engine.snapshot();
        check(snapshot->scope.size()>100,"valid channel sweep");
        const auto& value=snapshot->scope[snapshot->scope.size()/2];
        check(value.minimum==expected[i] && value.maximum==expected[i],"signed source projection");
        check(snapshot->scopeRight.empty()==!scopeIsPair(modes[i]),"right capture demand");
        check(snapshot->scopeMidSide==(modes[i]==ScopeChannel::MidSide),"capture channel labels");
        if (!snapshot->scopeRight.empty()) {
            const auto& rightValue=snapshot->scopeRight[snapshot->scopeRight.size()/2];
            const auto expectedSecond=modes[i]==ScopeChannel::MidSide ? .5f : -.25f;
            check(rightValue.minimum==expectedSecond && rightValue.maximum==expectedSecond && rightValue.firstSample==value.firstSample,"stereo sample alignment");
        }
        check(snapshot->maximumPeakDb[0]>snapshot->maximumPeakDb[1],"meter stays on original stereo input");
    }
    engine.setDemand(Levels);
    engine.setScopeChannel(ScopeChannel::Stereo);
    engine.process(left,right,pos,1); engine.publish();
    check(engine.snapshot()->scope.empty() && engine.snapshot()->scopeRight.empty(),"hidden scope has no captures");
}
void physicalUnits(double rate) {
    AnalysisEngine e;
    check(e.prepare(rate), "real rate preparation");
    e.setDemand(Scope | Spectrum | Phase | Levels | Loudness);
    constexpr std::size_t block = 631;
    std::array<float, block> l {}, r {};
    auto count = static_cast<std::int64_t>(rate * .55);
    auto origin = -static_cast<std::int64_t>(rate);
    for (std::int64_t offset = 0; offset < count;) {
        auto n = static_cast<std::size_t>(std::min<std::int64_t>(block, count-offset));
        for (std::size_t i = 0; i < n; ++i) {
            const auto sample = static_cast<double>(offset) + static_cast<double>(i);
            l[i] = 0.5f * static_cast<float>(std::sin(2*std::numbers::pi*1000*sample/rate));
            r[i] = -l[i];
        }
        e.process(std::span(l).first(n), std::span(r).first(n), origin+offset, 11);
        offset += static_cast<std::int64_t>(n);
    }
    e.publish();
    auto s = e.snapshot();
    check(s->endSample == origin+count && s->firstSample == origin && s->epoch==11, "signed sample clock");
    check(!s->spectrumDb.empty() && s->binHz > 0, "filled physical spectrum");
    auto peak = std::max_element(s->spectrumDb.begin(), s->spectrumDb.end());
    auto hz = static_cast<double>(peak-s->spectrumDb.begin()) * s->binHz;
    check(std::abs(hz-1000) <= .51*s->binHz && *peak > -7.51f && *peak < -6.f, "anti-phase tone frequency and Hann calibration");
    check(s->scope.size() == 512, "stable full scope sweep");
    auto scopeSpan = static_cast<double>(s->scope.back().lastSample-s->scope.front().firstSample+1) / rate;
    check(std::abs(scopeSpan-.05)<.0002, "50 ms scope at actual rate");
    for (std::size_t i = 1; i < s->scope.size(); ++i)
        check(s->scope[i-1].lastSample+1 == s->scope[i].firstSample, "gapless scope sample ranges");
    check(s->phase.size()==512 && s->correlation<-.999f, "stereo anticorrelation");
    for (const auto& p:s->phase) check(p.left == -p.right, "phase preserves lanes");
    check(std::abs(s->rmsDb[0]-(-6.0206+10.*std::log10(-std::expm1(-.55/.5))))<.008 && std::abs(s->peakDb[0]+6.0206)<.04, "calibrated stereo meter");
    check(std::abs(s->momentaryLufs+6.)<.25 && s->integratedLufs>-7 && s->shortTermLufs==-200, "400 ms loudness and 3 s validity");
    const auto old = s;
    e.publish();
    check(e.snapshot() == old, "no idle republish");
    e.process(l, {}, 789, 12);
    e.publish();
    s = e.snapshot();
    check(s->epoch==12 && s->firstSample==789 && s->spectrumDb.empty() && s->momentaryLufs==-200, "seek clears all histories");
    check(old->scope.size()==512 && old->epoch==11, "reader holds immutable frame across seek");
    e.setDemand(0);
    auto frozen = e.snapshot();
    e.process(l, r, 2000, 24);
    e.publish();
    check(frozen==e.snapshot() && frozen->demand==0 && frozen->scope.empty() && frozen->endSample==0, "all hidden performs no stream work");
}
void independentMeterWeights(double rate) {
    AnalysisEngine engine;
    check(engine.prepare(rate), "weighted level clock");
    engine.setDemand(meterDemand(1) | meterDemand(2) | meterDemand(3));
    std::array<float,251> block{};
    const auto length=static_cast<std::int64_t>(rate*.5);
    for(std::int64_t start=0;start<length;start+=static_cast<std::int64_t>(block.size())) {
        const auto count=static_cast<std::size_t>(std::min<std::int64_t>(length-start,block.size()));
        for(std::size_t i=0;i<count;++i)
            block[i]=static_cast<float>(.5*std::sin(2.*std::numbers::pi*100.*(double(start)+double(i))/rate));
        engine.process(std::span(block).first(count),{},start,1);
    }
    engine.publish();
    auto weighted=engine.snapshot();
    check(std::abs(weighted->meterRms(0)[0]-(-6.0206+10.*std::log10(-std::expm1(-1.))))<.02,"flat RMS still calibrated");
    check(weighted->meterRms(1)[0]<weighted->meterRms(2)[0]-15.f,"A and C have independent RMS");
    check(weighted->meterRms(3)[0]>weighted->meterRms(1)[0]+12.f,"K and A have independent RMS");
    for(int i=0;i<4;++i) check(weighted->meterRms(i)[0]==weighted->meterRms(i)[1],"mono mirrors weighted lanes");
    engine.setDemand(meterDemand(2));
    engine.publish();
    auto reduced=engine.snapshot();
    check(reduced->meterRms(1)[0]==-200.f && reduced->meterRms(3)[0]==-200.f,"hidden weights released");
    check(reduced->meterRms(2)==weighted->meterRms(2),"visible weight retains its history");
    engine.process(block,{},0,2);
    engine.publish();
    check(engine.snapshot()->meterRms(2)[0] < weighted->meterRms(2)[0]-8.f,"seek resets weighted integration");
}
void meterRelease(double rate) {
    AnalysisEngine engine;
    check(engine.prepare(rate), "meter release clock");
    engine.setDemand(Levels);
    const auto frames=static_cast<std::size_t>(rate/4.);
    std::vector<float> signal(frames,.25f);
    engine.process(signal,{},0,5);
    engine.publish();
    const double duration=static_cast<double>(frames)/rate;
    const double expectedPower=.25*.25*(-std::expm1(-duration/.5));
    const auto first=engine.snapshot();
    check(std::abs(first->rmsDb[0]-10.*std::log10(2.*expectedPower))<.0001,"continuous RMS rise");
    std::fill(signal.begin(),signal.end(),0.f);
    engine.process(signal,{},static_cast<std::int64_t>(frames),5);
    engine.publish();
    const auto next=engine.snapshot();
    check(std::abs((next->rmsDb[0]-first->rmsDb[0])+10.*duration/(.5*std::log(10.)))<.0001,"RMS decay");
    check(std::abs((next->peakDb[0]-first->peakDb[0])+20.*duration/(.6*std::log(10.)))<.0001,"peak decay");
    check(next->heldPeakDb[0]==first->peakDb[0], "held peak survives a short gap");
}
void scopeHoldoffInSeconds(double rate) {
    AnalysisEngine engine;
    ScopeSettings settings;
    settings.trigger = ScopeTrigger::Rising;
    settings.seconds = .004;
    settings.threshold = .5f;
    settings.holdoffSeconds = .1;
    check(engine.prepare(rate) && engine.setScope(settings), "100 ms rising trigger");
    engine.setDemand(Scope);
    const auto first = static_cast<std::size_t>(std::lround(.110 * rate));
    const auto second = static_cast<std::size_t>(std::lround(.160 * rate));
    std::vector<float> input(static_cast<std::size_t>(std::lround(.185 * rate)));
    input[first] = input[second] = 1.f;
    engine.process(input, {}, 0, 1);
    engine.publish();
    const auto frame = engine.snapshot();
    check(!frame->scope.empty() && frame->scope.front().firstSample == static_cast<std::int64_t>(first),
          "a second edge 50 ms later must not interrupt a 100 ms holdoff");
}
void spectrumPrefixes() {
    adi::dsp::Spectrum fft(2048);
    std::vector<float> input(2048);
    for (std::size_t i = 0; i < input.size(); ++i) {
        input[i] = static_cast<float>(0.125 + ((i & 1u) ? .25 : -.25) + .33 * std::sin(i * .102));
    }
    std::vector<float> full(static_cast<std::size_t>(fft.bins()));
    fft.analyse(input, full);
    check(full.front() > 0.f && full.back() > 0.f, "DC and Nyquist present");
    for (auto size : {std::size_t(1), std::size_t(2), std::size_t(317), full.size() - 1, full.size()}) {
        std::vector<float> prefix(size + 1, -1.f);
        fft.analysePrefix(input, std::span(prefix).first(size));
        check(prefix.back() == -1.f && std::equal(prefix.begin(), prefix.begin() + size, full.begin()),
              "visible bins match a full calibrated FFT exactly without writing the next bin");
    }
}
void circularSpectrum() {
    for (int size : {32, 4096, 65536}) {
        adi::dsp::Spectrum fft(size);
        std::vector<float> ordered(size), ring(size), expected(fft.bins()), actual(fft.bins());
        for (int i = 0; i < size; ++i)
            ordered[static_cast<std::size_t>(i)] = static_cast<float>(std::sin(i * .151) + .3 * std::cos(i * .403));
        fft.analyse(ordered, expected);
        for (const int first : {0, 1, 17, size / 2, size - 1}) {
            std::rotate_copy(ordered.begin(), ordered.end() - first, ordered.end(), ring.begin());
            fft.analyseRingPrefix(ring, static_cast<std::size_t>(first), actual);
            check(actual == expected, "wrapped FFT agrees with contiguous FFT in every calibrated bin");
        }
        fft.analyseRingPrefix(ring, ring.size(), actual);
        check(actual == expected, "out-of-range ring position leaves output untouched");
    }
}
void selectionAndReaders() {
    AnalysisEngine e;
    e.setDemand(Scope | Spectrum | Loudness);
    check(e.prepare(48000) && !e.prepare(0), "invalid prepare retains configuration");
    std::vector<float> tone(48000);
    for (std::size_t i=0; i<tone.size(); ++i) tone[i]=static_cast<float>(.5*std::sin(static_cast<double>(i)*std::numbers::pi/24.));
    e.process(tone, {}, 0, 1); e.publish();
    check(!e.snapshot()->spectrumDb.empty(), "mono duplicate feeds both lanes");
    ScopeSettings settings; settings.seconds=.025; settings.internalHz=40; settings.trigger=ScopeTrigger::Internal;
    check(e.setScope(settings) && e.snapshot()->scope.empty(), "scope changes reset only scope");
    check(e.snapshot()->integratedLufs > -7, "scope change preserves loudness");
    settings.seconds=std::numeric_limits<double>::quiet_NaN();
    check(!e.setScope(settings), "invalid controls preserve state");
    e.process(tone, {}, 48000, 1); e.publish();
    check(e.snapshot()->scope.size()>450 && e.snapshot()->scope.size()<=512, "internal physical trigger");
    e.setDemand(Levels);
    check(e.snapshot()->spectrumDb.empty() && e.snapshot()->scope.empty(), "invisible views are released");
    const auto original=e.snapshot();
    e.process(std::span(tone).first(3), std::span(tone).first(2), 96000, 1); e.publish();
    check(e.snapshot()==original, "mismatched lanes refuse atomically");
    std::array<float,4> pathological {std::numeric_limits<float>::quiet_NaN(),std::numeric_limits<float>::infinity(),
                                     std::numeric_limits<float>::max(),0};
    e.process(pathological, {}, 96000, 1); e.publish();
    check(std::isfinite(e.snapshot()->peakDb[0]), "pathological samples give finite data");
    e.setDemand(Spectrum | Phase);
    std::atomic<bool> done=false, valid=true;
    std::thread reader([&] {
        while (!done.load()) {
            auto frame=e.snapshot();
            if (!frame || frame->endSample<frame->firstSample || frame->phase.size()>512) valid.store(false);
        }
    });
    for (int i=0;i<100;++i) {
        e.process(std::span(tone).first(512), {}, i*512, 2);
        e.publish();
    }
    done.store(true); reader.join();
    check(valid, "concurrent reader retains a coherent snapshot");
}
void barsContract(double rate) {
    AnalysisEngine e;
    check(e.prepare(rate), "bars rate");
    e.setDemand(Bars);
    const auto count = static_cast<std::size_t>(std::round(rate * 1.04));
    std::vector<float> audio(count);
    for (std::size_t i = 0; i < count; ++i)
        audio[i] = static_cast<float>(.25 * std::sin(2.*std::numbers::pi*800.*static_cast<double>(i)/rate));
    e.process(audio, {}, 0, 8); e.publish();
    auto a = e.snapshot();
    check(a->spectrumDb.empty(), "bars share internal FFT without publishing unused spectrum");
    auto winner = std::max_element(a->bars.db.begin(), a->bars.db.end());
    check(thirdOctaveHz[static_cast<std::size_t>(winner-a->bars.db.begin())]==800 &&
        *winner>-13.6f && *winner<-12.f, "800 Hz in ISO band at reference level");
    check(std::abs(a->bars.pitchHz-800.f)<4 && a->bars.cycle.size()==128, "single-cycle pitch at actual rate");
    check(std::abs(a->bars.cycle.front())<.012f && a->bars.cycle[32]>.22f &&
          a->bars.cycle[96]<-.22f, "phase-aligned single cycle");
    for (auto v:a->bars.meterDb) check(std::abs(v+12.0412f)<.04f, "one-second four-column meter");
    std::fill(audio.begin(),audio.end(),0.f);
    const auto quiet = static_cast<std::size_t>(std::round(rate*.25));
    e.process(std::span(audio).first(quiet), {}, static_cast<std::int64_t>(count), 8); e.publish();
    const auto b=e.snapshot();
    check(b->bars.db[15] <= -199.f && std::abs((a->bars.heldDb[15]-b->bars.heldDb[15])-6.f)<.005f,
          "24 dB/s hold on silence");
    check(b->bars.pitchHz==0 && b->bars.cycle.empty(), "no pitch on silence");
    e.process(std::span(audio).first(64), {}, 100, 9); e.publish();
    check(e.snapshot()->bars.heldDb[15]==-200.f, "seek clears held bars");
}
void coloursAndLoudnessTime(double rate) {
    AnalysisEngine e;
    check(e.prepare(rate), "colour and history rate");
    e.setDemand(Waveform | LoudnessHistory);
    std::int64_t at = -900;
    for (double hz : {80., 1000., 10000.}) {
        auto n=static_cast<std::size_t>(rate*.8);
        std::vector<float> tone(n);
        for (std::size_t i=0;i<n;++i) tone[i]=static_cast<float>(.4*std::sin(static_cast<double>(i)*hz*2.*std::numbers::pi/rate));
        for (std::size_t offset=0; offset<n;) {
            auto length=std::min<std::size_t>(487,n-offset);
            e.process(std::span(tone).subspan(offset,length),{},at,22);
            at += static_cast<std::int64_t>(length);
            offset += length;
        }
        e.publish();
        auto f=e.snapshot();
        check(!f->waveform.empty(), "waveform observations");
        const auto& point=f->waveform.back();
        const auto lane=hz<100 ? 0 : hz>4000 ? 2 : 1;
        check(std::max_element(point.bands.begin(),point.bands.end())-point.bands.begin()==lane && point.envelope>.35f,
              "native-rate wave colour reflects input frequency");
    }
    auto f=e.snapshot();
    check(f->waveform.size()==512 && at>=f->waveformEndSample &&
          at-f->waveformEndSample<static_cast<std::int64_t>(rate/256.)+1, "2 second rolling waveform");
    check(f->loudnessHistory.size()==24 && f->loudnessHistory[2].momentaryLufs==-200 &&
          f->loudnessHistory[3].momentaryLufs>-30 && f->loudnessHistory.back().shortTermLufs==-200,
          "history records only physically valid moments");
    for (std::size_t i=0;i<f->loudnessHistory.size();++i)
        check(f->loudnessHistory[i].endSample==-900+std::llround(rate*static_cast<double>(i+1)/10.), "exact physical 100 ms timestamps");
    auto momentary=f->momentaryLufs;
    e.setDemand(Loudness);
    check(e.snapshot()->loudnessHistory.empty() && e.snapshot()->waveform.empty() && e.snapshot()->momentaryLufs==momentary,
          "hiding plotted histories retains visible loudness");
}
void longLoudnessHistory() {
    AnalysisEngine e;
    constexpr double fractionalRate = 15999.5;
    check(e.prepare(fractionalRate), "fractional physical rate");
    e.setDemand(LoudnessHistory);
    const std::array<float,4096> silent {};
    const auto frames = std::llround(61.2*fractionalRate);
    for (std::int64_t pos=0; pos<frames;) {
        const auto n=static_cast<std::size_t>(std::min<std::int64_t>(frames-pos, silent.size()));
        e.process(std::span(silent).first(n), {}, pos, 91);
        pos += static_cast<std::int64_t>(n);
    }
    e.publish();
    auto f=e.snapshot();
    check(f->loudnessHistory.size()==600 && f->loudnessHistory.front().endSample==std::llround(fractionalRate*1.3) &&
        f->loudnessHistory.back().endSample==frames, "60 second history retains exact oldest and newest valid observations");
    check(f->loudnessHistory.back().momentaryLufs==-200, "silent history stays floored");
}
void spectralHistory(double rate) {
    AnalysisEngine engine;
    check(engine.prepare(rate),"spectrogram configured");
    engine.setDemand(Spectrogram|Spectrum);
    std::int64_t pos=0;
    const auto samples=static_cast<std::int64_t>(rate*.65);
    std::array<float,257> left,right;
    for (;pos<samples;) {
        const auto n=std::min<std::int64_t>(left.size(),samples-pos);
        for (std::int64_t i=0;i<n;++i) {
            left[static_cast<size_t>(i)]=static_cast<float>(.5*std::sin(2*std::numbers::pi*1000*(pos+i)/rate));
            right[static_cast<size_t>(i)]=-left[static_cast<size_t>(i)];
        }
        engine.process({left.data(),static_cast<size_t>(n)},{right.data(),static_cast<size_t>(n)},pos-71,13);
        pos+=n;
    }
    engine.publish();
    auto f=engine.snapshot();
    check(f->spectrogram.size()>=16 && !f->spectrumDb.empty(),"slow reader retains all elapsed spectrum columns");
    for (auto& c:f->spectrogram) {
        const auto tick=std::llround((c->endSample+71)*30./rate);
        check(std::abs(c->endSample+71-std::llround(tick*rate/30.))<=1,"spectrogram timestamp in samples");
        auto peak=std::max_element(c->level.begin(),c->level.end());
        const double hz=20.*std::pow(1000.,double(peak-c->level.begin())/SpectrogramColumn::bands);
        check(hz>930 && hz<1030 && *peak>230,"spectrogram pitch and opposite polarity calibration");
    }
    engine.process({left.data(),left.size()},{right.data(),right.size()},0,14);
    engine.publish();
    check(engine.snapshot()->spectrogram.empty() && !f->spectrogram.empty(),"seek clears history without changing a retained frame");
    engine.setDemand(Spectrum);
    check(engine.snapshot()->spectrogram.empty(),"hidden spectrogram releases its history");
}
}
static void configuredScopeWindows(double rate) {
    using namespace adiview;
    for (const double seconds:{60./4096./16.,.005,.020,.200}) for (const auto edge:{ScopeTrigger::Rising,ScopeTrigger::Falling}) {
        AnalysisEngine engine;
        check(engine.prepare(rate),"scope window prepare");
        ScopeSettings settings;
        settings.trigger=edge; settings.threshold=.5f; settings.completeWindow=true;
        settings.channel=ScopeChannel::Stereo; settings.seconds=seconds;
        check(engine.setScope(settings),"accept calibrated edge window");
        engine.setDemand(Scope);
        const auto count=static_cast<std::size_t>(std::ceil(rate*(seconds*3+.04)));
        std::vector<float> left(count,.2f),right(count,-.3f),key(count);
        const int period=std::max(12,static_cast<int>(rate/401.));
        for (std::size_t i=0;i<count;++i) key[i]=(i%period)<static_cast<std::size_t>(period/2) ? .1f : .81f;
        for (std::size_t i=0;i<count;i+=197) {
            const auto n=std::min<std::size_t>(197,count-i);
            engine.process(std::span(left).subspan(i,n),std::span(right).subspan(i,n),
                           static_cast<std::int64_t>(i),3,std::span(key).subspan(i,n));
        }
        engine.publish();
        const auto snap=engine.snapshot();
        const auto& l=snap->scope; const auto& r=snap->scopeRight;
        check(l.size()==512 && l.size()==r.size(),"the full time window fills both constant channel displays");
        const auto first=l.front().firstSample;
        check(first>=1 && first==r.front().firstSample && l.back().lastSample==r.back().lastSample,
              "all scope traces share acquisition dates");
        check(edge==ScopeTrigger::Rising ? key[first]>=.5f && key[first-1]<.5f :
                                          key[first]<=.5f && key[first-1]>.5f,"window starts on the selected edge");
        const auto frames=l.back().lastSample-first+1;
        check(std::abs(static_cast<double>(frames)-seconds*rate)<=2.,"scope window duration is physical time");
        check(l.front().minimum==.2f && r.front().maximum==-.3f,"trigger does not leak into either trace");
    }
}

static void spectrumOptionsContract(double rate) {
    // 1. Selectable FFT size: binHz = rate / fftSize, invalid sizes rejected.
    {
        AnalysisEngine engine;
        check(engine.prepare(rate), "spectrum options prepare");
        engine.setDemand(Spectrum);
        SpectrumSettings bad;
        bad.fftSize = 1000;
        check(!engine.setSpectrum(bad), "non-power-of-two FFT size must be refused");
        bad.fftSize = 512;
        check(!engine.setSpectrum(bad), "too-small FFT size must be refused");
        bad.fftSize = 4096;
        bad.averagingSeconds = -0.5;
        check(!engine.setSpectrum(bad), "negative averaging time must be refused");

        std::int64_t pos = 0;
        for (int fftSize : {1024, 4096, 16384}) {
            SpectrumSettings s;
            s.fftSize = fftSize;
            check(engine.setSpectrum(s), "valid FFT size accepted");
            const std::size_t n = static_cast<std::size_t>(fftSize);
            std::vector<float> tone(n);
            for (std::size_t i = 0; i < n; ++i)
                tone[i] = static_cast<float>(0.5 * std::sin(2. * std::numbers::pi * 1000. * static_cast<double>(i) / rate));
            engine.process(tone, tone, pos, static_cast<std::uint64_t>(fftSize));
            pos += static_cast<std::int64_t>(n);
            engine.publish();
            auto snap = engine.snapshot();
            check(snap && !snap->spectrumDb.empty() && std::abs(snap->binHz - rate / static_cast<double>(fftSize)) < 1.e-9,
                  "selectable FFT size bin spacing matches rate / fftSize");
            auto peak = std::max_element(snap->spectrumDb.begin(), snap->spectrumDb.end());
            const double hz = static_cast<double>(peak - snap->spectrumDb.begin()) * snap->binHz;
            check(std::abs(hz - 1000.) <= 0.51 * snap->binHz, "selectable FFT size peak frequency");
        }
    }

    // 2. Spectrum averaging time: physical exponential power decay (-4.343 dB per tau) and noise variance reduction.
    {
        AnalysisEngine engine;
        check(engine.prepare(rate), "spectrum averaging prepare");
        engine.setDemand(Spectrum);
        SpectrumSettings avg;
        avg.fftSize = 2048;
        avg.averagingSeconds = 0.5;
        check(engine.setSpectrum(avg), "valid averaging time accepted");

        const int targetBin = static_cast<int>(std::llround(1000. * 2048. / rate));
        const double exactFreq = static_cast<double>(targetBin) * rate / 2048.;
        const std::size_t toneLen = static_cast<std::size_t>(std::llround(rate * 0.25));
        std::vector<float> tone(toneLen);
        for (std::size_t i = 0; i < toneLen; ++i)
            tone[i] = static_cast<float>(std::sin(2. * std::numbers::pi * exactFreq * static_cast<double>(i) / rate));
        engine.process(tone, tone, 0, 1);
        engine.publish();
        const float initialDb = engine.snapshot()->spectrumDb[static_cast<std::size_t>(targetBin)];
        check(std::abs(initialDb) < 0.2f, "averaging initializes cleanly to tone level");

        // Feed 0.5 s of silence (= 1 tau) -> power decays by 1/e (~ -4.343 dB).
        const std::size_t halfSec = static_cast<std::size_t>(std::llround(rate * 0.5));
        std::vector<float> silence(halfSec, 0.f);
        engine.process(silence, silence, static_cast<std::int64_t>(toneLen), 1);
        engine.publish();
        const float afterTauDb = engine.snapshot()->spectrumDb[static_cast<std::size_t>(targetBin)];
        const float expectedDecayDb = static_cast<float>(-10.0 / std::log(10.0)); // -4.3429 dB
        check(std::abs((afterTauDb - initialDb) - expectedDecayDb) < 0.45f,
              "averaging power decays by ~4.34 dB per time constant");

        // Discontinuity / seek resets averaging history.
        engine.process(silence, silence, 0, 2);
        engine.publish();
        const float afterSeekDb = engine.snapshot()->spectrumDb[static_cast<std::size_t>(targetBin)];
        check(afterSeekDb < -100.f, "seek resets spectrum averaging history");
    }

    // 3. Left / Right and Mid / Side split on the spectrum.
    {
        AnalysisEngine lr, ms;
        check(lr.prepare(rate) && ms.prepare(rate), "split spectrum prepare");
        lr.setDemand(Spectrum);
        ms.setDemand(Spectrum);
        SpectrumSettings lrSet;
        lrSet.fftSize = 2048;
        lrSet.channels = SpectrumChannelMode::LeftRight;
        SpectrumSettings msSet;
        msSet.fftSize = 2048;
        msSet.channels = SpectrumChannelMode::MidSide;
        check(lr.setSpectrum(lrSet) && ms.setSpectrum(msSet), "set split channel modes");

        const int binA = static_cast<int>(std::llround(1000. * 2048. / rate));
        const int binB = static_cast<int>(std::llround(3000. * 2048. / rate));
        const double fA = static_cast<double>(binA) * rate / 2048.;
        const double fB = static_cast<double>(binB) * rate / 2048.;
        std::vector<float> l(2048), r(2048), mIn(2048), sIn(2048);
        for (std::size_t i = 0; i < 2048; ++i) {
            const float toneA = static_cast<float>(0.5 * std::sin(2. * std::numbers::pi * fA * static_cast<double>(i) / rate));
            const float toneB = static_cast<float>(0.5 * std::sin(2. * std::numbers::pi * fB * static_cast<double>(i) / rate));
            l[i] = toneA;
            r[i] = toneB;
            mIn[i] = toneA + toneB; // Mid = toneA, Side = toneB
            sIn[i] = toneA - toneB;
        }
        lr.process(l, r, 0, 1);
        lr.publish();
        auto lrSnap = lr.snapshot();
        check(lrSnap->spectrumChannels == SpectrumChannelMode::LeftRight
              && lrSnap->spectrumSecondaryDb.size() == lrSnap->spectrumDb.size(),
              "Left/Right publishes both channel spectra");
        check(std::abs(lrSnap->spectrumDb[static_cast<std::size_t>(binA)] + 6.0206f) < 0.1f
              && lrSnap->spectrumDb[static_cast<std::size_t>(binB)] < -80.f,
              "Left spectrum isolates left channel");
        check(std::abs(lrSnap->spectrumSecondaryDb[static_cast<std::size_t>(binB)] + 6.0206f) < 0.1f
              && lrSnap->spectrumSecondaryDb[static_cast<std::size_t>(binA)] < -80.f,
              "Right spectrum isolates right channel");

        ms.process(mIn, sIn, 0, 1);
        ms.publish();
        auto msSnap = ms.snapshot();
        check(msSnap->spectrumChannels == SpectrumChannelMode::MidSide
              && msSnap->spectrumSecondaryDb.size() == msSnap->spectrumDb.size(),
              "Mid/Side publishes both channel spectra");
        check(std::abs(msSnap->spectrumDb[static_cast<std::size_t>(binA)] + 6.0206f) < 0.1f
              && msSnap->spectrumDb[static_cast<std::size_t>(binB)] < -80.f,
              "Mid spectrum isolates in-phase signal");
        check(std::abs(msSnap->spectrumSecondaryDb[static_cast<std::size_t>(binB)] + 6.0206f) < 0.1f
              && msSnap->spectrumSecondaryDb[static_cast<std::size_t>(binA)] < -80.f,
              "Side spectrum isolates anti-phase signal");
    }
}

void spectrogramOptionsContract(double rate) {
    // 1. Validation rejects out-of-range frequency bounds or speeds.
    {
        AnalysisEngine e;
        check(e.prepare(rate), "prepare spectrogram validation engine");
        check(!e.setSpectrogram({2., 20000., 30.}), "reject spectrogram lowHz < 5");
        check(!e.setSpectrogram({1000., 1100., 30.}), "reject spectrogram narrow frequency span");
        check(!e.setSpectrogram({20., 60000., 30.}), "reject spectrogram highHz > 48000");
        check(!e.setSpectrogram({20., 20000., 2.}), "reject spectrogram speed < 5");
        check(!e.setSpectrogram({20., 20000., 200.}), "reject spectrogram speed > 120");
        check(!e.setSpectrogram({std::numeric_limits<double>::quiet_NaN(), 20000., 30.}), "reject NaN lowHz");
    }

    // 2. Speed (columns per second) controls column emission rate.
    {
        const std::size_t oneSecond = static_cast<std::size_t>(std::llround(rate));
        std::vector<float> audio(oneSecond, 0.f);
        for (std::size_t i = 0; i < oneSecond; ++i)
            audio[i] = static_cast<float>(0.25 * std::sin(2. * std::numbers::pi * 1000. * static_cast<double>(i) / rate));

        auto measureColumns = [&](double cps) -> std::size_t {
            AnalysisEngine e;
            check(e.prepare(rate), "prepare speed spectrogram");
            e.setDemand(Spectrogram);
            check(e.setSpectrogram({20., 20000., cps}), "set spectrogram speed");
            e.process(audio, audio, 0, 1);
            e.publish();
            return e.snapshot()->spectrogram.size();
        };
        const auto slow = measureColumns(10.);
        const auto normal = measureColumns(30.);
        const auto fast = measureColumns(120.);
        // First FFT fill takes ~4096/48000 = 0.085 s, so remaining ~0.915 s produces ~9, ~27, ~110 columns.
        check(slow >= 8 && slow <= 11, "10 col/s spectrogram column count");
        check(normal >= 25 && normal <= 31, "30 col/s spectrogram column count");
        check(fast >= 100 && fast <= 121, "120 col/s spectrogram column count");
        check(slow < normal && normal < fast, "spectrogram speed strictly scales column rate");
    }

    // 3. Lowest & highest frequency and calibrated dB precision below -96 dB.
    {
        AnalysisEngine e;
        check(e.prepare(rate), "prepare custom range spectrogram");
        e.setDemand(Spectrogram);
        check(e.setSpectrogram({200., 2000., 30.}), "set spectrogram 200-2000 Hz");
        const std::size_t samples = static_cast<std::size_t>(std::llround(rate * 0.3));
        // Geometric midpoint of [200, 2000] is sqrt(400000) = 632.4555 Hz.
        const double midHz = std::sqrt(200. * 2000.);
        // Test quiet tone at -108 dBFS (below legacy -96 dB 8-bit floor) to confirm float dB storage.
        const double amp = std::pow(10., -108. / 20.);
        std::vector<float> audio(samples);
        for (std::size_t i = 0; i < samples; ++i)
            audio[i] = static_cast<float>(amp * std::sin(2. * std::numbers::pi * midHz * static_cast<double>(i) / rate));
        e.process(audio, audio, 0, 1);
        e.publish();
        const auto snap = e.snapshot();
        check(!snap->spectrogram.empty(), "custom range spectrogram published columns");
        const auto& col = *snap->spectrogram.back();
        check(col.hasDb && std::abs(col.lowHz - 200.f) < 0.5f && std::abs(col.highHz - 2000.f) < 0.5f,
              "spectrogram column stores calibrated dB and custom frequency bounds");
        const auto peakIt = std::max_element(col.db.begin(), col.db.end());
        const auto peakBand = static_cast<std::size_t>(peakIt - col.db.begin());
        check(peakBand >= 122 && peakBand <= 134, "geometric midpoint tone lands in center band of custom range");
        check(std::abs(*peakIt - (-108.f)) < 2.f, "spectrogram column retains calibrated dB below -96 dB floor");
    }

    // 4. Extended upper frequency above 24 kHz at 96 kHz.
    if (rate >= 96000.) {
        AnalysisEngine e;
        check(e.prepare(rate), "prepare extended spectrogram");
        e.setDemand(Spectrogram);
        check(e.setSpectrogram({1000., 36000., 30.}), "set spectrogram up to 36 kHz");
        const std::size_t samples = static_cast<std::size_t>(std::llround(rate * 0.3));
        std::vector<float> audio(samples);
        for (std::size_t i = 0; i < samples; ++i)
            audio[i] = static_cast<float>(0.5 * std::sin(2. * std::numbers::pi * 30000. * static_cast<double>(i) / rate));
        e.process(audio, audio, 0, 1);
        e.publish();
        const auto snap = e.snapshot();
        check(!snap->spectrogram.empty(), "extended spectrogram published columns");
        const auto& col = *snap->spectrogram.back();
        const auto peakIt = std::max_element(col.db.begin(), col.db.end());
        const auto peakBand = static_cast<std::size_t>(peakIt - col.db.begin());
        const auto expectedBand = static_cast<std::size_t>(std::llround(256. * std::log(30000. / 1000.) / std::log(36000. / 1000.)));
        check(peakBand + 4 >= expectedBand && peakBand <= expectedBand + 4 && *peakIt > -12.f,
              "extended spectrogram resolves 30 kHz tone above 24 kHz");
    }
}

int main() {
    try {
        for (const double rate:{44100.,48000.,88200.,96000.,176400.,192000.,352800.,384000.,705600.,768000.}) {
            std::cout << rate << " Hz\n";
            physicalUnits(rate);
            sourceChannels(rate);
            independentMeterWeights(rate);
            meterRelease(rate);
            scopeHoldoffInSeconds(rate);
            configuredScopeWindows(rate);
            barsContract(rate);
            spectralHistory(rate);
            coloursAndLoudnessTime(rate);
            if (rate == 48000. || rate == 96000.) {
                spectrumOptionsContract(rate);
                spectrogramOptionsContract(rate);
            }
        }
        sanitisedScopeInputs();
        spectrumPrefixes();
        circularSpectrum();
        selectionAndReaders();
        longLoudnessHistory();
        std::cout << "All ten rates and continuity/demand/reader tests passed.\n";
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
