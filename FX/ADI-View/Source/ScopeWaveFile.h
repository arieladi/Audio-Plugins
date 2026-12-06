// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "../Analysis/ScopeAudioHistory.h"
#include "../Analysis/ScopeChannel.h"
#include "../Analysis/ViewAnalysis.h"
#include "ScopeWindow.h"
#include <juce_audio_formats/juce_audio_formats.h>

namespace adi::view {
struct ScopeAudioRange {
    std::int64_t first{},end{};
    bool empty() const noexcept {return first>=end;}
    bool fitsPixels(int pixels) const noexcept {
        return pixels>0 && !empty() &&
               static_cast<std::uint64_t>(end)-static_cast<std::uint64_t>(first)<=static_cast<unsigned>(pixels);
    }
};
inline ScopeAudioRange scopeAudioRange(std::span<const adiview::ScopeColumn> columns,ScopeWindow zoom) {
    if (zoom.detailColumns>0.) {
        if (columns.empty() || !std::isfinite(zoom.detailFirst) || !std::isfinite(zoom.detailColumns) ||
            zoom.detailFirst<0. || zoom.detailFirst+zoom.detailColumns>double(columns.size())) return {};
        auto boundary=[&](double u,std::int64_t& position) {
            const int col=std::clamp(static_cast<int>(std::floor(u)),0,static_cast<int>(columns.size())-1);
            const auto& c=columns[static_cast<std::size_t>(col)];
            if (c.lastSample<c.firstSample || c.lastSample==std::numeric_limits<std::int64_t>::max()) return false;
            const auto width=static_cast<std::uint64_t>(c.lastSample)-static_cast<std::uint64_t>(c.firstSample);
            if (width>=static_cast<std::uint64_t>(std::numeric_limits<int>::max())) return false;
            position=c.firstSample+static_cast<std::int64_t>(std::llround(std::clamp(u-col,0.,1.)*double(width+1)));
            return true;
        };
        ScopeAudioRange range;
        return boundary(zoom.detailFirst,range.first) && boundary(zoom.detailFirst+zoom.detailColumns,range.end) ? range : ScopeAudioRange{};
    }
    if (columns.empty() || zoom.start<0 || zoom.start>=static_cast<int>(columns.size()) || zoom.visible<1) return {};
    const auto endColumn=std::min(static_cast<int>(columns.size())-zoom.start,zoom.visible)+zoom.start-1;
    const auto last=columns[static_cast<std::size_t>(endColumn)].lastSample;
    if (last==std::numeric_limits<std::int64_t>::max()) return {};
    return {columns[static_cast<std::size_t>(zoom.start)].firstSample,last+1};
}
inline bool writeScopeWave(const juce::File& output,double rate,adiview::ScopeChannel channel,
                           const adiview::ScopeAudioWindow& audio,ScopeAudioRange visible) {
    if (!std::isfinite(rate) || rate<8000. || rate>768000. || visible.empty()) return false;
    const auto first=std::max(visible.first,audio.begin()),end=std::min(visible.end,audio.end());
    if (first>=end) return false;
    const int channels=adiview::scopeIsPair(channel) ? 2 : 1;
    juce::TemporaryFile temp(output);
    {
        auto file=temp.getFile().createOutputStream(128*1024);
        if (!file || file->getStatus().failed()) return false;
        auto* status=file.get();
        std::unique_ptr<juce::OutputStream> stream=std::move(file);
        const auto options=juce::AudioFormatWriterOptions{}.withSampleRate(rate).withNumChannels(channels)
            .withBitsPerSample(32).withSampleFormat(juce::AudioFormatWriterOptions::SampleFormat::floatingPoint);
        auto writer=juce::WavAudioFormat{}.createWriterFor(stream,options);
        if (!writer) return false;
        const bool wrote=audio.visit(first,end,[&](auto left,auto right) {
            std::array<float,4096> firstFold,secondFold;
            while (!left.empty()) {
                const auto n=std::min(left.size(),firstFold.size());
                const auto a=left.first(n),b=right.first(n);
                const auto main=adiview::scopeProjection(a,b,channel,false,firstFold);
                const auto partner=channels==2 ? adiview::scopeProjection(a,b,channel,true,secondFold) : std::span<const float>{};
                const float* planes[]{main.data(),partner.data(),nullptr};
                if (!writer->writeFromFloatArrays(planes,channels,static_cast<int>(n))) return false;
                left=left.subspan(n);right=right.subspan(n);
            }
            return true;
        });
        if (!wrote || !writer->flush() || status->getStatus().failed()) return false;
    }
    return temp.overwriteTargetFileWithTemporary();
}
}
