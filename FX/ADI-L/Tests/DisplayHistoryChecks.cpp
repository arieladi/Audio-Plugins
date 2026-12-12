#include "DisplayHistory.h"
#include <iostream>
#include <memory>
#include <numbers>
#include <stdexcept>

namespace
{
void check(bool condition, const char* message)
{
    if (!condition) throw std::runtime_error(message);
}
bool near(double a, double b, double tolerance = .01) { return std::abs(a - b) <= tolerance; }

void checkRateDisplay(double rate)
{
    using namespace adil::display;
    auto telemetry = std::make_unique<adil::DisplayTelemetry>();
    auto history = std::make_unique<History>();
    constexpr int width = 1000;
    constexpr double origin = 4.75;
    history->setMode(Mode::fast);
    history->reset(origin, width);
    const auto start = history->headX();
    telemetry->prepare(rate);
    check(!telemetry->beginBlock(false), "Hidden editor subscribed to audio");
    telemetry->enable(true);
    const double toneHz = rate < 2000.0 ? 100.0 : 1000.0;
    const auto samples = static_cast<int>(std::round(rate));
    int published = 0;
    bool rmsChecked = false;
    adil::DisplayFrame frame;
    double lastEnd = 0;
    for (int first = 0; first < samples; first += 257)
    {
        check(telemetry->beginBlock(false), "Visible editor missed an audio block");
        for (int i = first; i < std::min(first + 257, samples); ++i)
        {
            const auto t = static_cast<double>(i) / rate;
            const auto pulse = t >= .375 && std::fmod(t - .375, .25) < .035;
            const auto input = .5f * static_cast<float>(std::sin(2 * std::numbers::pi * toneHz * t));
            const auto level = pulse ? input * .5f : input;
            telemetry->add(std::abs(input), std::abs(level), pulse ? .5f : 0.0f,
                           static_cast<double>(level) * level, -21, -19, -18);
        }
        while (telemetry->pop(frame))
        {
            ++published;
            check(frame.sampleRate == rate, "Display bucket used the wrong host rate");
            check(near(frame.endSeconds() - lastEnd, frame.samples / rate, 1.0e-12), "Display clock drift");
            lastEnd = frame.endSeconds();
            if (lastEnd >= .370 && lastEnd < .375)
            {
                check(near(frame.rms, -6.0206, .025), "Sine RMS did not settle in 370 milliseconds");
                rmsChecked = true;
            }
            history->pushFrame(frame, origin, frame.shortTermLUFS);
        }
    }
    const auto bucketSamples = static_cast<int>(std::round(rate * .002));
    check(published == samples / bucketSamples && rmsChecked, "Display publication cadence changed with host rate");
    check(near(history->headX(), start + 120.0 * lastEnd, .01), "History speed must be 120 px/s");
    std::vector<Column> columns;
    history->render(columns, width);
    for (const auto onset : {.375, .625, .875})
    {
        const auto middle = static_cast<std::size_t>(std::round(start + 120 * (onset + .0175)));
        const auto& peak = columns.at(middle);
        check(peak.valid && near(peak.reductionDb, 6.0206, .001), "Timed reduction missed its pixel");
        check(near(peak.inputDb, -6.0206, .10) && near(peak.outputDb, -12.0412, .10)
              && peak.loudnessDb == -19, "Level or loudness display mapping changed");
        check(columns.at(middle - 4).reductionDb < .001f && columns.at(middle + 4).reductionDb < .001f,
              "Reduction event exceeded its expected time extent");
    }
    telemetry->enable(false);
    for (int block = 0; block < 32; ++block)
        check(!telemetry->beginBlock(false) && !telemetry->pop(frame), "Closed display kept publishing");
    telemetry->enable(true);
    check(!telemetry->beginBlock(true) && !telemetry->pop(frame), "Paused display kept publishing");
}
}

