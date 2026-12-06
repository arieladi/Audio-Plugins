// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "ScopeSampleTrace.h"

namespace adi::view {
struct ScopePeakColumn {
    float positive{},negative{};
    // Fractional position inside the measured display column.
    float positivePosition{},negativePosition{};
};

using ScopePeakOverview=std::vector<ScopePeakColumn>;

// The broad scope already represents each measured column by its extrema.
// Retain the strongest reconstructed peak of each polarity and its position
// in that same column. The narrow scope can show every physical interval.
template<class Cancel>
std::shared_ptr<const ScopePeakOverview> scopePeakOverview(const ScopeWaveLayer& layer,bool partner,
    std::span<const adiview::ScopeColumn> columns,Cancel cancelled) {
    if (!layer.wave || columns.empty() || columns.size()>512) return {};
    if (columns.back().lastSample==std::numeric_limits<std::int64_t>::max()) return {};
    auto previousStart=columns.front().firstSample,previousEnd=columns.front().lastSample;
    for (const auto& column:columns) {
        if (column.firstSample<previousStart || column.lastSample<previousEnd) return {};
        previousStart=column.firstSample;
        previousEnd=column.lastSample;
        if (column.lastSample<column.firstSample ||
            static_cast<std::uint64_t>(column.lastSample)-static_cast<std::uint64_t>(column.firstSample)>=
                static_cast<std::uint64_t>(std::numeric_limits<int>::max())) return {};
    }
    const auto begin=std::max(columns.front().firstSample,layer.wave->begin());
    const auto end=std::min(columns.back().lastSample+1,layer.wave->end());
    if (end<=begin || end-begin<2 || end-begin>adiview::ScopeAudioWindow::maximumFrames) return {};
    auto output=std::make_shared<ScopePeakOverview>(columns.size());
    ScopeSampleTrace trace;
    std::size_t column=0;
    constexpr int stride=2048;
    for (auto first=begin;first<end-1;) {
        if (cancelled()) return {};
        const auto size=static_cast<int>(std::min<std::int64_t>(stride+1,end-first));
        if (!trace.read(layer,partner,{first,first+size},stride+1,ScopeLine::Smooth)) return {};
        trace.intersamplePeaks(0.,[&](double fraction,float level) {
            const double offset=fraction*(size-1);
            const auto physical=first+static_cast<std::int64_t>(offset);
            while (column<columns.size() && columns[column].lastSample<physical) ++column;
            if (column==columns.size() || physical<columns[column].firstSample) return;
            const auto& measured=columns[column];
            const float physicalPeak=std::max(std::abs(measured.minimum),std::abs(measured.maximum));
            if (std::abs(level)<=physicalPeak) return;
            auto& target=(*output)[column];
            if (level<=target.positive && level>=target.negative) return;
            const auto length=measured.lastSample-measured.firstSample+1;
            const float position=static_cast<float>((double(physical-measured.firstSample)+(offset-std::floor(offset)))/double(length));
            if (level>0.f) {target.positive=level;target.positivePosition=position;}
            else {target.negative=level;target.negativePosition=position;}
        });
        first+=size-1;
    }
    return output;
}
}
