// The Guitar style of the gain computer of ADI-G. Owned by the builder of the
// Guitar style (see GateGainGuitar.h and ROUND2.md).
//
// What the recordings show this style to be, stage by stage (every number is
// in GateGainGuitarFitted.inc, written by fit/guitar/pipeline.py):
//
//  1. Peak. Each trigger channel is rectified on its own and the loudest
//     sample of the last (1 + 0.06 x Hold) ms is taken (the peak).
//  2. Envelope. A linear amplitude that follows the peak: up with a time
//     constant that grows with Attack, down quickly with a time constant
//     that grows with Hold. On a low tone it falls back between the crests,
//     which is why low tones read lower than their crest.
//  3. Level. The detected level is the envelope while the envelope rises
//     past it; otherwise it falls toward the envelope, the more slowly the
//     louder the envelope still is (the "natural decay" of the style).
//  4. Static law. The level in dB gives the gain the gate aims at: 0 dB from
//     the threshold up, below it a straight line with the slope Ratio - 1,
//     bent by Knee, never under -Range. The level is never taken lower than
//     -180 dBFS, so in digital silence a gate with a small Ratio and a large
//     Range stands above -Range.
//  5. Gain. The aim is followed in dB by one pole: up with a time constant
//     that grows with Attack, down with one that grows with Release.
//
// Every pole's factor exp(-dt / tau) is kept in single precision (keptPole).
//
// Two channels: every trigger channel has its own peak, envelope and level.
// A channel's gain is made from the louder of its own level and the other
// channel's, each weighted by that channel's Key Mix, times its Key Level
// (both only with Expert Mode on; otherwise the two are fully linked). So Key
// Level moves the level the law sees and not what the detector is fed.
// A held MIDI note (MIDI Trigger on) sets the aim to 0 dB at once; the gain
// then opens and, after the note, closes with its own two time constants.
//
// Controls moved while audio plays: Attack, Release and Hold act from the next
// sample on. Threshold, Ratio, Range and Knee glide to the new value in a
// straight line, 20 ms long for a large step and up to 140 ms for a small one
// (the recordings changed during playback give the length for eleven steps).
// The Style control moved to this style starts it as a new instance (enter).
#include "GateGainGuitar.h"
#include "GateGain.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace adig::gain::guitar
{
namespace
{
struct Number
{
    const char *name;
    double value;
};

Number numbers[] = {
#include "GateGainGuitarFitted.inc"
};
constexpr int numberCount = static_cast<int>(sizeof(numbers) / sizeof(numbers[0]));

double number(const char *name) noexcept
{
    for (const Number &n : numbers)
        if (std::strcmp(n.name, name) == 0)
            return n.value;
    return 0.0;
}

constexpr int glidePoints = 6; // steps per control with a measured glide length, at most

// The numbers by meaning, looked up once (and again after a tool changed one).
struct Fit
{
    double peakWindowBaseMs, peakWindowPerHold; // the peak is the loudest sample of the last base + factor * Hold
    double envFallBaseMs, envFallPerHold;       // envelope down: (base + factor * Hold) / ln 10
    double levelRiseBaseMs, levelRisePerAttack; // envelope up: (base + factor * Attack) / ln 10
    double levelFallBaseMs, levelFallRefDb;     // level down: base * (1 + envelope / ref) / ln 10
    double gainRiseBaseMs, gainRisePerAttack;   // gain up: (base + factor * Attack) / ln 10
    double gainFallMinMs, gainFallAddMs;        // gain down: max(min, Release + add) / ln 10
    double kneeGain;                            // the knee (see bentLine)
    double levelFloorDb;                        // the law never sees a level under this one (digital silence)
    // A changed control of the law glides for a time that depends on the size
    // of the step: `long` for the smallest step, never under `short`, and in
    // between the lengths measured for the steps listed per control
    // (Threshold, Ratio, Range, Knee), joined as said at glideMs.
    double glideShortMs, glideLongMs;
    double glideStep[4][glidePoints], glideMs[4][glidePoints];
    int glideCount[4];
    bool valid = false;
};
Fit fit;

void readFit() noexcept
{
    fit.peakWindowBaseMs = number("peakWindowBaseMs");
    fit.peakWindowPerHold = number("peakWindowPerHold");
    fit.envFallBaseMs = number("envFallBaseMs");
    fit.envFallPerHold = number("envFallPerHold");
    fit.levelRiseBaseMs = number("levelRiseBaseMs");
    fit.levelRisePerAttack = number("levelRisePerAttack");
    fit.levelFallBaseMs = number("levelFallBaseMs");
    fit.levelFallRefDb = number("levelFallRefDb");
    fit.gainRiseBaseMs = number("gainRiseBaseMs");
    fit.gainRisePerAttack = number("gainRisePerAttack");
    fit.gainFallMinMs = number("gainFallMinMs");
    fit.gainFallAddMs = number("gainFallAddMs");
    fit.kneeGain = number("kneeGain");
    fit.levelFloorDb = number("levelFloorDb");
    fit.glideShortMs = number("glideShortMs");
    fit.glideLongMs = number("glideLongMs");
    static const char *const control[4] = {"Threshold", "Ratio", "Range", "Knee"};
    for (int k = 0; k < 4; ++k)
    {
        fit.glideCount[k] = 0;
        for (int i = 0; i < glidePoints; ++i)
        {
            char name[48];
            std::snprintf(name, sizeof(name), "glide%sStep%d", control[k], i + 1);
            const double step = number(name);
            std::snprintf(name, sizeof(name), "glide%sMs%d", control[k], i + 1);
            const double ms = number(name);
            if (!(step > 0.0) || !(ms > 0.0))
                break;
            fit.glideStep[k][i] = step;
            fit.glideMs[k][i] = ms;
            fit.glideCount[k] = i + 1;
        }
    }
    fit.valid = true;
}

const Fit &theFit() noexcept
{
    if (!fit.valid)
        readFit();
    return fit;
}

// Filled before main runs, so the audio thread never writes it.
[[maybe_unused]] const bool fitReady = (readFit(), true);

constexpr double ln10 = 2.302585092994046;
constexpr double ln10over20 = 0.11512925464970228;
// The steepest slope the law can have: that of the largest Ratio the control
// offers (100:1). A wide knee never bends the line more steeply than that.
constexpr double steepestSlope = 99.0;


// The coefficient of one pole whose time constant is `ms` / ln 10. The pole's
// factor exp(-dt / tau) is held in single precision: the recordings show the
// time constants of the slow poles off by exactly that rounding (Attack 100 ms
// reads 2006.99 for 2005, Attack 1000 ms about 0.6 % long, Release 1000 ms
// reads 1004.7 for 1005: fit/guitar/README.md). The level's fall, whose time
// constant moves with the envelope, is kept the same way, sample by sample:
// with it the closing after a section agrees to 0.00002 dB, without to 0.005.
inline double keptPole(double x) noexcept // x = dt / tau
{
    const float keep = static_cast<float>(std::exp(-x));
    return 1.0 - static_cast<double>(keep);
}

inline double poleLn10(double ms, double sampleRate) noexcept
{
    if (!(ms > 1.0e-9))
        return 1.0;
    return keptPole(1000.0 * ln10 / (ms * sampleRate));
}

// How far the law has moved away from "no change" for a level `d` dB under the
// threshold (d > 0), with slope m and knee width w.
inline double bentLine(double d, double m, double w, const Fit &f) noexcept
{
    if (d <= 0.0)
        return 0.0;
    if (w <= 1.0e-6)
        return m * d;
    const double steep = std::min(std::max(steepestSlope, m), m + m * m * w / f.kneeGain);
    if (d < w)
        return steep * d * d / (2.0 * w);
    return steep * (d - 0.5 * w);
}

// The longest peak window the queues are sized for, in seconds.
constexpr double maxPeakWindowSeconds = 0.05;

// Adds the value of this sample and returns the loudest of the last `length`
// samples. The queue's size is a power of two (see prepare), so positions wrap
// with a mask.
inline double pushPeak(ChannelState &c, double v, long long length) noexcept
{
    const int cap = static_cast<int>(c.queueValue.size());
    if (cap == 0)
        return v;
    const int mask = cap - 1;
    double *value = c.queueValue.data();
    long long *index = c.queueIndex.data();
    const long long n = c.clock++;
    int head = c.queueHead, count = c.queueCount;
    while (count > 0 && value[(head + count - 1) & mask] <= v)
        --count;
    if (count == cap) // cannot happen while length <= cap; keep the newest
    {
        head = (head + 1) & mask;
        --count;
    }
    const int pos = (head + count) & mask;
    value[pos] = v;
    index[pos] = n;
    ++count;
    while (count > 1 && index[head] <= n - length)
    {
        head = (head + 1) & mask;
        --count;
    }
    c.queueHead = head;
    c.queueCount = count;
    return value[head];
}

inline void clearChannel(ChannelState &c) noexcept
{
    c.queueHead = c.queueCount = 0;
    c.clock = 0;
    c.peak = c.env = c.level = 0.0;
    c.gainDb = 0.0;
    c.lastGainDb = 1.0e30;
    c.lastGain = 1.f;
}

struct Law
{
    double threshold = 0.0, slope = 0.0, range = 0.0, knee = 0.0;
};

inline Law lawOf(const UserSettings &s) noexcept
{
    Law l;
    l.range = std::clamp(static_cast<double>(s.rangeDb), 0.0, 100.0);
    l.knee = std::clamp(static_cast<double>(s.kneeDb), 0.0, 30.0);
    l.threshold = s.thresholdDb;
    l.slope = std::max(0.0, static_cast<double>(s.ratio) - 1.0);
    return l;
}

// The law controls, in the order of State::glide.
enum { glideThreshold = 0, glideRatio = 1, glideRange = 2, glideKnee = 3 };

inline Law lawOf(const Glide *g) noexcept
{
    Law l;
    l.threshold = g[glideThreshold].value;
    l.slope = std::max(0.0, g[glideRatio].value - 1.0);
    l.range = g[glideRange].value;
    l.knee = g[glideKnee].value;
    return l;
}

// Points the four glides at the settings. A new instance, and a style that
// has just been switched to, take the values at once; a control moved while
// audio plays goes there in a straight line whose length depends on how far
// it has to go (glideMs).
// How long control k glides for a step of `distance` (in the control's own
// unit), in ms. The recordings give the length for a few steps per control;
// small steps take long, large ones short. Between the measured steps the
// rate 1 / length is taken as a straight line over the square of the step
// (the one simple form the measured lengths come near, see fit/guitar/README.md),
// from 1 / long at no step at all through the measured points, and on past the
// last one with the last slope until the shortest length is reached.
inline double glideMs(const Fit &f, int k, double distance) noexcept
{
    const double square = distance * distance;
    double x0 = 0.0, y0 = 1.0 / f.glideLongMs, slope = 0.0;
    for (int i = 0; i < f.glideCount[k]; ++i)
    {
        const double x1 = f.glideStep[k][i] * f.glideStep[k][i], y1 = 1.0 / f.glideMs[k][i];
        if (x1 > x0)
            slope = (y1 - y0) / (x1 - x0);
        if (square <= x1)
            return std::max(f.glideShortMs, 1.0 / (y0 + slope * (square - x0)));
        x0 = x1;
        y0 = y1;
    }
    return std::max(f.glideShortMs, 1.0 / std::max(y0 + slope * (square - x0), 1.0e-9));
}

inline bool aimGlides(State &own, const UserSettings &s, const Fit &f, double sampleRate, bool jump) noexcept
{
    const double target[4] = {static_cast<double>(s.thresholdDb), std::max(1.0, static_cast<double>(s.ratio)),
                              std::clamp(static_cast<double>(s.rangeDb), 0.0, 100.0), std::clamp(static_cast<double>(s.kneeDb), 0.0, 30.0)};
    bool moving = false;
    for (int k = 0; k < 4; ++k)
    {
        Glide &g = own.glide[k];
        if (jump || !(target[k] == target[k]))
        {
            g.value = g.target = target[k] == target[k] ? target[k] : g.value;
            g.step = 0.0;
            g.left = 0;
        }
        else if (target[k] != g.target)
        {
            const double distance = target[k] - g.value;
            const double ms = glideMs(f, k, distance);
            g.target = target[k];
            g.left = std::max<long long>(1, std::llround(0.001 * ms * sampleRate));
            g.step = distance / static_cast<double>(g.left);
        }
        moving = moving || g.left > 0;
    }
    own.glideSet = true;
    return moving;
}

// One sample further along the glides; false once all four have arrived.
inline bool stepGlides(Glide *glide) noexcept
{
    bool moving = false;
    for (int k = 0; k < 4; ++k)
    {
        Glide &g = glide[k];
        if (g.left > 0)
        {
            --g.left;
            g.value = g.left == 0 ? g.target : g.value + g.step;
            moving = moving || g.left > 0;
        }
    }
    return moving;
}

// The gain in dB the gate aims at for a detected level.
inline double aimDb(const Law &l, const Fit &f, double levelDb) noexcept
{
    if (l.range <= 0.0 || l.slope <= 0.0)
        return 0.0;
    return std::max(-l.range, -bentLine(l.threshold - levelDb, l.slope, l.knee, f));
}
} // namespace

const char *toolParameterName(int index) noexcept
{
    return index >= 0 && index < numberCount ? numbers[index].name : nullptr;
}

double toolParameter(const char *name) noexcept { return number(name); }

bool setToolParameter(const char *name, double value) noexcept
{
    for (Number &n : numbers)
        if (std::strcmp(n.name, name) == 0)
        {
            n.value = value;
            readFit();
            return true;
        }
    return false;
}

double lookBackSeconds() noexcept { return 0.0; }

void prepare(GainState &state, double sampleRate, int)
{
    const double fs = sampleRate > 1.0 ? sampleRate : 48000.0;
    size_t cap = 16; // a power of two that holds the longest peak window
    while (static_cast<double>(cap) < maxPeakWindowSeconds * fs + 2.0)
        cap *= 2;
    for (auto &c : state.guitar.channel)
    {
        c.queueValue.assign(cap, 0.0);
        c.queueIndex.assign(cap, 0);
    }
}

void reset(GainState &state) noexcept
{
    for (auto &c : state.guitar.channel)
        clearChannel(c);
    state.guitar.started = false;
    state.guitar.glideSet = false;
}

void carryHistory(const GainState &from, GainState &to) noexcept
{
    // Levels and the gain are kept in rate-free units and carry as they are;
    // the peak window starts again from the peak it held.
    to.guitar.started = from.guitar.started;
    // A glide under way goes on: the same line, counted in the new rate's samples.
    to.guitar.glideSet = from.guitar.glideSet;
    for (int k = 0; k < 4; ++k)
    {
        Glide g = from.guitar.glide[k];
        if (g.left > 0 && from.sampleRate > 0.0)
        {
            const long long left = std::max<long long>(1, std::llround(static_cast<double>(g.left) * to.sampleRate / from.sampleRate));
            g.step = (g.target - g.value) / static_cast<double>(left);
            g.left = left;
        }
        to.guitar.glide[k] = g;
    }
    for (int ch = 0; ch < maxChannels; ++ch)
    {
        const ChannelState &a = from.guitar.channel[ch];
        ChannelState &b = to.guitar.channel[ch];
        clearChannel(b);
        b.peak = a.peak;
        b.env = a.env;
        b.level = a.level;
        b.gainDb = a.gainDb;
        if (a.peak > 0.0)
            pushPeak(b, a.peak, 1);
    }
}

void enter(GainState &state) noexcept
{
    // The reference starts this style as a new instance when the Style control
    // is moved to it while audio plays: in cla_base_live_style (drums, Style
    // going from Vocal to Guitar in mid-file) the gain is at -50.0 dB on the
    // first sample after the change although it was 0 dB before it, and from
    // there on it is, sample for sample, the gain of a new instance started at
    // that sample. So nothing is taken from the style before.
    State &own = state.guitar;
    for (auto &c : own.channel)
        clearChannel(c);
    own.started = false;  // the next block starts closed, as after prepare
    own.glideSet = false; // and takes the settings as they are
}

void leave(GainState &state) noexcept
{
    const State &own = state.guitar;
    for (int ch = 0; ch < maxChannels; ++ch)
    {
        GainChannel &shared = state.channel[ch];
        const ChannelState &c = own.channel[ch];
        shared.env = c.peak;
        shared.env2 = c.level;
        shared.linear = false;
        shared.sA = shared.out = c.gainDb;
        shared.lastOut = 1.0e30;
        shared.open = c.gainDb >= -1.0e-9;
        shared.attWait = 0.0;
    }
}

void process(GainState &state, const UserSettings &settings, const float *const *trigger, float *const *gain,
             int numChannels, int numSamples, bool notesHeld) noexcept
{
    numChannels = std::clamp(numChannels, 0, maxChannels);
    if (numSamples <= 0 || numChannels == 0)
        return;

    const Fit &f = theFit();
    State &own = state.guitar;
    const double fs = state.sampleRate;
    const bool newInstance = state.fresh || !own.started;
    bool gliding = aimGlides(own, settings, f, fs, newInstance || !own.glideSet);
    Law law = lawOf(own.glide);

    // The times as the controls give them; a value that is not a number counts as the shortest.
    const auto time = [](float ms, double longest) noexcept { return ms == ms ? std::clamp(static_cast<double>(ms), 0.0, longest) : 0.0; };
    const double att = time(settings.attackMs, 1000.0);
    const double rel = time(settings.releaseMs, 5000.0);
    const double hold = time(settings.holdMs, 250.0);

    const long long queueRoom = std::max<long long>(1, static_cast<long long>(own.channel[0].queueValue.size()) - 1);
    // The window holds the samples of the last (base + factor * Hold) ms, both
    // ends counted. A Hold that makes this a whole number of samples (0, 50,
    // 100, 250 ms at 48 kHz) must not lose a sample to the last digit of the
    // control's value (a host hands over 99.99999 for 100): hence the small
    // allowance, a thousandth of a sample.
    const long long window = std::clamp<long long>(
        static_cast<long long>(std::floor(0.001 * std::min(f.peakWindowBaseMs + f.peakWindowPerHold * hold, 1000.0 * maxPeakWindowSeconds) * fs + 1.0e-3)) + 1,
        1, queueRoom);
    const double envFall = poleLn10(f.envFallBaseMs + f.envFallPerHold * hold, fs);
    const double envRise = poleLn10(f.levelRiseBaseMs + f.levelRisePerAttack * att, fs);
    const double levelFallX = 1000.0 * ln10 / (std::max(1.0e-6, f.levelFallBaseMs) * fs); // dt / tau at envelope 0
    const double levelFallRef = std::exp(ln10over20 * -f.levelFallRefDb);                // 1 / ref
    const double gainRise = poleLn10(f.gainRiseBaseMs + f.gainRisePerAttack * att, fs);
    const double gainFall = poleLn10(std::max(f.gainFallMinMs, rel + f.gainFallAddMs), fs);

    bool flat = law.range <= 0.0 || law.slope <= 0.0; // the gate does nothing
    const double levelFloor = std::exp(ln10over20 * f.levelFloorDb);
    const bool midiOpen = notesHeld && settings.midiTrigger;

    // Key Mix and Key Level: only with Expert Mode on; otherwise fully linked.
    double ownWeight[maxChannels] = {1.0, 1.0}, otherWeight[maxChannels] = {1.0, 1.0}, keyLevel[maxChannels] = {1.0, 1.0};
    if (settings.expertMode)
    {
        const double mixL = std::clamp(static_cast<double>(settings.keyMixLeft), -1.0, 1.0);
        const double mixR = std::clamp(static_cast<double>(settings.keyMixRight), -1.0, 1.0);
        ownWeight[0] = std::clamp(1.0 - mixL, 0.0, 1.0);
        otherWeight[0] = std::clamp(1.0 + mixL, 0.0, 1.0);
        ownWeight[1] = std::clamp(1.0 + mixR, 0.0, 1.0);
        otherWeight[1] = std::clamp(1.0 - mixR, 0.0, 1.0);
        keyLevel[0] = std::exp(ln10over20 * std::clamp(static_cast<double>(settings.keyLevelLeftDb), -36.0, 36.0));
        keyLevel[1] = std::exp(ln10over20 * std::clamp(static_cast<double>(settings.keyLevelRightDb), -36.0, 36.0));
    }

    if (newInstance)
    {
        // A new instance starts as settled on digital silence.
        state.fresh = false;
        own.started = true;
        for (auto &c : own.channel)
        {
            clearChannel(c);
            c.gainDb = flat ? 0.0 : aimDb(law, f, f.levelFloorDb);
        }
    }

    // The detectors, one per trigger channel, then the gain of each channel
    // from the levels it listens to.
    ChannelState &c0 = own.channel[0];
    ChannelState &c1 = own.channel[numChannels > 1 ? 1 : 0];
    const bool two = numChannels > 1;
    double linked[maxChannels] = {0.0, 0.0}, lastLinked[maxChannels] = {-1.0, -1.0}, linkedDb[maxChannels] = {f.levelFloorDb, f.levelFloorDb};
    bool lawMoved = false;
    for (int i = 0; i < numSamples; ++i)
    {
        if (lawMoved)
        {
            // A control of the law is on its way: the law of this sample.
            law = lawOf(own.glide);
            flat = law.range <= 0.0 || law.slope <= 0.0;
            lawMoved = false;
        }

        for (int ch = 0; ch < numChannels; ++ch)
        {
            ChannelState &c = own.channel[ch];
            // 1. The rectified trigger and its peak.
            double a = std::fabs(static_cast<double>(trigger[ch][i]));
            if (!(a <= 1.0e9)) // not finite or absurd
                a = a != a ? 0.0 : 1.0e9;
            const double peak = pushPeak(c, a, window);

            // 2. The envelope.
            double env = c.env;
            env += (peak - env) * (peak > env ? envRise : envFall);
            if (env < 1.0e-30)
                env = 0.0;

            // 3. The level.
            double level = c.level;
            if (env >= level)
                level = env;
            else
                level += (env - level) * keptPole(levelFallX / (1.0 + env * levelFallRef));
            if (level < 1.0e-30) // far under the level the law still tells apart: no creeping toward tiny numbers
                level = 0.0;
            c.peak = peak;
            c.env = env;
            c.level = level;
        }

        // Key Mix and Key Level act on the detected levels: a channel
        // listens to the louder of its own level and the other one, each
        // weighted by its mix, and Key Level shifts what it hears.
        if (two)
        {
            linked[0] = keyLevel[0] * std::max(c0.level * ownWeight[0], c1.level * otherWeight[0]);
            linked[1] = keyLevel[1] * std::max(c1.level * ownWeight[1], c0.level * otherWeight[1]);
        }
        else
            linked[0] = keyLevel[0] * c0.level;

        for (int ch = 0; ch < numChannels; ++ch)
        {
            ChannelState &c = own.channel[ch];
            // 4. The law. A held MIDI note opens the gate whatever the level.
            double aim = 0.0;
            if (!flat && !midiOpen)
            {
                if (linked[ch] != lastLinked[ch])
                {
                    lastLinked[ch] = linked[ch];
                    linkedDb[ch] = 8.685889638065035 * std::log(std::max(linked[ch], levelFloor));
                }
                aim = linkedDb[ch] >= law.threshold ? 0.0 : aimDb(law, f, linkedDb[ch]);
            }

            // 5. The gain.
            double g = c.gainDb;
            g += (aim - g) * (aim > g ? gainRise : gainFall);
            if (g > -1.0e-12)
                g = 0.0;
            c.gainDb = g;
            if (g != c.lastGainDb)
            {
                c.lastGainDb = g;
                c.lastGain = static_cast<float>(std::exp(ln10over20 * g));
            }
            // Exactly 1 where the gate does nothing, once the gain has got there
            // (a Range gliding to 0 dB is followed by the opening pole first).
            gain[ch][i] = flat && g == 0.0 ? 1.f : c.lastGain;
        }

        // The sample of the change still has the old value; the line is at
        // its end after as many samples as it is long.
        if (gliding)
        {
            gliding = stepGlides(own.glide);
            lawMoved = true;
        }
    }
}

float staticGainDb(const UserSettings &settings, float levelDb, bool) noexcept
{
    const Law l = lawOf(settings);
    if (levelDb >= l.threshold)
        return 0.f;
    return static_cast<float>(aimDb(l, theFit(), levelDb));
}
} // namespace adig::gain::guitar
