// The gain computer of ADI-G.
//
// How it works, per processed channel and per sample:
//
//  1. Detector. The trigger is rectified (after Key Mix and Key Level) and
//     followed by a peak follower with a very short rise and a short fall.
//     The loudest value of the follower over a short look-back window is the
//     detected level, so a steady tone gives a steady level.
//  2. Static law. The detected level in dB is turned into the value the gate
//     aims at: a straight line below the threshold with the slope Ratio - 1,
//     bent by Knee, limited by Range below and by a fixed offset above. A
//     gate whose key has reached the threshold stays open until the level is
//     well below the threshold.
//  3. Timing, first pole. The aim is smoothed in dB with one pole whose time
//     constant is the attack on the way up and the release on the way down
//     (fast while it has far to go, slower over the last few dB).
//     Its value may stand above "fully open" (0 dB): that is why a gate opens
//     in finite time and waits a little before it closes.
//  4. The value is cut off at 0 dB, and a second pole smooths it on the way
//     down (in some styles also, with another time constant, on the way up).
//
// Upward and Ducking use the same chain with the law turned round (it rises
// above the threshold; Ducking's result is a reduction).
//
// Every number of the chain is measured from the reference's recordings and
// lives in GateGainFitted.inc (written by fit/pipeline.py).
//
// Round 2: this file holds the chain for Classic and Ducking and hands the
// four other styles to their own files (GateGainClean, GateGainVocal,
// GateGainGuitar, GateGainUpward: a header, a source and a file of numbers
// each). It is frozen: nobody changes it in round 2. See ROUND2.md.
#include "GateGain.h"
#include "GateGainFit.h"
#include <algorithm>
#include <cmath>
#include <cstddef>

