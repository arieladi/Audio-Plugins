// Checks of the signal path against what the reference was recorded doing.
// The numbers are in PathCheckData.h, written from the measurement pack by
// fit/path_make_check_data.py; this program runs without the pack.
//
// Every check here keeps the gate out of the picture: Range 0 dB and ratios of
// 1:1, where the reference gives its input back, so the same checks hold with
// the placeholder gain computer and with the finished one.
#include "GatePath.h"
#include "PathCheckData.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

using namespace adig;

namespace
{
int failures = 0;

void fail(const char *what, const char *detail, double got, double wanted)
{
    ++failures;
    if (failures <= 40)
        std::printf("FAILED  %s %s: got %.9g, wanted %.9g\n", what, detail, got, wanted);
}

void expectNear(double got, double wanted, double tolerance, const char *what, const char *detail = "")
{
    if (!(std::abs(got - wanted) <= tolerance))
        fail(what, detail, got, wanted);
}

float amplitude(float db) { return std::pow(10.f, db / 20.f); }

// Settings in which the gate does nothing at all.
UserSettings openSettings()
{
    UserSettings s;
    s.thresholdDb = -30.f;
    s.upwardThresholdDb = -20.f;
    s.ratio = 1.f;
    s.upwardRatio = 1.f;
    s.rangeDb = 0.f;
    s.kneeDb = 0.f;
    return s;
}

struct Runner
{
    path::PathState state;
    UserSettings settings = openSettings();
    int channels = 2;
    int keyChannels = 0;
    bool hostBypassed = false;

    void prepare(double rate, int maxBlock = 512) { path::prepare(state, rate, maxBlock); }

