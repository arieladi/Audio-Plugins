#pragma once
#include "MusicalScopeClock.h"
#include <deque>

namespace adi::view {
// Note changes on the receiver share the master audio's position, including
// during live input when the host supplies no running song clock.
class MidiScopeTimeline {
    struct Note {
        std::int64_t start;
        std::uint64_t serial;
        double samplesPerCycle;
        int number;
    };
public:
    void clear() { notes.clear(); }
    void append(std::int64_t start,std::int64_t earliest,std::uint64_t audioGeneration,
                int number,bool retrigger,double rate,double concertA) {
        if (generation!=audioGeneration) { notes.clear(); generation=audioGeneration; }
        while (notes.size()>1 && notes[1].start<=earliest) notes.pop_front();
        if ((!notes.empty() && notes.back().number==number && !retrigger) ||
            (notes.empty() && number<0)) return;
        const double period=number<0 ? 0. : rate/(concertA*std::exp2((number-69)/12.));
        notes.push_back({start,++serial,period,number});
    }
    int latestNote() const noexcept { return notes.empty() ? -1 : notes.back().number; }
    template<class Visitor>
    void visit(std::int64_t first,std::int64_t end,int cycles,Visitor&& visit) const {
        if (notes.empty() || end<=first) return;
        const auto after=std::upper_bound(notes.begin(),notes.end(),first,
            [](auto sample,const auto& change){return sample<change.start;});
        auto current=after==notes.begin() ? after : std::prev(after);
        while (current!=notes.end() && current->start<end) {
            const auto next=std::next(current);
            const auto from=std::max(first,current->start);
            const auto to=next==notes.end() ? end : std::min(end,next->start);
            if (current->number>=0 && to>from) {
                const MusicalCycle cycle{current->samplesPerCycle*cycles,static_cast<double>(current->start)};
                visit(from,to,cycle,current->serial);
            }
            current=next;
        }
    }
private:
    std::deque<Note> notes;
    std::uint64_t generation{},serial{};
};
}
