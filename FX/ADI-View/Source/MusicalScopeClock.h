#pragma once
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>

namespace adi::view {
enum class ScopeDuration { fixed, sixteenth, beat, bar, twoBars, fourBars, frequency, midi, detected, spectral };
inline bool detectsAudioPitch(ScopeDuration unit) noexcept {
    return unit==ScopeDuration::detected || unit==ScopeDuration::spectral;
}
inline bool followsTempo(ScopeDuration unit) noexcept {
    return unit>=ScopeDuration::sixteenth && unit<=ScopeDuration::fourBars;
}

struct HostMusicalPosition {
    double bpm{},ppq{},lastBarPpq{};
    std::int64_t sample{},barCount{};
    int numerator{},denominator{};
    bool hasBarCount{};
};
struct MusicalClock {
    HostMusicalPosition anchor;
    std::uint64_t transport{};
    double rate{};
    bool valid() const noexcept { return rate>0; }

    static bool valid(const HostMusicalPosition& p,double hz) noexcept {
        return std::isfinite(hz) && hz>=8000 && hz<=768000 &&
            std::isfinite(p.bpm) && p.bpm>=1 && p.bpm<=4096 &&
            std::isfinite(p.ppq) && std::isfinite(p.lastBarPpq) &&
            std::abs(p.ppq)<1.e12 && std::abs(p.lastBarPpq)<1.e12 &&
            p.numerator>=1 && p.numerator<=64 && p.denominator>=1 && p.denominator<=64 &&
            (p.denominator & (p.denominator-1))==0;
    }
    bool agrees(const HostMusicalPosition& next,double hz,std::uint64_t epoch) const noexcept {
        if (!valid() || transport!=epoch || hz!=rate || next.bpm!=anchor.bpm ||
            next.numerator!=anchor.numerator || next.denominator!=anchor.denominator ||
            next.hasBarCount!=anchor.hasBarCount) return false;
        const double beatFrames=hz*60./anchor.bpm;
        const double ppqOffset=(next.ppq-anchor.ppq)*beatFrames;
        const double frameOffset=static_cast<double>(next.sample)-static_cast<double>(anchor.sample);
        if (std::abs(ppqOffset-frameOffset)>1.) return false;
        const double barQuarters=anchor.numerator*4./anchor.denominator;
        const double bars=(next.lastBarPpq-anchor.lastBarPpq)/barQuarters;
        if (std::abs((bars-std::round(bars))*barQuarters*beatFrames)>1.) return false;
        return !next.hasBarCount || std::abs(static_cast<double>(next.barCount)-static_cast<double>(anchor.barCount)-bars)<.001;
    }
};

struct MusicalCycle {
    double samples{},origin{};
    static std::optional<MusicalCycle> from(const MusicalClock& clock,ScopeDuration unit) noexcept {
        if (!clock.valid() || !followsTempo(unit)) return {};
        const auto& a=clock.anchor;
        const double beat=4./a.denominator, bar=beat*a.numerator;
        const int bars=unit==ScopeDuration::fourBars ? 4 : unit==ScopeDuration::twoBars ? 2 : 1;
        const double quarters=unit==ScopeDuration::sixteenth ? .25 : unit==ScopeDuration::beat ? beat : bars*bar;
        const double perQuarter=60.*clock.rate/a.bpm;
        const double index=a.hasBarCount ? static_cast<double>(a.barCount) : std::floor(a.lastBarPpq/bar+.0000001);
        const double groupBar=index-bars*std::floor(index/bars);
        const double startPpq=a.lastBarPpq-groupBar*bar;
        const MusicalCycle result{quarters*perQuarter,static_cast<double>(a.sample)+(startPpq-a.ppq)*perQuarter};
        if (!std::isfinite(result.origin) || std::abs(result.origin)>=4.e15 || result.samples<2.) return {};
        return result;
    }
    // Round each absolute boundary, so cumulative rounding cannot drift.
    void edges(std::int64_t first,std::span<float> output) const noexcept {
        std::fill(output.begin(),output.end(),0.f);
        if (output.empty() || std::abs(static_cast<double>(first))>=4.e15) return;
        const auto start=static_cast<double>(first);
        const auto finish=start+static_cast<double>(output.size());
        auto number=std::floor((start-origin-.5)/samples);
        for (;;) {
            const auto offset=std::round(std::fma(++number,samples,origin));
            if (offset>=finish) break;
            if (offset>=start) output[static_cast<std::size_t>(offset-start)]=1.f;
        }
    }
};

// One audio-thread writer publishes only when the transport projection changes.
// The worker can retry a torn read on its next tick. Playback never waits.
class MusicalClockExchange {
public:
    void update(const HostMusicalPosition* next,double rate,std::uint64_t epoch) noexcept {
        if (!next || !MusicalClock::valid(*next,rate)) {
            if (!last.valid()) return;
            last={};
        } else {
            if (last.agrees(*next,rate,epoch)) return;
            last={*next,epoch,rate};
        }
        generation.fetch_add(1,std::memory_order_acq_rel);
        hz.store(last.rate,std::memory_order_relaxed);
        transport.store(last.transport,std::memory_order_relaxed);
        bpm.store(last.anchor.bpm,std::memory_order_relaxed);
        ppq.store(last.anchor.ppq,std::memory_order_relaxed);
        bar.store(last.anchor.lastBarPpq,std::memory_order_relaxed);
        sample.store(last.anchor.sample,std::memory_order_relaxed);
        count.store(last.anchor.barCount,std::memory_order_relaxed);
        meter.store((last.anchor.numerator<<8)|last.anchor.denominator|(last.anchor.hasBarCount?65536:0),std::memory_order_relaxed);
        generation.fetch_add(1,std::memory_order_release);
    }
    bool readIfChanged(std::uint64_t& previous,MusicalClock& out) const noexcept {
        const auto entry=generation.load(std::memory_order_acquire);
        if ((entry&1) || previous==entry) return false;
        MusicalClock value;
        value.rate=hz.load(std::memory_order_relaxed); value.transport=transport.load(std::memory_order_relaxed);
        auto& p=value.anchor;
        p.bpm=bpm.load(std::memory_order_relaxed); p.ppq=ppq.load(std::memory_order_relaxed);
        p.lastBarPpq=bar.load(std::memory_order_relaxed); p.sample=sample.load(std::memory_order_relaxed);
        p.barCount=count.load(std::memory_order_relaxed);
        const auto signature=meter.load(std::memory_order_relaxed);
        p.numerator=(signature>>8)&255; p.denominator=signature&255; p.hasBarCount=(signature&65536)!=0;
        std::atomic_thread_fence(std::memory_order_acquire);
        if (entry!=generation.load(std::memory_order_relaxed)) return false;
        previous=entry; out=value; return true;
    }
private:
    static_assert(std::atomic<double>::is_always_lock_free && std::atomic<std::uint64_t>::is_always_lock_free);
    MusicalClock last;
    std::atomic<std::uint64_t> generation{},transport{};
    std::atomic<double> hz{},bpm{},ppq{},bar{};
    std::atomic<std::int64_t> sample{},count{};
    std::atomic<int> meter{};
};
}