    // Runs both planes in place, cut into pieces of `piece` samples.
    void run(std::vector<float> &left, std::vector<float> &right, int piece = 512, const std::vector<float> *key = nullptr)
    {
        const int total = static_cast<int>(left.size());
        for (int start = 0; start < total; start += piece)
        {
            const int count = std::min(piece, total - start);
            float *planes[2] = {left.data() + start, right.data() + start};
            const float *keyPlanes[2] = {nullptr, nullptr};
            path::Block block;
            block.main = planes;
            block.numChannels = channels;
            block.numSamples = count;
            if (key != nullptr && keyChannels > 0)
            {
                keyPlanes[0] = key->data() + start;
                keyPlanes[1] = key->data() + start;
                block.key = keyPlanes;
                block.keyChannels = keyChannels;
            }
            block.hostBypassed = hostBypassed;
            path::process(state, settings, block);
        }
    }
};

void checkLatency()
{
    for (const auto &row : pathcheck::latencyTable)
    {
        Runner r;
        r.prepare(row.rate);
        for (int os = 0; os < 3; ++os)
            for (int ahead = 0; ahead < 2; ++ahead)
            {
                r.settings.oversampling = os;
                r.settings.lookaheadOn = ahead == 1;
                r.settings.lookaheadMs = 3.3f;
                const int wanted = ahead == 1 ? row.lookahead[os] : row.plain[os];
                expectNear(path::latencySamples(r.state, r.settings), wanted, 0.0, "reported latency");
            }
    }
}

void checkImpulse(double rate, int oversampling, const float *wanted, int count)
{
    Runner r;
    r.prepare(rate, 64);
    r.settings.oversampling = oversampling;
    std::vector<float> left(static_cast<std::size_t>(count + 64), 0.f), right(left.size(), 0.f);
    left[0] = 1.f;
    right[0] = 1.f;
    r.run(left, right, 48);
    for (int i = 0; i < count; ++i)
    {
        expectNear(left[static_cast<std::size_t>(i)], wanted[i], 2e-6, "oversampled impulse, left");
        expectNear(right[static_cast<std::size_t>(i)], wanted[i], 2e-6, "oversampled impulse, right");
    }
    expectNear(left[static_cast<std::size_t>(count)], 0.0, 1e-9, "oversampled impulse ends");
}

template <std::size_t N> int countOf(const float (&)[N]) { return static_cast<int>(N); }

void checkOversampling()
{
    checkImpulse(44100.0, 1, pathcheck::impulse2x_44100, countOf(pathcheck::impulse2x_44100));
    checkImpulse(44100.0, 2, pathcheck::impulse4x_44100, countOf(pathcheck::impulse4x_44100));
    checkImpulse(48000.0, 1, pathcheck::impulse2x_48000, countOf(pathcheck::impulse2x_48000));
    checkImpulse(48000.0, 2, pathcheck::impulse4x_48000, countOf(pathcheck::impulse4x_48000));
    checkImpulse(96000.0, 1, pathcheck::impulse2x_96000, countOf(pathcheck::impulse2x_96000));
    checkImpulse(96000.0, 2, pathcheck::impulse4x_96000, countOf(pathcheck::impulse4x_96000));
}

void checkKeyFilters()
{
    for (const auto &c : pathcheck::filterCases)
    {
        Runner r;
        r.prepare(c.rate);
        r.settings.expertMode = true;
        r.settings.listenToKey = true;
        r.settings.keyHighPassHz = c.highPassHz;
        r.settings.keyLowPassHz = c.lowPassHz;
        std::vector<float> left(static_cast<std::size_t>(c.count), 0.f), right(left.size(), 0.f);
        left[0] = right[0] = 1.f;
        r.run(left, right, 100);
        for (int i = 0; i < c.count; ++i)
            expectNear(left[static_cast<std::size_t>(i)], c.samples[i], 2e-6, "key filter heard through Listen to Key");
    }
    for (const auto &p : pathcheck::responsePoints)
    {
        UserSettings s = openSettings();
        s.expertMode = true;
        s.keyHighPassHz = p.highPassHz;
        s.keyLowPassHz = p.lowPassHz;
        expectNear(path::keyFilterResponseDb(s, 48000.0, p.frequencyHz), p.db, 0.02, "key filter display curve");
    }
    // Out of circuit at the ends of the controls, and with Expert Mode off.
    UserSettings s = openSettings();
    s.expertMode = true;
    expectNear(path::keyFilterResponseDb(s, 48000.0, 1000.f), 0.0, 0.0, "key filter curve at the ends of the controls");
    s.expertMode = false;
    s.keyHighPassHz = 1000.f;
    expectNear(path::keyFilterResponseDb(s, 48000.0, 100.f), 0.0, 0.0, "key filter curve with Expert Mode off");
}

// The 2 x 2 matrix from input to output, by feeding each channel a steady 1.
void measureMatrix(Runner &r, float &ll, float &rl, float &lr, float &rr)
{
    const std::size_t length = 256;
    {
        path::reset(r.state);
        std::vector<float> left(length, 1.f), right(length, 0.f);
        r.run(left, right);
        ll = left[length - 1];
        lr = right[length - 1];
    }
    {
        path::reset(r.state);
        std::vector<float> left(length, 0.f), right(length, 1.f);
        r.run(left, right);
        rl = left[length - 1];
        rr = right[length - 1];
    }
}

void checkLevelsAndPans()
{
    for (const auto &c : pathcheck::matrixCases)
    {
        Runner r;
        r.prepare(48000.0);
        r.settings.expertMode = true;
        r.settings.midSide = c.midSide;
        r.settings.inputAmplitude = amplitude(c.inputDb);
        r.settings.inputPan = c.inputPan;
        r.settings.wetAmplitude = amplitude(c.wetDb);
        r.settings.wetPan = c.wetPan;
        r.settings.dryAmplitude = c.dryOn ? amplitude(c.dryDb) : 0.f;
        r.settings.dryPan = c.dryPan;
        r.settings.outputAmplitude = amplitude(c.outputDb);
        r.settings.outputPan = c.outputPan;
        float ll, rl, lr, rr;
        measureMatrix(r, ll, rl, lr, rr);
        expectNear(ll, c.ll, 1e-5, "level and pan matrix, L to L", c.name);
        expectNear(rl, c.rl, 1e-5, "level and pan matrix, R to L", c.name);
        expectNear(lr, c.lr, 1e-5, "level and pan matrix, L to R", c.name);
        expectNear(rr, c.rr, 1e-5, "level and pan matrix, R to R", c.name);
    }
    {
        Runner r;
        r.prepare(48000.0);
        r.settings.expertMode = true;
        r.settings.wetAmplitude = amplitude(6.f);
        r.settings.dryAmplitude = amplitude(-6.f);
        r.settings.inputAmplitude = amplitude(-12.f);
        r.settings.outputAmplitude = amplitude(6.f);
        float ll, rl, lr, rr;
        measureMatrix(r, ll, rl, lr, rr);
        expectNear(ll, pathcheck::fourLevelsFactor, 2e-5, "wet, dry, input and output level together");
        expectNear(rr, pathcheck::fourLevelsFactor, 2e-5, "wet, dry, input and output level together");
    }
    {
        // Expert Mode off: wet, dry, wet pan and mid/side are ignored; the input and output pans act.
        Runner r;
        r.prepare(48000.0);
        r.settings.expertMode = false;
        r.settings.midSide = true;
        r.settings.wetAmplitude = 0.25f;
        r.settings.dryAmplitude = 1.f;
        r.settings.wetPan = 0.5f;
        r.settings.inputPan = -0.5f;
        float ll, rl, lr, rr;
        measureMatrix(r, ll, rl, lr, rr);
        expectNear(ll, 1.0, 1e-6, "Expert Mode off, L to L");
        expectNear(rr, 0.5, 1e-6, "Expert Mode off, R to R");
        expectNear(rl, 0.0, 1e-6, "Expert Mode off, R to L");
        expectNear(lr, 0.0, 1e-6, "Expert Mode off, L to R");
    }
    {
        // Mono: the pans and mid/side do nothing (group G13).
        Runner r;
        r.channels = 1;
        r.prepare(48000.0);
        r.settings.expertMode = true;
        r.settings.midSide = true;
        r.settings.outputPan = 1.f;
        r.settings.inputPan = 1.f;
        std::vector<float> left(256, 1.f), right(256, 0.f);
        r.run(left, right);
        expectNear(left[255], 1.0, 0.0, "mono ignores the pans");
    }
}

void checkListen()
{
    for (const auto &c : pathcheck::listenCases)
    {
        Runner r;
        r.prepare(48000.0);
        r.settings.expertMode = true;
        r.settings.listenToKey = true;
        r.settings.midSide = c.midSide;
        r.settings.keyLevelLeftDb = c.levelLeftDb;
        r.settings.keyMixLeft = c.mixLeft;
        r.settings.keyLevelRightDb = c.levelRightDb;
        r.settings.keyMixRight = c.mixRight;
        r.settings.inputAmplitude = amplitude(c.inputDb);
        r.settings.inputPan = c.inputPan;
        // These do not reach what Listen to Key plays.
        r.settings.outputAmplitude = 0.25f;
        r.settings.outputPan = 1.f;
        r.settings.wetAmplitude = 0.25f;
        r.settings.dryAmplitude = 1.f;
        r.settings.lookaheadOn = true;
        r.settings.oversampling = 2;
        float ll, rl, lr, rr;
        measureMatrix(r, ll, rl, lr, rr);
        expectNear(ll, c.ll, 2e-5, "Listen to Key, L to L", c.name);
        expectNear(rl, c.rl, 2e-5, "Listen to Key, R to L", c.name);
        expectNear(lr, c.lr, 2e-5, "Listen to Key, L to R", c.name);
        expectNear(rr, c.rr, 2e-5, "Listen to Key, R to R", c.name);
    }
}

void checkMoves()
{
    {
        Runner r;
        r.prepare(48000.0);
        std::vector<float> left(1024, 1.f), right(1024, 1.f);
        r.run(left, right);
        r.settings.outputAmplitude = amplitude(-12.f);
        left.assign(8192, 1.f);
        right.assign(8192, 1.f);
        r.run(left, right);
        for (const auto &p : pathcheck::outputLevelMove)
            expectNear(left[static_cast<std::size_t>(p.offset)], p.value, 3e-6, "Output Level moved while playing");
    }
    {
        Runner r;
        r.prepare(48000.0);
        std::vector<float> left(1024, 1.f), right(1024, 1.f);
        r.run(left, right);
        r.settings.outputPan = -1.f;
        left.assign(2048, 1.f);
        right.assign(2048, 1.f);
        r.run(left, right);
        for (const auto &p : pathcheck::outputPanMove)
            expectNear(right[static_cast<std::size_t>(p.offset)], p.value, 3e-6, "Output Pan moved while playing");
        expectNear(left[1000], 1.0, 1e-6, "Output Pan to the left leaves the left channel");
    }
}

void checkBypass()
{
    {
        // Into bypass: with Output Level at 0.25 the output is 0.25 + share * 0.75.
        Runner r;
        r.prepare(48000.0);
        r.settings.outputAmplitude = 0.25f;
        std::vector<float> left(1024, 1.f), right(1024, 1.f);
        r.run(left, right);
        r.settings.bypass = true;
        left.assign(4096, 1.f);
        right.assign(4096, 1.f);
        r.run(left, right);
        for (const auto &p : pathcheck::bypassOn)
            expectNear((left[static_cast<std::size_t>(p.offset)] - 0.25) / 0.75, p.value, 3e-4, "share of the input after Bypass on");
        const auto length = static_cast<std::size_t>(pathcheck::bypassFadeLength);
        expectNear((left[length - 1] - 0.25) / 0.75, 1.0 - 1.0 / static_cast<double>(length), 1e-5, "last step of the fade into bypass");
        expectNear(left[length], 1.0, 0.0, "fully bypassed at the end of the fade");
        expectNear(left[4095], 1.0, 0.0, "fully bypassed after the fade");
    }
    const int oversamplings[3] = {0, 2, 0};
    const bool lookaheads[3] = {false, false, true};
    for (int k = 0; k < 3; ++k)
    {
        // Out of bypass: the output stays the late input until the fade starts.
        Runner r;
        r.prepare(48000.0);
        r.settings.outputAmplitude = 0.25f;
        r.settings.oversampling = oversamplings[k];
        r.settings.lookaheadOn = lookaheads[k];
        r.settings.lookaheadMs = 10.f;
        expectNear(path::latencySamples(r.state, r.settings), pathcheck::bypassOff[k].latency, 0.0, "latency of the bypass case");
        r.settings.bypass = true;
        std::vector<float> left(4096, 1.f), right(4096, 1.f);
        r.run(left, right);
        expectNear(left[4095], 1.0, 0.0, "bypassed output is the input");
        r.settings.bypass = false;
        left.assign(4096, 1.f);
        right.assign(4096, 1.f);
        r.run(left, right);
        int firstChanged = -1;
        for (int i = 0; i < 4096 && firstChanged < 0; ++i)
            if (left[static_cast<std::size_t>(i)] != 1.f)
                firstChanged = i;
        expectNear(firstChanged, pathcheck::bypassOff[k].firstChanged, 0.0, "first changed sample after Bypass off");
        expectNear(left[4095], 0.25, 2e-4, "after the fade back only the processed signal is left");
    }
    {
        // The host's own bypass does the same as the Bypass control.
        Runner r;
        r.prepare(48000.0);
        r.settings.lookaheadOn = true;
        r.hostBypassed = true;
        std::vector<float> left(1024, 0.f), right(1024, 0.f);
        left[0] = right[0] = 1.f;
        r.run(left, right, 100);
        expectNear(left[480], 1.0, 0.0, "host bypass: the input, late by the latency");
        expectNear(left[0], 0.0, 0.0, "host bypass: nothing before the latency");
    }
}

void checkLookaheadAndCuts()
{
    {
        // Enable Lookahead with no gain change: the input, 10 ms late, bit for bit.
        Runner r;
        r.prepare(48000.0);
        r.settings.lookaheadOn = true;
        r.settings.lookaheadMs = 10.f;
        std::vector<float> left(1024, 0.f), right(1024, 0.f);
        left[3] = 0.75f;
        right[5] = -0.5f;
        r.run(left, right, 37);
        expectNear(left[483], 0.75, 0.0, "look-ahead delays the audio by 10 ms");
        expectNear(right[485], -0.5, 0.0, "look-ahead delays the audio by 10 ms");
        expectNear(left[3], 0.0, 0.0, "look-ahead delays the audio by 10 ms");
    }
    {
        // The result does not depend on how the audio is cut into pieces.
        std::vector<float> a[2], b[2];
        unsigned seed = 12345u;
        for (auto &plane : a)
        {
            plane.resize(6000);
            for (auto &v : plane)
            {
                seed = seed * 1664525u + 1013904223u;
                v = static_cast<float>(static_cast<int>(seed >> 8) % 20001 - 10000) / 10000.f;
            }
        }
        b[0] = a[0];
        b[1] = a[1];
        for (int pass = 0; pass < 2; ++pass)
        {
            Runner r;
            r.prepare(48000.0, 4096);
            r.settings.expertMode = true;
            r.settings.midSide = true;
            r.settings.oversampling = 2;
            r.settings.lookaheadOn = true;
            r.settings.lookaheadMs = 2.f;
            r.settings.dryAmplitude = 0.5f;
            r.settings.inputPan = 0.3f;
            r.settings.keyHighPassHz = 200.f;
            if (pass == 0)
                r.run(a[0], a[1], 4096);
            else
                r.run(b[0], b[1], 17);
        }
        double worst = 0.0;
        for (std::size_t i = 0; i < a[0].size(); ++i)
            worst = std::max(worst, static_cast<double>(std::max(std::abs(a[0][i] - b[0][i]), std::abs(a[1][i] - b[1][i]))));
        expectNear(worst, 0.0, 0.0, "pieces of 4096 against pieces of 17");
    }
}
} // namespace

int main()
{
    checkLatency();
    checkOversampling();
    checkKeyFilters();
    checkLevelsAndPans();
    checkListen();
    checkMoves();
    checkBypass();
    checkLookaheadAndCuts();
    if (failures == 0)
        std::printf("PathChecks: all passed\n");
    else
        std::printf("PathChecks: %d FAILED\n", failures);
    return failures == 0 ? 0 : 1;
}
