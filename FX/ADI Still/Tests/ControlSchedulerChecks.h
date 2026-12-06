#pragma once

#include "ControlUpdateScheduler.h"
#include <array>
#include <cstddef>
#include <stdexcept>

namespace stillTests
{
inline std::size_t checkControlScheduler()
{
    using Scheduler = still::ControlUpdateScheduler;
    using Update = Scheduler::Update;
    constexpr std::array<int, 4> intervals { 1, 2, 3, 5 };
    std::size_t checks = 0;
    const auto expect = [&](Update actual, Update expected)
    {
        if (actual != expected) throw std::runtime_error("Control maintenance scheduler differs from its category/phase contract.");
        ++checks;
    };
    for (int resolution = 0; resolution < 4; ++resolution)
    {
        Scheduler scheduler;
        for (int repeat = 0; repeat < 3; ++repeat)
        {
            scheduler.markRelease();
            scheduler.markAttack();
            scheduler.markShape();
            scheduler.markDepth();
        }
        const std::array<Update, 5> sequence { Update::depth, Update::shape, Update::envelope, Update::envelope, Update::none };
        const auto interval = intervals[static_cast<std::size_t>(resolution)];
        for (int hop = 0; hop < interval * static_cast<int>(sequence.size()); ++hop)
            expect(scheduler.advance(resolution), hop % interval == 0 ? sequence[static_cast<std::size_t>(hop / interval)] : Update::none);
        for (int phase = 0; phase < interval * 2; ++phase)
        {
            Scheduler idle;
            for (int hop = 0; hop < phase; ++hop) expect(idle.advance(resolution), Update::none);
            idle.markAttack();
            const auto eligible = ((phase + interval - 1) / interval) * interval;
            for (int hop = phase; hop <= eligible + interval; ++hop)
                expect(idle.advance(resolution), hop == eligible ? Update::envelope : Update::none);
        }
        Scheduler clearing;
        clearing.markDepth();
        clearing.markRelease();
        expect(clearing.advance(resolution), Update::depth);
        clearing.clearPending();
        clearing.markAttack();
        for (int hop = 1; hop <= interval * 2; ++hop)
            expect(clearing.advance(resolution), hop == interval ? Update::envelope : Update::none);
    }
    for (int oldResolution = 0; oldResolution < 4; ++oldResolution)
        for (int newResolution = 0; newResolution < 4; ++newResolution)
        {
            Scheduler scheduler;
            expect(scheduler.advance(oldResolution), Update::none);
            scheduler.markAttack();
            scheduler.markRelease();
            const auto firstEligible = intervals[static_cast<std::size_t>(oldResolution)];
            const auto secondEligible = firstEligible + intervals[static_cast<std::size_t>(newResolution)];
            for (int hop = 1; hop <= secondEligible + 1; ++hop)
                expect(scheduler.advance(newResolution), hop == firstEligible || hop == secondEligible ? Update::envelope : Update::none);
        }
    Scheduler collisions;
    collisions.markRelease();
    for (int hop = 0; hop < 4; ++hop)
    {
        collisions.markShape();
        expect(collisions.advance(0), Update::shape);
    }
    expect(collisions.advance(0), Update::envelope);
    expect(collisions.advance(0), Update::none);
    Scheduler trace;
    std::array<bool, 4> pending {};
    int nextEligible = 0;
    for (int hop = 0; hop < 512; ++hop)
    {
        const auto resolution = (hop / 17) % 4;
        if (hop % 7 == 0) { trace.markDepth(); pending[0] = true; }
        if (hop % 11 == 0) { trace.markShape(); pending[1] = true; }
        if (hop % 5 == 0) { trace.markAttack(); pending[2] = true; }
        if (hop % 3 == 0) { trace.markRelease(); pending[3] = true; }
        if (hop % 29 == 1) { trace.clearPending(); pending.fill(false); }
        auto expected = Update::none;
        if (hop == nextEligible)
        {
            nextEligible += intervals[static_cast<std::size_t>(resolution)];
            for (std::size_t category = 0; category < pending.size(); ++category)
                if (pending[category])
                {
                    expected = category == 0 ? Update::depth : category == 1 ? Update::shape : Update::envelope;
                    pending[category] = false;
                    break;
                }
        }
        expect(trace.advance(resolution), expected);
    }
    return checks;
}
}
