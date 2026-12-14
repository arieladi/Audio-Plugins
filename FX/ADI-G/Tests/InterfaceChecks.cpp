// Interface checks for the two parts of the ADI-G sound core (GatePath.h,
// GateGain.h). They check that every function can be called in every
// situation a host creates (rates, block sizes, mono and stereo, with and
// without a key bus, every style and many settings) and that a few promises a
// host relies on hold. They say nothing about how the gate should sound: that
// is compared against the measurement pack, outside this file.
//
// Plain C++20, no JUCE. Exit code 0 = all passed.
#include "../Source/GatePath.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace
{
using adig::Style;
using adig::UserSettings;

int failures = 0;
long long calls = 0;

void expect(bool ok, const std::string &what)
{
    if (ok)
        return;
    if (++failures <= 40)
        std::printf("FAIL: %s\n", what.c_str());
}

// A small fixed-seed generator, so every run of the checks sees the same data.
struct Dice
{
    std::uint32_t state;
    explicit Dice(std::uint32_t seed) : state(seed * 2654435761u + 12345u) {}
    float unit() // 0 to 1
    {
        state = state * 1664525u + 1013904223u;
        return static_cast<float>(state >> 8) / 16777216.f;
    }
    float between(float low, float high) { return low + (high - low) * unit(); }
    bool flip() { return unit() < .5f; }
};

const std::array<double, 3> hostRates{44100.0, 48000.0, 96000.0};
const std::array<int, 12> blockSizes{16, 32, 64, 100, 128, 256, 441, 480, 512, 1024, 2048, 4096};

std::string describe(const UserSettings &s, double rate, int block, int channels, int keyChannels)
{
    char text[256];
    std::snprintf(text, sizeof text,
                  "rate %.0f block %d channels %d key %d style %d expert %d ext %d ms %d listen %d la %d os %d byp %d",
                  rate, block, channels, keyChannels, static_cast<int>(s.style), static_cast<int>(s.expertMode),
                  static_cast<int>(s.externalKey), static_cast<int>(s.midSide), static_cast<int>(s.listenToKey),
                  static_cast<int>(s.lookaheadOn), s.oversampling, static_cast<int>(s.bypass));
    return text;
}

// Every control somewhere in its range.
UserSettings randomSettings(Dice &dice)
{
    UserSettings s;
    s.thresholdDb = dice.between(-60.f, 0.f);
    s.upwardThresholdDb = dice.between(-30.f, 0.f);
    s.ratio = dice.flip() ? dice.between(1.f, 10.f) : dice.between(10.f, 100.f);
    s.upwardRatio = dice.between(1.f, 3.f);
    s.rangeDb = dice.between(0.f, 100.f);
    s.style = static_cast<Style>(std::min(adig::styleCount - 1, static_cast<int>(dice.unit() * 6.f)));
    s.attackMs = dice.flip() ? dice.between(0.f, 10.f) : dice.between(0.f, 1000.f);
    s.releaseMs = dice.flip() ? dice.between(0.f, 100.f) : dice.between(0.f, 5000.f);
    s.holdMs = dice.between(0.f, 250.f);
    s.kneeDb = dice.between(0.f, 30.f);
    s.lookaheadMs = dice.between(0.f, 10.f);
    s.lookaheadOn = dice.flip();
    s.keyLevelLeftDb = dice.between(-36.f, 36.f);
    s.keyMixLeft = dice.between(-1.f, 1.f);
    s.keyLevelRightDb = dice.between(-36.f, 36.f);
    s.keyMixRight = dice.between(-1.f, 1.f);
    s.externalKey = dice.flip();
    s.keyLowPassHz = dice.flip() ? 30000.f : dice.between(5.f, 30000.f);
    s.keyHighPassHz = dice.flip() ? 5.f : dice.between(5.f, 30000.f);
    s.listenToKey = dice.unit() < .2f;
    s.wetAmplitude = dice.flip() ? 1.f : dice.between(0.f, 63.f);
    s.dryAmplitude = dice.flip() ? 0.f : dice.between(0.f, 63.f);
    s.wetPan = dice.between(-1.f, 1.f);
    s.dryPan = dice.between(-1.f, 1.f);
    s.midiTrigger = dice.flip();
    s.oversampling = std::min(2, static_cast<int>(dice.unit() * 3.f));
    s.expertMode = dice.unit() < .7f;
    s.midSide = dice.flip();
    s.inputAmplitude = dice.flip() ? 1.f : dice.between(0.f, 63.f);
    s.outputAmplitude = dice.flip() ? 1.f : dice.between(0.f, 63.f);
    s.inputPan = dice.between(-1.f, 1.f);
    s.outputPan = dice.between(-1.f, 1.f);
    s.bypass = dice.unit() < .1f;
    return s;
}

// The corners of every control, one or two at a time, in every style.
std::vector<UserSettings> cornerSettings()
{
    std::vector<UserSettings> list;
    for (int style = 0; style < adig::styleCount; ++style)
    {
        UserSettings base;
        base.style = static_cast<Style>(style);
        list.push_back(base);
        auto add = [&](auto change)
        {
            UserSettings s = base;
            change(s);
            list.push_back(s);
        };
        add([](UserSettings &s) { s.thresholdDb = -60.f; s.upwardThresholdDb = -30.f; s.ratio = 100.f; s.upwardRatio = 3.f; s.rangeDb = 100.f; });
        add([](UserSettings &s) { s.thresholdDb = 0.f; s.upwardThresholdDb = 0.f; s.ratio = 1.f; s.upwardRatio = 1.f; s.rangeDb = 0.f; });
        add([](UserSettings &s) { s.attackMs = 0.f; s.releaseMs = 0.f; s.holdMs = 0.f; s.kneeDb = 30.f; });
        add([](UserSettings &s) { s.attackMs = 1000.f; s.releaseMs = 5000.f; s.holdMs = 250.f; });
        add([](UserSettings &s) { s.lookaheadOn = true; s.lookaheadMs = 0.f; });
        add([](UserSettings &s) { s.lookaheadOn = true; s.lookaheadMs = 10.f; s.oversampling = 1; });
        add([](UserSettings &s) { s.lookaheadOn = true; s.lookaheadMs = 3.3f; s.oversampling = 2; });
        add([](UserSettings &s) { s.oversampling = 1; });
        add([](UserSettings &s) { s.oversampling = 2; });
        add([](UserSettings &s) { s.expertMode = true; });
        add([](UserSettings &s) { s.expertMode = true; s.externalKey = true; });
        add([](UserSettings &s) { s.expertMode = false; s.externalKey = true; s.midSide = true; s.listenToKey = true; });
        add([](UserSettings &s) { s.expertMode = true; s.midSide = true; s.keyMixLeft = -1.f; s.keyMixRight = 1.f; });
        add([](UserSettings &s) { s.expertMode = true; s.keyMixLeft = 1.f; s.keyMixRight = -1.f; s.keyLevelLeftDb = 36.f; s.keyLevelRightDb = -36.f; });
        add([](UserSettings &s) { s.expertMode = true; s.keyHighPassHz = 30000.f; s.keyLowPassHz = 5.f; });
        add([](UserSettings &s) { s.expertMode = true; s.keyHighPassHz = 1000.f; s.keyLowPassHz = 2000.f; s.listenToKey = true; });
        add([](UserSettings &s) { s.expertMode = true; s.listenToKey = true; s.lookaheadOn = true; s.oversampling = 2; s.externalKey = true; });
        add([](UserSettings &s) { s.expertMode = true; s.wetAmplitude = 0.f; s.dryAmplitude = 1.f; s.wetPan = -1.f; s.dryPan = 1.f; });
        add([](UserSettings &s) { s.expertMode = true; s.wetAmplitude = 63.f; s.dryAmplitude = 63.f; s.lookaheadOn = true; s.oversampling = 2; });
        add([](UserSettings &s) { s.inputAmplitude = 0.f; s.outputAmplitude = 63.f; s.inputPan = -1.f; s.outputPan = 1.f; });
        add([](UserSettings &s) { s.inputAmplitude = 63.f; s.outputAmplitude = 0.f; s.inputPan = 1.f; s.outputPan = -1.f; s.expertMode = true; s.midSide = true; });
        add([](UserSettings &s) { s.midiTrigger = false; });
        add([](UserSettings &s) { s.bypass = true; s.lookaheadOn = true; s.oversampling = 2; });
    }
    return list;
}

// Test audio: bursts of noise and tone of very different levels, stretches of
// exact silence, both signed zeros, and a few very large samples.
std::vector<float> testSignal(int length, std::uint32_t seed, bool withExtremes)
{
    std::vector<float> x(static_cast<std::size_t>(length));
    Dice dice(seed);
    float level = .1f, phase = 0.f, step = .13f;
    int mode = 0;
    for (int i = 0; i < length; ++i)
    {
        if (i % 97 == 0)
        {
            mode = static_cast<int>(dice.unit() * 5.f);
            level = std::pow(10.f, dice.between(-90.f, 6.f) / 20.f);
            step = dice.between(.001f, 2.9f);
        }
        float v = 0.f;
        if (mode == 0)
            v = level * dice.between(-1.f, 1.f);
        else if (mode == 1 || mode == 2)
            v = level * std::sin(phase += step);
        else if (mode == 3)
            v = (i & 1) != 0 ? -0.f : 0.f;
        if (withExtremes && i % 911 == 450)
            v = (i & 2) != 0 ? 1.0e6f : -1.0e6f;
        x[static_cast<std::size_t>(i)] = v;
    }
    return x;
}

struct Audio
{
    std::array<std::vector<float>, 2> main, key;
};

Audio makeAudio(int length, std::uint32_t seed, bool withExtremes)
{
    Audio a;
    a.main[0] = testSignal(length, seed * 4u + 1u, withExtremes);
    a.main[1] = testSignal(length, seed * 4u + 2u, withExtremes);
    a.key[0] = testSignal(length, seed * 4u + 3u, withExtremes);
    a.key[1] = testSignal(length, seed * 4u + 4u, withExtremes);
    return a;
}

bool allFinite(const std::vector<float> &x)
{
    return std::all_of(x.begin(), x.end(), [](float v) { return std::isfinite(v); });
}

// Runs the path over `audio` in blocks of `block` samples, in place, as the
// shell does. Returns false if a gain report was not usable.
bool runPath(adig::path::PathState &state, const UserSettings &settings, Audio &audio, int length, int block,
             int channels, int keyChannels, bool notesHeld, bool hostBypassed, bool withGainReport)
{
    std::vector<float> low(static_cast<std::size_t>(block)), high(static_cast<std::size_t>(block));
    bool reportOk = true;
    for (int first = 0; first < length; first += block)
    {
        const int count = std::min(block, length - first);
        float *main[2]{audio.main[0].data() + first, channels > 1 ? audio.main[1].data() + first : nullptr};
        const float *key[2]{audio.key[0].data() + first, keyChannels > 1 ? audio.key[1].data() + first : nullptr};
        adig::path::Block b;
        b.main = main;
        b.key = keyChannels > 0 ? key : nullptr;
        b.numChannels = channels;
        b.keyChannels = keyChannels;
        b.numSamples = count;
        b.notesHeld = notesHeld && (first / block) % 3 != 2; // notes come and go between calls
        b.hostBypassed = hostBypassed;
        if (withGainReport)
        {
            std::fill(low.begin(), low.end(), -1.f);
            std::fill(high.begin(), high.end(), -1.f);
            b.gainLow = low.data();
            b.gainHigh = high.data();
        }
        const int latencyBefore = adig::path::latencySamples(state, settings);
        adig::path::process(state, settings, b);
        ++calls;
        reportOk = reportOk && latencyBefore == adig::path::latencySamples(state, settings);
        if (withGainReport)
            for (int i = 0; i < count; ++i)
            {
                const float lo = low[static_cast<std::size_t>(i)], hi = high[static_cast<std::size_t>(i)];
                reportOk = reportOk && std::isfinite(lo) && std::isfinite(hi) && lo >= 0.f && lo <= hi;
            }
    }
    return reportOk;
}

int lengthFor(double rate, int block) { return std::max(static_cast<int>(rate * .1), 3 * block + 7); }

// 1. Every path function, everywhere: callable, finite, sane latency, usable gain report.
void checkPathEverywhere()
{
    const auto corners = cornerSettings();
    std::uint32_t seed = 1;
    for (const double rate : hostRates)
        for (const int block : blockSizes)
            for (int channels = 1; channels <= 2; ++channels)
                for (int keyChannels = 0; keyChannels <= 2; ++keyChannels)
                {
                    adig::path::PathState state;
                    adig::path::prepare(state, rate, block);
                    const int length = lengthFor(rate, block);
                    Dice dice(seed);
                    std::vector<UserSettings> list;
                    if (block == 512 || block == 16 || block == 4096)
                        list = corners;
                    else
                        for (int style = 0; style < adig::styleCount; ++style)
                        {
                            UserSettings s;
                            s.style = static_cast<Style>(style);
                            list.push_back(s);
                        }
                    for (int i = 0; i < 8; ++i)
                        list.push_back(randomSettings(dice));
                    int index = 0;
                    for (const auto &settings : list)
                    {
                        const auto where = describe(settings, rate, block, channels, keyChannels);
                        const int latency = adig::path::latencySamples(state, settings);
                        expect(latency >= 0 && latency < static_cast<int>(rate), "latency out of range: " + where);
                        Audio audio = makeAudio(length, seed++, true);
                        const bool reportOk = runPath(state, settings, audio, length, block, channels, keyChannels,
                                                      index % 4 == 1, index % 11 == 5, index % 2 == 0);
                        expect(reportOk, "latency moved without a settings change, or gain report unusable: " + where);
                        expect(allFinite(audio.main[0]) && (channels == 1 || allFinite(audio.main[1])),
                               "output not finite: " + where);
                        if (index % 5 == 4)
                            adig::path::reset(state);
                        ++index;
                    }
                }
}

// 2. Bypassed from the start (the Bypass button, or the host's own bypass):
// the output is the input, late by exactly the reported latency.
void checkBypassDelay()
{
    std::uint32_t seed = 5000;
    for (const double rate : hostRates)
        for (const int block : {16, 441, 512, 4096})
            for (int channels = 1; channels <= 2; ++channels)
                for (int variant = 0; variant < 12; ++variant)
                {
                    UserSettings settings;
                    settings.oversampling = variant % 3;
                    settings.lookaheadOn = (variant / 3) % 2 == 1;
                    settings.lookaheadMs = settings.lookaheadOn ? 5.f : 0.f;
                    const bool byHost = variant >= 6;
                    settings.bypass = !byHost;
                    settings.style = static_cast<Style>(variant % adig::styleCount);
                    adig::path::PathState state;
                    adig::path::prepare(state, rate, block);
                    const int length = lengthFor(rate, block) + 2048;
                    const Audio input = makeAudio(length, seed++, false);
                    Audio audio = input;
                    runPath(state, settings, audio, length, block, channels, 0, false, byHost, false);
                    const int latency = adig::path::latencySamples(state, settings);
                    bool same = latency >= 0 && latency < length;
                    for (int c = 0; same && c < channels; ++c)
                        for (int i = 0; same && i < length; ++i)
                        {
                            const float want = i < latency ? 0.f : input.main[static_cast<std::size_t>(c)][static_cast<std::size_t>(i - latency)];
                            same = audio.main[static_cast<std::size_t>(c)][static_cast<std::size_t>(i)] == want;
                        }
                    expect(same, "bypassed output is not the input delayed by the reported latency: " +
                                     describe(settings, rate, block, channels, 0) + (byHost ? " (host bypass)" : ""));
                }
}

// 3. After reset the path behaves as a newly prepared one.
void checkPathReset()
{
    std::uint32_t seed = 9000;
    for (const double rate : hostRates)
        for (int style = 0; style < adig::styleCount; ++style)
            for (int variant = 0; variant < 3; ++variant)
            {
                UserSettings settings;
                settings.style = static_cast<Style>(style);
                if (variant >= 1)
                {
                    settings.lookaheadOn = true;
                    settings.lookaheadMs = 2.f;
                    settings.oversampling = variant;
                    settings.expertMode = true;
                    settings.keyHighPassHz = 200.f;
                    settings.dryAmplitude = .25f;
                }
                const int block = 256, length = lengthFor(rate, block) * 2;
                const Audio first = makeAudio(length, seed++, false), second = makeAudio(length, seed++, false);
                adig::path::PathState used, fresh;
                adig::path::prepare(used, rate, block);
                adig::path::prepare(fresh, rate, block);
                Audio scratch = first;
                runPath(used, settings, scratch, length, block, 2, 2, true, false, false);
                adig::path::reset(used);
                Audio a = second, b = second;
                runPath(used, settings, a, length, block, 2, 2, false, false, false);
                runPath(fresh, settings, b, length, block, 2, 2, false, false, false);
                expect(a.main[0] == b.main[0] && a.main[1] == b.main[1],
                       "after reset the path does not behave as a new one: " + describe(settings, rate, block, 2, 2));
                // A broken sample from upstream must not outlive a reset.
                Audio broken = first;
                broken.main[0][100] = std::nanf("");
                broken.key[1][200] = INFINITY;
                runPath(used, settings, broken, length, block, 2, 2, false, false, false);
                adig::path::reset(used);
                Audio after = second;
                runPath(used, settings, after, length, block, 2, 2, false, false, false);
                expect(allFinite(after.main[0]) && allFinite(after.main[1]),
                       "a non-finite input sample outlived reset: " + describe(settings, rate, block, 2, 2));
            }
}

// 4. The gain computer on its own, at every rate the path may run it at.
void checkGainComputer()
{
    std::uint32_t seed = 20000;
    for (const double hostRate : hostRates)
        for (const int factor : {1, 2, 4})
            for (const int block : {16, 441, 512, 4096})
                for (int channels = 1; channels <= 2; ++channels)
                {
                    const double rate = hostRate * factor;
                    adig::gain::GainState state, other;
                    adig::gain::prepare(state, rate, block);
                    adig::gain::prepare(other, hostRate * (factor == 4 ? 1 : factor * 2), block);
                    const int length = lengthFor(rate, block);
                    Dice dice(seed);
                    for (int n = 0; n < adig::styleCount + 6; ++n)
                    {
                        UserSettings settings;
                        if (n >= adig::styleCount)
                            settings = randomSettings(dice);
                        else
                            settings.style = static_cast<Style>(n);
                        const Audio audio = makeAudio(length, seed++, true);
                        std::array<std::vector<float>, 2> gains;
                        for (auto &g : gains)
                            g.assign(static_cast<std::size_t>(length), -1.f);
                        for (int first = 0; first < length; first += block)
                        {
                            const int count = std::min(block, length - first);
                            const float *trigger[2]{audio.key[0].data() + first, channels > 1 ? audio.key[1].data() + first : nullptr};
                            float *out[2]{gains[0].data() + first, channels > 1 ? gains[1].data() + first : nullptr};
                            adig::gain::process(state, settings, trigger, out, channels, count, n % 3 == 1 && (first / block) % 2 == 0);
                            ++calls;
                        }
                        bool ok = true;
                        for (int c = 0; c < channels; ++c)
                            for (const float g : gains[static_cast<std::size_t>(c)])
                                ok = ok && std::isfinite(g) && g >= 0.f;
                        char where[160];
                        std::snprintf(where, sizeof where, "rate %.0f block %d channels %d style %d", rate, block, channels,
                                      static_cast<int>(settings.style));
                        expect(ok, std::string("gain not finite or negative: ") + where);
                        if (n % 4 == 3)
                        {
                            adig::gain::carryHistory(state, other);
                            adig::gain::carryHistory(other, state);
                            adig::gain::reset(other);
                        }
                    }
                    // After reset the gain computer behaves as a newly prepared one.
                    UserSettings settings;
                    settings.style = static_cast<Style>(seed % adig::styleCount);
                    adig::gain::GainState fresh;
                    adig::gain::prepare(fresh, rate, block);
                    adig::gain::reset(state);
                    const Audio audio = makeAudio(length, seed++, false);
                    std::array<std::vector<float>, 2> a, b;
                    for (int c = 0; c < 2; ++c)
                    {
                        a[static_cast<std::size_t>(c)].assign(static_cast<std::size_t>(length), -1.f);
                        b[static_cast<std::size_t>(c)].assign(static_cast<std::size_t>(length), -1.f);
                    }
                    for (int first = 0; first < length; first += block)
                    {
                        const int count = std::min(block, length - first);
                        const float *trigger[2]{audio.key[0].data() + first, channels > 1 ? audio.key[1].data() + first : nullptr};
                        float *outA[2]{a[0].data() + first, channels > 1 ? a[1].data() + first : nullptr};
                        float *outB[2]{b[0].data() + first, channels > 1 ? b[1].data() + first : nullptr};
                        adig::gain::process(state, settings, trigger, outA, channels, count, false);
                        adig::gain::process(fresh, settings, trigger, outB, channels, count, false);
                    }
                    expect(a[0] == b[0] && (channels == 1 || a[1] == b[1]), "after reset the gain computer does not behave as a new one");
                }
}

// 5. The two display functions.
void checkDisplayFunctions()
{
    const auto corners = cornerSettings();
    Dice dice(777);
    bool curveOk = true, filterOk = true;
    for (std::size_t n = 0; n < corners.size() + 200; ++n)
    {
        const UserSettings settings = n < corners.size() ? corners[n] : randomSettings(dice);
        for (int step = 0; step <= 264; ++step)
        {
            const float level = -120.f + .5f * static_cast<float>(step);
            curveOk = curveOk && std::isfinite(adig::gain::staticGainDb(settings, level, false)) &&
                      std::isfinite(adig::gain::staticGainDb(settings, level, true));
        }
        for (const double rate : hostRates)
            for (int step = 0; step <= 120; ++step)
            {
                const float frequency = 5.f * std::pow(6000.f, static_cast<float>(step) / 120.f);
                const float response = adig::path::keyFilterResponseDb(settings, rate, frequency);
                filterOk = filterOk && !std::isnan(response) && response < 100.f;
            }
    }
    expect(curveOk, "staticGainDb is not finite somewhere between -120 and +12 dB");
    expect(filterOk, "keyFilterResponseDb is not a number somewhere between 5 Hz and 30 kHz");
}
} // namespace

int main()
{
    checkPathEverywhere();
    checkBypassDelay();
    checkPathReset();
    checkGainComputer();
    checkDisplayFunctions();
    if (failures != 0)
    {
        std::printf("ADI-G interface checks: %d FAILED\n", failures);
        return 1;
    }
    std::printf("ADI-G interface checks passed (%lld process calls; rates 44.1/48/96 kHz, blocks 16 to 4096, mono and "
                "stereo, with and without a key bus)\n",
                calls);
    return 0;
}
