// SPDX-License-Identifier: AGPL-3.0-or-later
#include "FrozenPhrase.h"
#include <algorithm>
#include <cmath>
#include <cstddef>

namespace adiview {
namespace {
constexpr int cells=PhraseFrame::count;
constexpr double minimumBurstMs=50.;
using Levels=std::array<float,cells>;
struct Run { int begin, end; bool active; };
constexpr int wrap(int index) noexcept { return index%cells; }
float db(float level) noexcept {
    return level>1.e-7f ? 20.f*std::log10(level) : -140.f;
}
int duration(double ms,double cellMs) noexcept {
    return static_cast<int>(std::clamp(std::round(ms/cellMs),1.,double(cells+1)));
}
Levels smooth(const PhraseFrame& frame) {
    Levels result;
    for (int i=0;i<cells;++i) {
        float sum=0.f;
        for (int offset=-2;offset<=2;++offset) sum+=frame.cells[wrap(i+offset+cells)].rms;
        result[i]=db(sum/5.f);
    }
    return result;
}
std::vector<Run> runs(const Levels& levels,float threshold,int join) {
    const auto found=std::find_if(levels.begin(),levels.end(),[&](float value){return value>=threshold;});
    if (found==levels.end()) return {};
    const auto start=static_cast<int>(found-levels.begin());
    std::vector<Run> output;
    for (int begin=start;begin<start+cells;) {
        const bool active=levels[wrap(begin)]>=threshold;
        int end=begin+1;
        while (end<start+cells && (levels[wrap(end)]>=threshold)==active) ++end;
        const bool keep=active || end-begin<join;
        if (!output.empty() && keep && output.back().active) output.back().end=end;
        else output.push_back({begin,end,keep});
        begin=end;
    }
    if (output.size()>1 && output.back().active) {
        const int total=(output.front().end-output.front().begin)+(output.back().end-output.back().begin);
        const int begin=wrap(output.back().begin);
        output.front()={begin,begin+total,true};
        output.pop_back();
    }
    return output;
}
PhraseBurst measure(const PhraseFrame& frame,int first,int end,int average) {
    const int width=std::min(end-first,average);
    double energy=0.,rolling=0.,highest=0.;
    float peak=0.f;int peakAt=wrap(first);
    for (int i=first;i<end;++i) {
        const auto& cell=frame.cells[wrap(i)];
        const float magnitude=std::max(std::abs(cell.minimum),std::abs(cell.maximum));
        if (magnitude>peak) {peak=magnitude;peakAt=wrap(i);}
        const double sample=cell.rms, power=sample*sample;
        energy+=power;
        rolling+=power;
        if (i>=first+width) {
            const double expired=frame.cells[wrap(i-width)].rms;
            rolling-=expired*expired;
        }
        if (i+1>=first+width) highest=std::max(highest,rolling);
    }
    return {first,end,peakAt,db(static_cast<float>(std::sqrt(energy/(end-first)))),db(peak),
            db(static_cast<float>(std::sqrt(highest/width)))};
}
void split(const PhraseFrame& frame,const Levels& levels,const Run& run,int minimum,int dip,int average,
           std::vector<PhraseBurst>& output) {
    if (!run.active || run.end-run.begin<minimum) return;
    const int begin=wrap(run.begin),end=begin+run.end-run.begin;
    float crest=levels[begin],bottom{};
    int lowAt{},fallAt{},last=begin;
    bool falling=false;
    std::vector<int> cuts;
    for (int i=begin+1;i<end;++i) {
        const float value=levels[wrap(i)];
        if (falling) {
            if (value<bottom) {bottom=value;lowAt=i;}
            if (value-bottom<16.f) continue;
            if (i-fallAt>=dip && lowAt-last>=minimum) {cuts.push_back(lowAt);last=lowAt;}
            falling=false;crest=value;
        } else if (value>crest) crest=value;
        else if (crest-value>=16.f) {falling=true;bottom=value;lowAt=fallAt=i;}
    }
    while (!cuts.empty() && end-cuts.back()<minimum) cuts.pop_back();
    int start=begin;
    for (int cut:cuts) {output.push_back(measure(frame,start,cut,average));start=cut;}
    output.push_back(measure(frame,start,end,average));
}
void prune(std::vector<PhraseBurst>& bursts,double cellMs) {
    for (std::size_t i=0;i<bursts.size();) {
        auto& row=bursts[i];
        const bool hasPrevious=i>0,hasNext=i+1<bursts.size();
        const auto before=hasPrevious ? bursts[i-1].loudest50Db : -1.e9f;
        const auto after=hasNext ? bursts[i+1].loudest50Db : -1.e9f;
        if ((row.end-row.begin)*cellMs>=120. || row.loudest50Db>std::max(before,after)-15.f) {++i;continue;}
        const double left=hasPrevious ? (row.begin-bursts[i-1].end)*cellMs : 1.e9;
        const double right=hasNext ? (bursts[i+1].begin-row.end)*cellMs : 1.e9;
        if (std::min(left,right)<=250.) {
            auto& neighbour=left<=right ? bursts[i-1] : bursts[i+1];
            if (left<=right) neighbour.end=row.end; else neighbour.begin=row.begin;
            if (row.peakDb>neighbour.peakDb) {neighbour.peakDb=row.peakDb;neighbour.peakAt=row.peakAt;}
        }
        bursts.erase(bursts.begin()+static_cast<std::ptrdiff_t>(i));
        i=0;
    }
}
void measureGaps(Levels& levels,double cellMs,PhraseReadout& out) {
    if (out.bursts.size()<2) return;
    for (auto& point:levels) point=std::max(-90.f,point);
    const auto ends=std::minmax_element(levels.begin(),levels.end());
    if (*ends.second-*ends.first<20.f) return;
    double threshold=(*ends.first+*ends.second)*.5;
    for (int pass=0;pass<32;++pass) {
        double low=0.,high=0.;int quiet=0;
        for (float value:levels) {
            if (value<threshold) {low+=value;++quiet;} else high+=value;
        }
        if (!quiet || quiet==cells) return;
        low/=quiet;high/=cells-quiet;
        const double next=(low+high)*.5,delta=std::abs(next-threshold);
        threshold=next;
        if (delta<.01 || pass==31) {if (high-low<20.) return;break;}
    }
    threshold=std::max(-75.,threshold);
    for (std::size_t i=1;i<out.bursts.size();++i) {
        const auto& prior=out.bursts[i-1];const auto& current=out.bursts[i];
        int first=wrap(prior.end),end=wrap(current.begin);
        if (first>=end) {
            if (levels[first]>=threshold) continue;
            end=first;
            while (first-1>=prior.begin && levels[wrap(first-1)]<threshold) --first;
            while (end+1<current.end && levels[wrap(end+1)]<threshold) ++end;
            ++end;
        }
        const double length=(end-first)*cellMs;
        if (length>=35.) out.gaps.push_back({first,end,length});
    }
}
}
bool phraseWindowCanContainBurst(double seconds) noexcept {
    return seconds>0. && std::isfinite(seconds) && duration(minimumBurstMs,seconds*(1000./cells))<=cells;
}
PhraseReadout measureFrozenPhrase(const PhraseFrame& frame) {
    PhraseReadout out;
    const double cellMs=frame.millisecondsPerCell;
    if (!(cellMs>0.) || !std::isfinite(cellMs)) return out;
    const auto minimum=duration(minimumBurstMs,cellMs);
    if (minimum>cells) return out;
    auto levels=smooth(frame);
    const float highest=*std::max_element(levels.begin(),levels.end());
    if (highest<=-75.f) return out;
    const auto partitions=runs(levels,std::max(-75.f,highest-30.f),duration(70.,cellMs));
    for (const auto& partition:partitions)
        split(frame,levels,partition,minimum,duration(35.,cellMs),minimum,out.bursts);
    std::sort(out.bursts.begin(),out.bursts.end(),[](const auto& a,const auto& b){return a.begin<b.begin;});
    prune(out.bursts,cellMs);
    measureGaps(levels,cellMs,out);
    return out;
}
PhraseSummary summarizePhrase(const PhraseReadout& result) {
    PhraseSummary summary;
    summary.burstCount=static_cast<int>(result.bursts.size());
    summary.gapCount=static_cast<int>(result.gaps.size());
    for (const auto& burst:result.bursts) summary.loudest50Db=std::max(summary.loudest50Db,burst.loudest50Db);
    if (!result.gaps.empty()) {
        const auto bounds=std::minmax_element(result.gaps.begin(),result.gaps.end(),
            [](const auto& left,const auto& right){return left.milliseconds<right.milliseconds;});
        summary.shortestGapMs=bounds.first->milliseconds;
        summary.longestGapMs=bounds.second->milliseconds;
    }
    return summary;
}
}
