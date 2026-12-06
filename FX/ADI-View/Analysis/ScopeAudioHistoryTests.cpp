// SPDX-License-Identifier: AGPL-3.0-or-later
#include "ScopeAudioHistory.h"
#include <iostream>

namespace {
bool equal(const adiview::ScopeAudioWindow& snapshot,std::int64_t begin,std::int64_t end,
           std::int64_t samplesOrigin,bool pair) {
    auto sample=begin-samplesOrigin;
    const bool completed=snapshot.visit(begin,end,[&](auto left,auto right) {
        for (std::size_t i=0;i<left.size();++i,++sample) {
            const auto expected=static_cast<float>(sample)*.125f;
            if (left[i]!=expected || right[i]!=(pair ? -expected : expected)) return false;
        }
        return true;
    });
    return completed && sample==end-samplesOrigin;
}
bool test(int capacity,int packet,bool stereo) {
    adiview::ScopeAudioHistory history(capacity);
    constexpr std::int64_t origin=-7001;
    std::vector<float> left(packet),right(packet);
    std::shared_ptr<const adiview::ScopeAudioWindow> early;
    int sent=0;
    const auto finish=capacity*3+4096;
    while (sent<finish) {
        const auto n=std::min(packet,finish-sent);
        for (int i=0;i<n;++i) {
            left[i]=static_cast<float>(sent+i)*.125f;
            right[i]=-left[i];
        }
        const auto r=stereo ? std::span(right).first(n) : std::span<float>{};
        history.append(origin+sent,7,std::span(left).first(n),r);
        sent+=n;
        const auto end=origin+sent;
        const auto start=end-std::min(sent,capacity);
        const auto snap=history.window(start,end);
        if (!snap || snap->begin()!=start || snap->end()!=end || snap->hasStereo()!=stereo) return false;
        if (!early) early=snap;
        if (!equal(*snap,start,end,origin,stereo) || history.window(start-1,end) ||
            history.window(start,end+1) || history.window(end,end)) return false;
        if (end-start>6 && !equal(*snap,start+3,end-3,origin,stereo)) return false;
    }
    if (!early || !equal(*early,early->begin(),early->end(),origin,stereo)) return false;
    left.front()=-2.f;
    history.append(100,8,std::span(left).first(1));
    const auto seek=history.window(100,101);
    if (!seek || seek->hasStereo() || history.window(99,101)) return false;
    return seek->visit(100,101,[](auto a,auto b){return a.front()==-2.f && b.front()==-2.f;})
           && equal(*early,early->begin(),early->end(),origin,stereo);
}
}
int main() {
    int checks{},failures{};
    for (int capacity:{1,4000,4096,4097,8193,15361}) {
        for (int packet:{127,509,4096,6001}) {
            for (bool stereo:{false,true}) {
                ++checks;
                if (!test(capacity,packet,stereo)) {
                    std::cerr<<"failed "<<capacity<<' '<<packet<<' '<<stereo<<'\n';
                    ++failures;
                }
            }
        }
    }
    std::cout<<checks-failures<<" passed "<<failures<<" failed\n";
    return failures!=0;
}
