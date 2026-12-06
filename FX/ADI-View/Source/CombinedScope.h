#pragma once
#include "TimedAudio.h"
#include "ScopeArithmetic.h"

namespace adi::view
{
// Combine source-selected, simultaneous PCM before a scope reduces the window to extrema.
struct ScopeSource { const TimedAudio* audio; std::int64_t delay; adiview::ScopeChannel channel=adiview::ScopeChannel::Left; };

template <class Receive>
void combineScopeSources(const TimedAudio& master, std::span<const ScopeSource> sends,
                         std::int64_t first, std::int64_t end, bool wantSum, bool wantDifference,
                         Receive&& receive,adiview::ScopeChannel masterChannel=adiview::ScopeChannel::Left,bool rightTrace=false)
{
    if ((!wantSum && !wantDifference) || sends.empty()) return;
    constexpr std::size_t capacity=512;
    std::array<double,capacity> others;
    std::array<float,capacity> sum, difference;
    std::array<float,capacity> masterFold,firstFold,laterFold;
    constexpr auto finite=adiview::finiteScopeValue;
    const auto projected=[&](const TimedAudio::Block block,adiview::ScopeChannel channel,auto& scratch){
        return adiview::scopeProjection(block.left,block.right,channel,rightTrace,scratch);
    };
    while (first<end)
    {
        const auto original=projected(master.read(first,std::min<std::size_t>(capacity,static_cast<size_t>(end-first))),masterChannel,masterFold);
        const auto& firstSend=sends.front();
        const auto second=projected(firstSend.audio->read(first-firstSend.delay,original.size()),firstSend.channel,firstFold);
        auto count=second.size();
        if (!count) return;
        if (!wantSum) {
            scopePair<false,true>(original,second,sum.data(),difference.data());
        } else if (sends.size()==1) {
            if (wantDifference) scopePair<true,true>(original,second,sum.data(),difference.data());
            else scopePair<true,false>(original,second,sum.data(),difference.data());
        } else {
            if (wantDifference) {
                for (size_t i=0;i<count;++i) {
                    others[i]=finite(second[i]);
                    difference[i]=static_cast<float>(finite(original[i])-others[i]);
                }
            } else {
                for (size_t i=0;i<count;++i) others[i]=finite(second[i]);
            }
            for (const auto& source:sends.subspan(1)) {
                const auto samples=projected(source.audio->read(first-source.delay,count),source.channel,laterFold);
                count=samples.size(); // A source can wrap earlier than the master.
                accumulateScope(samples,others.data());
            }
            if (!count) return;
            for (size_t i=0;i<count;++i) sum[i]=static_cast<float>(finite(original[i])+others[i]);
        }
        receive(first,std::span<const float>(sum).first(wantSum?count:0),
                      std::span<const float>(difference).first(wantDifference?count:0));
        first+=static_cast<std::int64_t>(count);
    }
}

template <class Receive>
void combineStereoScopes(const TimedAudio& master,adiview::ScopeChannel masterChannel,std::span<const ScopeSource> sends,
                         std::int64_t first,std::int64_t end,bool wantSum,bool wantDifference,Receive&& receive)
{
    if (sends.empty()) return;
    const auto stereo=[](const ScopeSource& source){return adiview::scopeIsPair(source.channel);};
    const bool masterStereo=adiview::scopeIsPair(masterChannel);
    const bool sumRight=wantSum && (masterStereo || std::ranges::any_of(sends,stereo));
    const bool diffRight=wantDifference && (masterStereo || stereo(sends.front()));
    combineScopeSources(master,sends,first,end,wantSum,wantDifference,[&](auto at,auto plus,auto minus){
        if (!sumRight && !diffRight) { receive(at,plus,std::span<const float>{},minus,std::span<const float>{}); return; }
        const auto count=static_cast<std::int64_t>(std::max(plus.size(),minus.size()));
        combineScopeSources(master,sends,at,at+count,sumRight,diffRight,[&](auto start,auto plusR,auto minusR){
            const auto skip=static_cast<std::size_t>(start-at), n=std::max(plusR.size(),minusR.size());
            receive(start,plus.empty()?plus:plus.subspan(skip,n),plusR,minus.empty()?minus:minus.subspan(skip,n),minusR);
        },masterChannel,true);
    },masterChannel);
}
}
