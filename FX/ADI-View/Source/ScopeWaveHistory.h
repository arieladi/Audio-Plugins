// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "../Analysis/ScopeAudioHistory.h"
#include "../Analysis/ViewAnalysis.h"
#include <cmath>

namespace adi::view {
using ScopeWave=std::shared_ptr<const adiview::ScopeAudioWindow>;
struct ScopeWaveLayer {
    ScopeWave wave;
    adiview::ScopeChannel channel=adiview::ScopeChannel::Stereo;
};
// Retain the active range plus the largest packet batch that can arrive before
// the next publication. After the writable prefix of a long bar is pinned,
// only the overlap needed to catch the start of the next sweep is required.
inline int scopeWaveRetention(double hz,double seconds,bool hasPrefix) noexcept {
    constexpr auto cap=adiview::ScopeAudioWindow::maximumFrames;
    const auto frames=std::ceil(hz*seconds);
    const auto tail=frames>=cap ? std::ceil(hz*.5) : std::min(std::ceil(hz*.5),std::ceil(hz*.15)+frames);
    const auto active=frames>=cap && hasPrefix ? 0. : std::min(double(cap),frames);
    return static_cast<int>(std::clamp(active+tail,1.,2.*cap));
}
class ScopeWaveBookmarks {
public:
    bool hasPendingPrefix() const noexcept {return pendingPinned;}
    ScopeWaveLayer read(const adiview::ScopeAudioHistory& history,const adiview::AnalysisSnapshot& picture,
                        adiview::ScopeChannel channel) {
        constexpr auto limit=adiview::ScopeAudioWindow::maximumFrames;
        if (generation!=history.generation()) {
            prefix={}; published={};generation=history.generation();
        }
        if (picture.pendingScopeStart && *picture.pendingScopeStart<=std::numeric_limits<std::int64_t>::max()-limit &&
            history.endSample()>=*picture.pendingScopeStart+limit &&
            (!prefix || prefix->begin()!=*picture.pendingScopeStart)) {
            if (auto window=history.window(*picture.pendingScopeStart,*picture.pendingScopeStart+limit))
                prefix=std::move(window);
        }
        pendingPinned=picture.pendingScopeStart && prefix && prefix->begin()==*picture.pendingScopeStart;
        if (picture.scope.empty()) return {};
        const auto first=picture.scope.front().firstSample,last=picture.scope.back().lastSample;
        if (last<first || last==std::numeric_limits<std::int64_t>::max()) return {};
        const auto end=first>std::numeric_limits<std::int64_t>::max()-limit ? last+1 : std::min(last+1,first+limit);
        if (!published || published->begin()!=first || published->end()!=end) {
            if (prefix && prefix->begin()==first && prefix->end()==end) published=prefix;
            else published=history.window(first,end);
        }
        return {published,channel};
    }
private:
    ScopeWave prefix,published;
    std::uint64_t generation{};
    bool pendingPinned{};
};
}
