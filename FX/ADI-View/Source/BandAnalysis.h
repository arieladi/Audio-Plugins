// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "AnalysisBandFilter.h"
#include "../Analysis/ViewAnalysis.h"
#include <map>

namespace adi::view {

using BandRequests=std::map<AnalysisBand,std::uint32_t>;

// One filter pair and analysis history per physical source and selected band.
// Panes sharing the band subscribe to the same spectrum or waveform calculation.
class BandAnalysis {
    struct Lane {
        adiview::AnalysisEngine analysis;
        AnalysisBandFilter filter;
        double rate{};
        std::uint64_t epoch{};
        std::int64_t next{};
        bool dirty{};
    };
    struct Group {
        std::uint32_t demand{};
        std::map<std::uint64_t,Lane> sources;
    };
    static std::uint32_t sourceDemand(std::uint32_t mask,std::uint64_t source) noexcept {
        // The time-frequency display shows one source. Its history should not
        // advance on Sends captured for a different viewer in the group.
        return source ? mask & ~adiview::Spectrogram : mask;
    }
    std::map<AnalysisBand,Group> groups;
    std::array<float,512> channelL,channelR;
public:
    bool empty() const noexcept { return groups.empty(); }
    void subscribe(const BandRequests* bands) {
        if (!bands) { groups.clear(); return; }
        std::erase_if(groups,[&](const auto& row){return !bands->contains(row.first);});
        for (const auto& [band,mask]:*bands) {
            if (!band.enabled() || !mask) continue;
            auto& group=groups[band];
            if (group.demand==mask) continue;
            group.demand=mask;
            std::erase_if(group.sources,[&](const auto& row){return sourceDemand(mask,row.first)==0;});
            for (auto& [id,lane]:group.sources) lane.analysis.setDemand(sourceDemand(mask,id));
        }
    }
    void clearSources() { for (auto& [band,group]:groups) group.sources.clear(); }
    void keepSources(const auto& active) {
        for (auto& [band,group]:groups)
            std::erase_if(group.sources,[&](const auto& row){return !active.contains(row.first);});
    }
    void process(std::uint64_t id,double rate,std::int64_t first,std::uint64_t epoch,
                 std::span<const float> left,std::span<const float> right) {
        if (left.empty()) return;
        if (right.empty()) right=left;
        if (right.size()!=left.size()) return;
        for (auto& [band,group]:groups) {
            const auto demand=sourceDemand(group.demand,id);
            if (!demand) continue;
            auto& lane=group.sources[id];
            if (lane.rate!=rate) {
                if (!lane.analysis.prepare(rate)) continue;
                lane.analysis.setDemand(demand);
                lane.filter.setup(band,rate);
                lane.rate=rate;
            }
            if (lane.next!=first || lane.epoch!=epoch) lane.filter.reset();
            for (std::size_t offset=0;offset<left.size();) {
                const auto count=std::min(left.size()-offset,channelL.size());
                auto l=std::span(channelL).first(count),r=std::span(channelR).first(count);
                lane.filter.render(left.subspan(offset,count),right.subspan(offset,count),l,r);
                lane.analysis.process(l,r,first+static_cast<std::int64_t>(offset),epoch);
                offset+=count;
            }
            lane.next=first+static_cast<std::int64_t>(left.size());
            lane.epoch=epoch;
            lane.dirty=true;
        }
    }
    bool publish() {
        bool changed=false;
        for (auto& [band,group]:groups) for (auto& [id,lane]:group.sources) {
            if (!lane.dirty) continue;
            lane.analysis.publish();
            lane.dirty=false;
            changed=true;
        }
        return changed;
    }
    void pictures(std::uint64_t source,auto&& append) const {
        for (const auto& [band,group]:groups) {
            const auto lane=group.sources.find(source);
            if (lane!=group.sources.end()) append(band,lane->second.analysis.snapshot());
        }
    }
};
}