int main()
{
    try
    {
        using namespace adil::display;
        for (const double rate : {1234.5678, 44100., 48000., 88200., 96000., 176400., 192000.,
                                  352800., 384000., 705600., 768000.})
            checkRateDisplay(rate);
        for (auto scale : {Scale::db16, Scale::db32, Scale::db48, Scale::k12, Scale::k14, Scale::k20, Scale::loudness})
        {
            float previous = 0;
            for (int i = 0; i < 10000; ++i)
            {
                const auto y = levelY(-i / 100.0f, scale);
                check(y >= previous && y >= 0 && y <= 1, "scale must remain monotonic and bounded");
                previous = y;
            }
            for (const auto tick : grid(scale)) check(near(tick.y, levelY(tick.db, scale)), "tick and level mapping disagree");
        }
        check(near(levelY(-5, Scale::db16), .656, .0001), "upper normal-scale boundary");
        check(near(levelY(-24, Scale::db48), levelY(-8, Scale::db16), .0001), "normalized scale shape");
        check(near(levelY(-23, Scale::k14), .5, .0001), "K scale linearity");
        check(truePeakState(-160.0f, -1.0f, false) == TruePeakState::normal, "silent true peak stays normal");
        check(truePeakState(-1.5f, -1.0f, false) == TruePeakState::normal, "below ceiling stays normal");
        check(truePeakState(-1.0f, -1.0f, false) == TruePeakState::normal, "exact ceiling stays normal");
        check(truePeakState(-0.5f, -1.0f, false) == TruePeakState::aboveCeiling, "above ceiling and <= 0 dBTP warns");
        check(truePeakState(0.0f, -1.0f, false) == TruePeakState::aboveCeiling, "at 0 dBTP above negative ceiling warns");
        check(truePeakState(0.0f, 0.0f, false) == TruePeakState::normal, "at 0 dBTP with 0 ceiling stays normal");
        check(truePeakState(0.1f, -1.0f, false) == TruePeakState::aboveZero, "above 0 dBTP marks clip");
        check(truePeakState(-2.0f, -1.0f, true) == TruePeakState::aboveZero, "latched clipping marks clip");

        auto narrowStorage = std::make_unique<History>(), wideStorage = std::make_unique<History>(); auto& narrow = *narrowStorage; auto& wide = *wideStorage;
        narrow.reset(0, 800); wide.reset(0, 1200);
        const auto startNarrow = narrow.headX(), startWide = wide.headX();
        narrow.advance(1, 800); wide.advance(1, 1200);
        check(near(narrow.headX() - startNarrow, 90), "slow-down head speed");
        check(near(wide.headX() - startWide, 90), "speed must be width-independent");
        const double edgeTime = (800 - startNarrow) / 90;
        narrow.advance(edgeTime + .1, 800);
        check(near(narrow.headX(), 800) && !narrow.headVisible(), "edge hold");
        narrow.advance(edgeTime + .7, 800);
        check(narrow.headX() > 240 && narrow.headX() < 300, "slow-down landing region");
        check(narrow.headVisible(), "head returns after jump");

        // Continuous input must remain contiguous while scrolling by a
        // fractional column and while changing the history magnification.
        auto coverageStorage = std::make_unique<History>(); auto& coverage = *coverageStorage;
        std::vector<Column> coverageColumns;
        for (auto mode : {Mode::slowDown, Mode::fast, Mode::slow, Mode::infinite})
        {
            coverage.setMode(mode); coverage.reset(0, 1000);
            for (int n = 0; n < 24000; ++n)
            {
                coverage.push(n * .002, Levels{});
                if (n % 17 != 0) continue;
                coverage.render(coverageColumns, 1000);
                int first = -1, last = -1;
                for (int x = 0; x < 1000; ++x) if (coverageColumns[x].valid) { if (first < 0) first = x; last = x; }
                for (int x = first; x >= 0 && x < last; ++x)
                    check(coverageColumns[x].valid, "continuous history has a false raster gap");
            }
        }

        auto timelineStorage = std::make_unique<History>(); auto& timeline = *timelineStorage;
        timeline.setMode(Mode::fast); timeline.reset(0, 1000);
        Levels bed; bed.inputDb = bed.outputDb = -20; bed.rmsDb = -20;
        for (int i = 0; i <= 1000; ++i) timeline.push(i / 1000.0, bed);
        timeline.advance(2, 1000); // No data is a gap, not held meter values.
        for (int i = 2000; i <= 3000; ++i) timeline.push(i / 1000.0, bed);
        std::vector<Column> columns;
        timeline.render(columns, 1000);
        check(columns[350].valid && !columns[500].valid && columns[600].valid, "wall-clock audio gap");
        const auto before = timeline.headX();
        timeline.setMode(Mode::slow); timeline.advance(4, 1000);
        check(near(timeline.headX() - before, 30), "slow speed after switch");
        timeline.setMode(Mode::off); timeline.render(columns, 1000);
        check(std::none_of(columns.begin(), columns.end(), [](auto c) { return c.valid; }), "Off leaves no history");
        check(!timeline.headVisible(), "Off leaves no head");

        auto compressedStorage = std::make_unique<History>(); auto& compressed = *compressedStorage;
        compressed.setMode(Mode::infinite); compressed.reset(0, 600);
        for (int i = 0; i < 180000; ++i)
        {
            auto level = bed;
            if (i % 1000 < 30) level.inputDb = level.outputDb = -3;
            compressed.push(i / 1000.0, level);
        }
        compressed.render(columns, 600);
        int peaks = 0;
        for (auto column : columns) if (column.valid && near(column.outputDb, -3)) ++peaks;
        check(peaks > 150, "infinite compaction must preserve short peaks");
        check(compressed.storedColumns() <= History::capacity, "bounded history storage");
        check(compressed.headX() > 0 && compressed.headX() <= 600, "infinite head remains in viewport");

        auto labelsStorage = std::make_unique<History>(); auto& labels = *labelsStorage;
        labels.setMode(Mode::fast); labels.reset(0, 1000);
        auto event = bed; event.reductionDb = 6;
        labels.push(.01, event);
        labels.advance(.84, 1000);
        std::vector<PeakLabel> tags;
        labels.labels(tags); check(tags.empty(), "label appears too early");
        labels.advance(.90, 1000); labels.labels(tags);
        check(tags.size() == 1 && tags[0].alpha > 0 && tags[0].alpha < 1, "label fade-in");
        labels.advance(1.0, 1000); labels.labels(tags);
        check(tags.size() == 1 && near(tags[0].reductionDb, 6) && near(tags[0].alpha, 1), "peak label readout");
        // Repeated transients at the same depth must not fill the graph with labels.
        for(int k=0;k<4;++k){event.reductionDb=0;labels.push(1.1+k,event);event.reductionDb=6.1f;labels.push(1.2+k,event);}
        labels.advance(5.3,1000);labels.labels(tags);check(tags.size()==1,"repeated peak labels suppressed");
        event.reductionDb=0;labels.push(5.4,event);event.reductionDb=3;labels.push(5.5,event);
        labels.advance(6.5,1000);labels.labels(tags);check(tags.size()==2,"changed reduction receives label");
        const auto oldX = tags[0].x;
        labels.advance(6.6, 1000); labels.labels(tags);
        check(tags.empty() || tags[0].x < oldX, "labels travel with history");
        std::cout << "Display scale, clock, modes, gaps, peak-preserving compaction and labels passed\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