namespace adig::gain
{
namespace
{
StyleFit fits[2] = { // Classic, Ducking
#include "GateGainFitted.inc"
};

inline StyleFit &fitOf(Style s) noexcept { return fits[s == Style::ducking ? 1 : 0]; }

constexpr double ln10over20 = 0.11512925464970228;
constexpr double silenceDb = -400.0;

inline int styleIndex(Style s) noexcept { return std::clamp(static_cast<int>(s), 0, styleCount - 1); }

// Value of a table at control value x: straight lines between the measured
// points. (The laws found so far are straight lines in the control value:
// Classic's opening pole is Attack / ln 10, its closing pole a constant plus
// Release / ln 10, its look-back window a constant plus half of Hold.)
template <std::size_t S> float tableAt(const float (&grid)[S], const float (&table)[S], float x) noexcept
{
    constexpr int N = static_cast<int>(S);
    if (!(x > grid[0]))
        return table[0];
    if (x >= grid[N - 1])
        return table[N - 1];
    int i = 1;
    while (i < N - 1 && x > grid[i])
        ++i;
    const float t = (x - grid[i - 1]) / (grid[i] - grid[i - 1]);
    return table[i - 1] + t * (table[i] - table[i - 1]);
}

// How far the law has moved away from "no change" for a level `d` dB on the
// acting side of the threshold (d > 0), with slope m and knee width w.
inline double bentLine(double d, double m, double w, const StyleFit &f) noexcept
{
    if (d <= 0.0)
        return 0.0;
    if (w <= 1.0e-6)
        return m * d;
    const double steep = std::min(std::max(static_cast<double>(f.kneeMaxSlope), m), m + m * m * w / f.kneeGain);
    if (d < w)
        return steep * d * d / (2.0 * w);
    return steep * (d - 0.5 * w);
}

// The distance d at which bentLine reaches y (y >= 0).
inline double bentLineInverse(double y, double m, double w, const StyleFit &f) noexcept
{
    if (y <= 0.0 || m <= 0.0)
        return 0.0;
    if (w <= 1.0e-6)
        return y / m;
    const double steep = std::min(std::max(static_cast<double>(f.kneeMaxSlope), m), m + m * m * w / f.kneeGain);
    const double atEnd = steep * 0.5 * w;
    return y < atEnd ? std::sqrt(2.0 * w * y / steep) : y / steep + 0.5 * w;
}

struct Law
{
    bool gate = true;      // true: the four gate styles; false: Upward and Ducking
    bool inverted = false; // Ducking: the result is a reduction
    double threshold = 0.0, slope = 0.0, range = 0.0, knee = 0.0;
};

inline Law lawOf(const UserSettings &s) noexcept
{
    Law l;
    l.range = std::clamp(static_cast<double>(s.rangeDb), 0.0, 100.0);
    l.knee = std::clamp(static_cast<double>(s.kneeDb), 0.0, 30.0);
    if (s.style == Style::upward)
    {
        l.gate = false;
        l.threshold = s.upwardThresholdDb;
        l.slope = std::max(0.0, static_cast<double>(s.upwardRatio) - 1.0);
    }
    else
    {
        l.gate = s.style != Style::ducking;
        l.inverted = s.style == Style::ducking;
        l.threshold = s.thresholdDb;
        l.slope = std::max(0.0, static_cast<double>(s.ratio) - 1.0);
    }
    return l;
}

// The value the first pole aims at, in dB as "amount of signal present".
// Gates: from -Range (closed) up to `top` (0 dB is fully open, the rest stands
// above). Upward and Ducking: from 0 (nothing) to +Range.
inline double aimDb(const Law &l, const StyleFit &f, double levelDb, double top) noexcept
{
    if (l.range <= 0.0 || l.slope <= 0.0)
        return l.gate ? top : 0.0;
    if (l.gate)
    {
        const double above = levelDb > l.threshold ? l.slope * (levelDb - l.threshold) : 0.0;
        const double floor = -l.range + std::min(static_cast<double>(f.floorLiftDb), l.range);
        const double lead = f.kneeLead * l.knee;
        return std::clamp(f.offsetDb + above - bentLine(l.threshold - levelDb + lead, l.slope, l.knee, f), floor, top);
    }
    return std::clamp(f.offsetDb + bentLine(levelDb - l.threshold + f.kneeLead * l.knee, l.slope, l.knee, f), 0.0, l.range);
}

inline double coefficient(double tauMs, double sampleRate) noexcept
{
    if (!(tauMs > 1.0e-9))
        return 1.0;
    return 1.0 - std::exp(-1000.0 / (tauMs * sampleRate));
}

// One section of a high-pass (the usual bilinear form, exact at its corner).
struct SectionCoefficients
{
    double b0, b1, b2, a1, a2;
};

inline SectionCoefficients highPass(double cornerHz, double q, double sampleRate) noexcept
{
    const double w0 = 6.283185307179586 * std::min(cornerHz, 0.45 * sampleRate) / sampleRate;
    const double cs = std::cos(w0), alpha = std::sin(w0) / (2.0 * q), a0 = 1.0 + alpha;
    return {(1.0 + cs) * 0.5 / a0, -(1.0 + cs) / a0, (1.0 + cs) * 0.5 / a0, -2.0 * cs / a0, (1.0 - alpha) / a0};
}

inline double runSection(WeightSection &z, const SectionCoefficients &c, double x) noexcept
{
    const double y = c.b0 * x + z.z1;
    z.z1 = c.b1 * x - c.a1 * y + z.z2;
    z.z2 = c.b2 * x - c.a2 * y;
    return y;
}

inline void clearWindow(MaxWindow &w) noexcept
{
    w.head = 0;
    w.count = 0;
}

// Adds the value of sample `n` and returns the loudest of the last `length`
// samples. The queue's size is a power of two (see prepare), so positions wrap
// with a mask.
inline double pushWindow(MaxWindow &w, double v, long long n, long long length) noexcept
{
    const int cap = static_cast<int>(w.value.size());
    if (cap == 0)
        return v;
    const int mask = cap - 1;
    double *value = w.value.data();
    long long *index = w.index.data();
    int head = w.head, count = w.count;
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
    w.head = head;
    w.count = count;
    return value[head];
}
} // namespace

const StyleFit &styleFit(Style style) noexcept { return fitOf(style); }

void setStyleFitForTools(Style style, const StyleFit &fit) noexcept
{
    if (style == Style::classic || style == Style::ducking)
        fitOf(style) = fit;
}

float staticLawDb(const UserSettings &settings, float detectedLevelDb, bool open) noexcept
{
    const StyleFit &f = styleFit(settings.style);
    const Law l = lawOf(settings);
    double aim = std::min(aimDb(l, f, detectedLevelDb, 0.0), l.gate ? 0.0 : l.range);
    if (l.gate && open && detectedLevelDb >= l.threshold - f.hystDb)
        aim = 0.0;
    return static_cast<float>(l.inverted ? -aim : aim);
}

void prepare(GainState &state, double sampleRate, int maxBlock)
{
    state.sampleRate = sampleRate > 1.0 ? sampleRate : 48000.0;
    state.maxBlock = maxBlock;
    // The longest look-back window any style can ask for (never more than maxWindowSeconds).
    double longest = 0.0;
    for (const StyleFit &f : fits)
    {
        float a = 0.f, b = 0.f;
        for (float v : f.relWindowMs)
            a = std::max(a, v);
        for (float v : f.holdWindowExtraMs)
            b = std::max(b, v);
        longest = std::max(longest, 0.001 * static_cast<double>(a + b));
    }
    longest = std::max({longest, clean::lookBackSeconds(), vocal::lookBackSeconds(), guitar::lookBackSeconds(),
                        upward::lookBackSeconds()});
    longest = std::min(longest, maxWindowSeconds);
    size_t cap = 16; // a power of two that holds it
    while (static_cast<double>(cap) < longest * state.sampleRate + 2.0)
        cap *= 2;
    for (auto &c : state.channel)
    {
        c.window.value.assign(cap, 0.0);
        c.window.index.assign(cap, 0);
    }
    clean::prepare(state, state.sampleRate, maxBlock);
    vocal::prepare(state, state.sampleRate, maxBlock);
    guitar::prepare(state, state.sampleRate, maxBlock);
    upward::prepare(state, state.sampleRate, maxBlock);
    reset(state);
}

void reset(GainState &state) noexcept
{
    state.fresh = true;
    for (auto &row : state.weight)
        for (auto &z : row)
            z = WeightSection{};
    for (auto &c : state.channel)
    {
        clearWindow(c.window);
        c.linear = false;
        c.env = c.env2 = 0.0;
        c.lastLoudest = -1.0;
        c.lastLevelDb = silenceDb;
        c.clock = 0;
        c.attWait = 0.0;
        c.sA = c.out = 0.0;
        c.lastOut = 1.0e30;
        c.lastGain = 1.f;
        c.open = false;
    }
    state.lastStyle = -1;
    clean::reset(state);
    vocal::reset(state);
    guitar::reset(state);
    upward::reset(state);
}

void carryHistory(const GainState &from, GainState &to) noexcept
{
    // Levels, dB values and waits are kept in rate-free units and carry as
    // they are. The look-back window is rebuilt from its loudest value.
    to.fresh = from.fresh;
    for (int c = 0; c < maxChannels; ++c)
    {
        const GainChannel &a = from.channel[c];
        GainChannel &b = to.channel[c];
        b.env = a.env;
        b.env2 = a.env2;
        b.linear = a.linear;
        b.attWait = a.attWait;
        b.sA = a.sA;
        b.out = a.out;
        b.lastOut = 1.0e30;
        b.open = a.open;
        b.clock = 0;
        clearWindow(b.window);
        if (a.window.count > 0 && !a.window.value.empty())
            pushWindow(b.window, a.window.value[static_cast<size_t>(a.window.head)], -1, 1);
    }
    to.lastStyle = from.lastStyle;
    clean::carryHistory(from, to);
    vocal::carryHistory(from, to);
    guitar::carryHistory(from, to);
    upward::carryHistory(from, to);
}

namespace
{
// One block of Classic or Ducking.
void processShared(GainState &state, const UserSettings &settings, const float *const *trigger, float *const *gain,
                   int numChannels, int numSamples, bool notesHeld) noexcept
{
    numChannels = std::clamp(numChannels, 0, maxChannels);
    if (numSamples <= 0 || numChannels == 0)
        return;

    const StyleFit &f = styleFit(settings.style);
    const Law law = lawOf(settings);
    const double fs = state.sampleRate;
    const double dt = 1.0 / fs;

    // Coefficients for this block.
    const double detRise = coefficient(f.detAttackMs, fs);
    const float att = std::clamp(settings.attackMs, 0.f, 1000.f);
    const float rel = std::clamp(settings.releaseMs, 0.f, 5000.f);
    const float hold = std::clamp(settings.holdMs, 0.f, 250.f);
    const double detFall = coefficient(f.detReleaseMs * tableAt(fitHoldGridMs, f.holdDetFallScale, hold), fs);
    // The delays were measured at 48 kHz, where anything under half a sample is
    // the same as none: treat it as none at every rate.
    double attDelay = 0.001 * tableAt(fitAttackGridMs, f.attDelayMs, att);
    if (attDelay < 0.5 / 48000.0)
        attDelay = 0.0;
    const double attCoef = coefficient(tableAt(fitAttackGridMs, f.attTauMs, att), fs);
    const double attB = coefficient(tableAt(fitAttackGridMs, f.attTau2Ms, att), fs);
    const double levelRiseMs = tableAt(fitAttackGridMs, f.attLevelRiseMs, att);
    const bool slowRise = levelRiseMs > 1.0e-6;
    const double levelRise = coefficient(levelRiseMs, fs);
    const double top =
        law.gate ? std::max(0.0, static_cast<double>(f.offsetDb) + tableAt(fitAttackGridMs, f.attOverDb, att)) : 0.0;
    const double windowSeconds = std::clamp(
        0.001 * (tableAt(fitReleaseGridMs, f.relWindowMs, rel) + tableAt(fitHoldGridMs, f.holdWindowExtraMs, hold)), 0.0,
        maxWindowSeconds);
    const long long queueRoom = std::max<long long>(1, static_cast<long long>(state.channel[0].window.value.size()) - 1);
    const long long windowSamples = std::clamp<long long>(std::llround(windowSeconds * fs), 1, queueRoom);
    const double relA = coefficient(
        tableAt(fitReleaseGridMs, f.relTauAMs, rel) * tableAt(fitHoldGridMs, f.holdTauAScale, hold), fs);
    const double relB = coefficient(
        tableAt(fitReleaseGridMs, f.relTauBMs, rel) * tableAt(fitHoldGridMs, f.holdTauBScale, hold), fs);
    const double relSlow = coefficient(
        std::max(0.f, tableAt(fitReleaseGridMs, f.relTauSlowMs, rel) + tableAt(fitHoldGridMs, f.holdTauSlowExtraMs, hold)), fs);
    const double slowZoneDb =
        std::max(0.f, tableAt(fitReleaseGridMs, f.relSlowZoneDb, rel) * tableAt(fitHoldGridMs, f.holdSlowZoneScale, hold));

    // A held note acts on the four gates and on Ducking; in Upward the recordings show no change.
    const bool midiOpen = notesHeld && settings.midiTrigger && settings.style != Style::upward;
    const double midiLevel = std::exp(ln10over20 * f.midiLevelDb);
    const double closeLevel = law.threshold - f.hystDb;
    const double restDb = law.gate ? -law.range + std::min(static_cast<double>(f.floorLiftDb), law.range) : 0.0;
    // The timing works in dB, or on the gain as a factor (per style).
    const bool linear = f.linearTiming > 0.5f;
    const auto unit = [linear](double db) noexcept { return linear ? std::exp(ln10over20 * db) : db; };
    const double rest = unit(restDb);
    const double ceiling = unit(law.gate ? 0.0 : law.range); // where the second pole's input is cut off
    const double slowZone = linear ? std::exp(ln10over20 * slowZoneDb) - 1.0 : slowZoneDb;

    // Frequency weighting of the trigger.
    const bool weighted = f.weightGainDb > 0.f && f.weightHz > 0.f;
    const double weightGain = weighted ? std::exp(ln10over20 * f.weightGainDb) : 0.0;
    const SectionCoefficients w1 = highPass(f.weightHz, 0.5411961001461969, fs); // the two sections of a
    const SectionCoefficients w2 = highPass(f.weightHz, 1.3065629648763766, fs); // fourth-order Butterworth

    // Levels beyond which the law is at one of its ends: there the logarithm
    // and the law are not needed. (As linear levels, with a hair of margin.)
    double linHi = 0.0, linLo = -1.0, aimHi = law.gate ? top : 0.0, aimLo = 0.0;
    if (law.range > 0.0 && law.slope > 0.0)
    {
        double dbHi, dbLo;
        if (law.gate)
        {
            const double floorDb = -law.range + std::min(static_cast<double>(f.floorLiftDb), law.range);
            dbHi = law.threshold + std::max(0.0, top - f.offsetDb) / law.slope;
            dbLo = std::min(closeLevel, law.threshold + f.kneeLead * law.knee -
                                            bentLineInverse(f.offsetDb - floorDb, law.slope, law.knee, f));
            aimLo = floorDb;
        }
        else
        {
            dbHi = law.threshold - f.kneeLead * law.knee + bentLineInverse(law.range - f.offsetDb, law.slope, law.knee, f);
            dbLo = law.threshold - f.kneeLead * law.knee;
            aimHi = law.range;
            aimLo = std::clamp(static_cast<double>(f.offsetDb), 0.0, law.range);
        }
        linHi = std::exp(ln10over20 * (dbHi - f.levelTrimDb + 1.0e-6));
        linLo = std::exp(ln10over20 * (dbLo - f.levelTrimDb - 1.0e-6));
    }

    // Key Mix and Key Level: only with Expert Mode on; otherwise fully linked.
    double ownWeight[maxChannels] = {1.0, 1.0}, otherWeight[maxChannels] = {1.0, 1.0}, level[maxChannels] = {1.0, 1.0};
    if (settings.expertMode)
    {
        const double mixL = std::clamp(static_cast<double>(settings.keyMixLeft), -1.0, 1.0);
        const double mixR = std::clamp(static_cast<double>(settings.keyMixRight), -1.0, 1.0);
        ownWeight[0] = std::clamp(1.0 - mixL, 0.0, 1.0);
        otherWeight[0] = std::clamp(1.0 + mixL, 0.0, 1.0);
        ownWeight[1] = std::clamp(1.0 + mixR, 0.0, 1.0);
        otherWeight[1] = std::clamp(1.0 - mixR, 0.0, 1.0);
        level[0] = std::exp(ln10over20 * std::clamp(static_cast<double>(settings.keyLevelLeftDb), -36.0, 36.0));
        level[1] = std::exp(ln10over20 * std::clamp(static_cast<double>(settings.keyLevelRightDb), -36.0, 36.0));
    }

    if (state.fresh)
    {
        state.fresh = false;
        for (auto &c : state.channel)
        {
            c.sA = c.out = rest;
            c.linear = linear;
            c.attWait = 0.0;
        }
    }
    for (auto &c : state.channel)
        if (c.linear != linear) // the style changed to one that keeps its values in the other unit
        {
            c.sA = linear ? std::exp(ln10over20 * c.sA) : 20.0 * std::log10(std::max(c.sA, 1.0e-12));
            c.out = linear ? std::exp(ln10over20 * c.out) : 20.0 * std::log10(std::max(c.out, 1.0e-12));
            c.linear = linear;
        }

    // The weighted, rectified trigger of both channels, a short stretch at a time.
    constexpr int stretch = 128;
    double rect[maxChannels][stretch];
    for (int start = 0; start < numSamples; start += stretch)
    {
    const int count = std::min(stretch, numSamples - start);
    for (int ch = 0; ch < numChannels; ++ch)
    {
        const float *in = trigger[ch] + start;
        WeightSection *z = state.weight[ch];
        for (int i = 0; i < count; ++i)
        {
            double x = static_cast<double>(in[i]);
            if (!(std::fabs(x) <= 1.0e9)) // not finite or absurd
                x = x != x ? 0.0 : 1.0e9;
            if (weighted)
                x += weightGain * runSection(z[1], w2, runSection(z[0], w1, x));
            rect[ch][i] = std::fabs(x);
        }
        if (!weighted)
            z[0] = z[1] = WeightSection{};
    }

    for (int ch = 0; ch < numChannels; ++ch)
    {
        GainChannel &c = state.channel[ch];
        c.lastOut = 1.0e30; // the style may have changed since the last block
        const double *own = rect[ch];
        const double *other = numChannels > 1 ? rect[1 - ch] : nullptr;
        float *out = gain[ch] + start;
        const double wOwn = other != nullptr ? ownWeight[ch] : 1.0, wOther = otherWeight[ch], lev = level[ch];
        double env = c.env, env2 = c.env2, sA = c.sA, o = c.out, attWait = c.attWait;
        bool open = c.open;
        long long clock = c.clock;
        double loudest = c.env2;

        for (int i = 0; i < count; ++i)
        {
            // 1. Detector.
            double a = own[i] * wOwn;
            if (other != nullptr)
                a = std::max(a, other[i] * wOther);
            a *= lev;
            env += (a > env ? detRise : detFall) * (a - env);
            if (env < 1.0e-20)
                env = 0.0;
            loudest = pushWindow(c.window, env, clock++, windowSamples);
            // A held note stands in as a level of its own: it is there at once and
            // gone at once (after a note-off the closing starts as early as after
            // a key that stops, less the detector's own fall).
            if (midiOpen)
                loudest = std::max(loudest, midiLevel);
            if (slowRise) // the level creeps up to a louder key (it falls at once)
            {
                env2 = loudest > env2 ? env2 + (loudest - env2) * levelRise : loudest;
                loudest = env2;
            }
            // 2. Static law and the open latch.
            double aim;
            if (loudest >= linHi)
            {
                aim = aimHi;
                open = law.gate;
            }
            else if (loudest <= linLo)
            {
                aim = aimLo;
                open = false;
            }
            else
            {
                if (loudest != c.lastLoudest) // the logarithm only when the level moved
                {
                    c.lastLoudest = loudest;
                    // single precision is enough here (about 1e-6 dB) and quicker
                    c.lastLevelDb = 8.685889638065035 * static_cast<double>(std::log(static_cast<float>(loudest)));
                }
                const double levelDb = c.lastLevelDb + f.levelTrimDb;
                aim = aimDb(law, f, levelDb, top);
                if (law.gate)
                {
                    // "Stays open": armed once the level has reached the threshold
                    // itself (the law is fully open a little below it already);
                    // let go when the level is hystDb below the threshold.
                    if (aim >= 0.0)
                    {
                        if (levelDb >= law.threshold)
                            open = true;
                    }
                    else if (levelDb < closeLevel)
                        open = false;
                    else if (open)
                        aim = top;
                }
            }

            // 3. First pole.
            if (linear)
            {
                if (aim != c.lastAim)
                {
                    c.lastAim = aim;
                    c.lastAimUnit = std::exp(ln10over20 * aim);
                }
                aim = c.lastAimUnit;
            }
            if (aim > sA)
            {
                // An opening waits attDelay once the aim is clearly above; the
                // last creep up to a target is not a new opening.
                const bool clearlyAbove = linear ? aim > sA * 1.00115 : aim > sA + 0.01;
                if (clearlyAbove && attWait < attDelay - 0.5 * dt)
                    attWait += dt;
                else
                {
                    sA += (aim - sA) * attCoef;
                    if (!clearlyAbove)
                        attWait = 0.0;
                }
            }
            else
            {
                attWait = 0.0;
                // On the way down the pole is fast while it has far to go and
                // slows down over the last stretch (the slow zone).
                if (slowZone > 0.0)
                {
                    const double distance = linear ? (aim > 1.0e-12 ? sA / aim - 1.0 : slowZone) : sA - aim;
                    const double w = distance < slowZone ? distance / slowZone : 1.0;
                    sA += (aim - sA) * (relSlow + (relA - relSlow) * w);
                }
                else
                    sA += (aim - sA) * relA;
            }

            // 4. Cut off, second pole on the way down.
            const double cut = std::min(sA, ceiling);
            if (cut >= o)
                o += (cut - o) * attB; // 1 where the style has no second opening pole
            else
                o += (cut - o) * relB;

            if (o != c.lastOut)
            {
                c.lastOut = o;
                if (linear)
                    c.lastGain = static_cast<float>(law.inverted ? 1.0 / std::max(o, 1.0e-12) : o);
                else
                    c.lastGain = std::exp(static_cast<float>(ln10over20 * (law.inverted ? -o : o)));
            }
            out[i] = c.lastGain;
        }
        c.env = env;
        c.env2 = slowRise ? env2 : loudest;
        c.sA = sA;
        c.out = o;
        c.attWait = attWait;
        c.open = open;
        c.clock = clock;
    }
    }
}

// The Style control moved between two blocks: the style that is left and the
// one that starts are told (the four styles that have files of their own).
void styleChanged(GainState &state, int from, int to) noexcept
{
    switch (static_cast<Style>(from))
    {
    case Style::clean: clean::leave(state); break;
    case Style::vocal: vocal::leave(state); break;
    case Style::guitar: guitar::leave(state); break;
    case Style::upward: upward::leave(state); break;
    default: break;
    }
    switch (static_cast<Style>(to))
    {
    case Style::clean: clean::enter(state); break;
    case Style::vocal: vocal::enter(state); break;
    case Style::guitar: guitar::enter(state); break;
    case Style::upward: upward::enter(state); break;
    default: break;
    }
}
} // namespace

void process(GainState &state, const UserSettings &settings, const float *const *trigger, float *const *gain,
             int numChannels, int numSamples, bool notesHeld) noexcept
{
    numChannels = std::clamp(numChannels, 0, maxChannels);
    if (numSamples <= 0 || numChannels == 0)
        return;
    const int style = styleIndex(settings.style);
    if (state.lastStyle != style)
    {
        if (state.lastStyle >= 0)
            styleChanged(state, state.lastStyle, style);
        state.lastStyle = style;
    }
    switch (static_cast<Style>(style))
    {
    case Style::clean: clean::process(state, settings, trigger, gain, numChannels, numSamples, notesHeld); break;
    case Style::vocal: vocal::process(state, settings, trigger, gain, numChannels, numSamples, notesHeld); break;
    case Style::guitar: guitar::process(state, settings, trigger, gain, numChannels, numSamples, notesHeld); break;
    case Style::upward: upward::process(state, settings, trigger, gain, numChannels, numSamples, notesHeld); break;
    default: processShared(state, settings, trigger, gain, numChannels, numSamples, notesHeld); break;
    }
}

float staticGainDb(const UserSettings &settings, float levelDb, bool previouslyOpen) noexcept
{
    switch (settings.style)
    {
    case Style::clean: return clean::staticGainDb(settings, levelDb, previouslyOpen);
    case Style::vocal: return vocal::staticGainDb(settings, levelDb, previouslyOpen);
    case Style::guitar: return guitar::staticGainDb(settings, levelDb, previouslyOpen);
    case Style::upward: return upward::staticGainDb(settings, levelDb, previouslyOpen);
    default: break;
    }
    const StyleFit &f = styleFit(settings.style);
    return staticLawDb(settings, levelDb - f.underRead1kDb, previouslyOpen);
}
} // namespace adig::gain
