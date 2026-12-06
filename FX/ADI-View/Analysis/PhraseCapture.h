// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "FrozenPhrase.h"
#include <algorithm>
#include <cmath>
#include <limits>
#include <memory>
#include <span>

namespace adiview {
// Kept only by a visible bar-length scope. Completed frames stay immutable while a
// UI reader holds them; a later partial sweep never changes an earlier readout.
class PhraseCapture {
public:
    void reset() noexcept { current.reset(); completed.reset(); }
    void append(double hz,double seconds,std::int64_t first,std::int64_t lastTrigger,
                std::span<const float> lane,std::span<const float> partner={}) {
        const auto end=first+static_cast<std::int64_t>(lane.size());
        if (lastTrigger>=first && lastTrigger<end) {
            const auto before=static_cast<std::size_t>(lastTrigger-first);
            feed(first,lane.first(before),partner.empty()?partner:partner.first(before));
            restart(hz,seconds,lastTrigger);
            feed(lastTrigger,lane.subspan(before),partner.empty()?partner:partner.subspan(before));
        } else {
            if (!current && !completed && first==0 && lastTrigger<0) restart(hz,seconds,first);
            feed(first,lane,partner);
        }
    }
    std::shared_ptr<const PhraseFrame> forWindow(std::int64_t begin,std::int64_t end) const noexcept {
        if (!completed || completed->firstSample!=begin || std::abs(completed->endSample-end)>1) return {};
        return completed;
    }
private:
    void restart(double hz,double seconds,std::int64_t at) {
        periodSamples=hz*seconds;
        if (!(periodSamples>=1.) || !std::isfinite(periodSamples) ||
            periodSamples>double(std::numeric_limits<std::int64_t>::max()/4)) {
            current.reset();return;
        }
        // A duration expressed as frames / rate can round just above an exact frame.
        const double integral=std::round(periodSamples);
        if (std::abs(periodSamples-integral)<=periodSamples*std::numeric_limits<double>::epsilon())
            periodSamples=integral;
        current=std::make_shared<PhraseFrame>();
        current->firstSample=at;
        current->endSample=at+static_cast<std::int64_t>(std::ceil(periodSamples));
        current->millisecondsPerCell=seconds*(1000./PhraseFrame::count);
        index=0;next=at;
        beginCell();
    }
    void beginCell() noexcept {
        const auto offset=next-current->firstSample;
        // A short sweep can leave empty columns between successive samples.
        if (periodSamples<PhraseFrame::count) {
            index=static_cast<int>(std::floor(double(offset)*PhraseFrame::count/periodSamples));
            remaining=1;
        } else {
            const auto boundary=static_cast<std::int64_t>(std::ceil(periodSamples*(double(index+1)/PhraseFrame::count)));
            remaining=boundary-offset;
        }
        length=remaining;
        power=0.;low=std::numeric_limits<float>::max();high=std::numeric_limits<float>::lowest();
    }
    template<bool stereo> void accumulate(std::span<const float> first,std::span<const float> second) noexcept {
        for (std::size_t i=0;i<first.size();++i) {
            const float value=stereo ? .5f*(first[i]+second[i]) : first[i];
            low=std::min(low,value);high=std::max(high,value);
            power+=value*value;
        }
    }
    void feed(std::int64_t at,std::span<const float> values,std::span<const float> partner) {
        if (!current || at!=next) return;
        while (!values.empty()) {
            const auto size=std::min(values.size(),static_cast<std::size_t>(remaining));
            const auto block=values.first(size);
            if (partner.empty()) accumulate<false>(block,{});
            else {accumulate<true>(block,partner.first(size));partner=partner.subspan(size);}
            values=values.subspan(size);
            remaining-=static_cast<std::int64_t>(size);next+=static_cast<std::int64_t>(size);
            if (remaining>0) continue;
            current->cells[index]={static_cast<float>(std::sqrt(power/double(length))),low,high};
            if (next==current->endSample) {
                completed=std::move(current);return;
            }
            ++index;
            beginCell();
        }
    }
    std::shared_ptr<PhraseFrame> current;
    std::shared_ptr<const PhraseFrame> completed;
    double periodSamples{};
    std::int64_t next{},remaining{},length{};
    int index{};
    float low{},high{},power{};
};
}
