#pragma once
#include "SendRing.h"
#include <algorithm>
#include <array>
#include <optional>
#include <vector>

namespace adi::view
{
// Display-worker storage. All sample ranges are half-open and expressed on
// the host song timeline, or on a common monotonic clock during live input.
class TimedAudio
{
public:
    struct Block { std::span<const float> left, right; };
    void append(double hz, const AudioStamp& stamp, std::uint64_t sequence, AudioParts left, AudioParts right)
    {
        auto frames=left.first.size()+left.second.size();
        if (!frames || !std::isfinite(hz) || hz<1 || hz>768000) return;
        const bool song=stamp.playing && stamp.hasSongSample;
        const auto clock=static_cast<std::int64_t>(std::llround(double(stamp.monotonicNanos)*(hz*1.e-9)));
        const auto stamped=song ? stamp.songSample : clock;
        bool reset=rate!=hz || song!=songTime || epoch!=stamp.transportEpoch || sequence!=next || capacity()==0;
        // Wall-clock callbacks jitter. Anchor once and count samples, unless
        // a real pause/underrun moved the clock by several entire blocks.
        const auto tolerance=song ? 0 : static_cast<std::int64_t>(std::max(double(frames)*3.,hz*.015));
        reset|=std::abs(double(stamped)-double(end))>double(tolerance);
        if (rate!=hz || capacity()==0)
        {
            const auto size=static_cast<std::size_t>(std::ceil(hz*.6));
            for (auto& channel:pcm) channel.resize(size);
        }
        rate=hz; songTime=song; next=sequence+1; epoch=stamp.transportEpoch;
        if (reset) { begin=end=stamped; ++generation; }
        write(left.first,right.first);
        write(left.second,right.second);
    }
    Block read(std::int64_t position,std::size_t maximum) const
    {
        if (position<begin || position>=end || !capacity()) return {};
        const auto index=offset(position);
        const auto count=std::min({maximum,capacity()-index,static_cast<std::size_t>(end-position)});
        return {std::span(pcm[0]).subspan(index,count),std::span(pcm[1]).subspan(index,count)};
    }
    std::uint64_t transportEpoch() const {return epoch;}
    std::int64_t begin {}, end {};
    std::uint64_t generation {};
    double rate {};
    bool songTime {};
private:
    std::size_t capacity() const { return pcm[0].size(); }
    std::size_t offset(std::int64_t pos) const
    {
        const auto capacity64=static_cast<std::int64_t>(capacity());
        const auto r=pos%capacity64;
        return static_cast<std::size_t>(r<0?r+capacity64:r);
    }
    void write(std::span<const float> l,std::span<const float> r)
    {
        if (r.empty()) r=l;
        while (!l.empty())
        {
            const auto index=offset(end), count=std::min(l.size(),capacity()-index);
            std::copy_n(l.data(),count,pcm[0].data()+index);
            std::copy_n(r.data(),count,pcm[1].data()+index);
            end+=static_cast<std::int64_t>(count);
            begin=std::max(begin,end-static_cast<std::int64_t>(capacity()));
            l=l.subspan(count); r=r.subspan(count);
        }
    }
    std::uint64_t epoch {},next {};
    std::array<std::vector<float>,2> pcm;
};

// Positive trim means the Send is early and must be delayed on the display.
std::optional<int> measureDisplayDelay(const TimedAudio& master,const TimedAudio& send);
}
