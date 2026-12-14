// The Clean style of the gain computer of ADI-G. Owned by the builder of the
// Clean style (see GateGainClean.h and ROUND2.md). Every number is in
// GateGainCleanFitted.inc, written by fit/clean/pipeline.py from the pack.
//
// What the recordings show, and what this file does:
//
//  1. Detector. The trigger is rectified (after Key Mix and Key Level) and
//     followed by a peak follower with a very short rise and a fall that
//     grows with Hold; the loudest value of the follower over a look-back
//     window (which also grows with Hold) is the detected level, so a steady
//     tone gives a steady level without ripple.
//  2. Static law. gain dB = offset - (Ratio - 1) * (dB below the threshold),
//     with Knee a parabola over the knee width below the threshold, at most
//     0 dB, at least -(Range - lift). A gate whose key has reached the
//     threshold stays fully open until the level is hystDb below the
//     threshold (at any speed of the level); then it waits a little (longer
//     with Release) and lets go.
//  3. Opening. One pole on the gain factor, aiming above 0 dB and cut off
//     there, then a last very short pole.
//  4. Closing. How fast the gate closes depends on how long it was open:
//     after a burst of a few ms the gain falls with a fast pole (about 14 ms
//     at Release 0, 23 ms at 100 ms), after half a second with a slow one
//     (86 ms and 102 ms); in between, with a mix that turns from the fast to
//     the slow. The gain is the law's value plus a slow and a fast excess;
//     a charge, which rises (at a fixed rate) only once the gate has been
//     fully open for some 75 ms, says how much of each drop of the law's
//     value closes slowly. Both poles grow with Release, low ratios close as
//     if the Release were longer, small Ranges slow the slow pole. A last
//     pole rounds the start of the closing, and a small share of every drop
//     dies away much more slowly still (the tail, 45 dB down and more).
#include "GateGainClean.h"
#include "GateGain.h"
#include <algorithm>
#include <cmath>
#include <cstddef>

namespace adig::gain::clean
{
namespace
{
Fit fits[1] = {
#include "GateGainCleanFitted.inc"
};

constexpr double ln10over20 = 0.11512925464970228;

// Value of a table at control value x: straight lines between the measured
// points, the nearest point outside them.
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
inline double bentLine(double d, double m, double w) noexcept
{
    if (d <= 0.0)
        return 0.0;
    if (w <= 1.0e-6)
        return m * d;
    if (d < w)
        return m * d * d / (2.0 * w);
    return m * (d - 0.5 * w);
}

// The distance d at which bentLine reaches y (y >= 0).
inline double bentLineInverse(double y, double m, double w) noexcept
{
    if (y <= 0.0 || m <= 0.0)
        return 0.0;
    if (w <= 1.0e-6)
        return y / m;
    const double atEnd = m * 0.5 * w;
    return y < atEnd ? std::sqrt(2.0 * w * y / m) : y / m + 0.5 * w;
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

inline double floorDb(const Law &l, const Fit &f) noexcept
{
    return -l.range + std::min(static_cast<double>(f.floorLiftDb), l.range);
}

// The value the opening pole aims at, in dB: from the closed gate up to `top`
// (0 dB is fully open, the rest stands above).
inline double aimDb(const Law &l, const Fit &f, double levelDb, double top) noexcept
{
    if (l.range <= 0.0 || l.slope <= 0.0)
        return top;
    const double above = levelDb > l.threshold ? l.slope * (levelDb - l.threshold) : 0.0;
    return std::clamp(f.offsetDb + above - bentLine(l.threshold - levelDb, l.slope, l.knee), floorDb(l, f), top);
}

inline double coefficient(double tauMs, double sampleRate) noexcept
{
    if (!(tauMs > 1.0e-9))
        return 1.0;
    return 1.0 - std::exp(-1000.0 / (tauMs * sampleRate));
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

const Fit &fitForTools() noexcept { return fits[0]; }

void setFitForTools(const Fit &fit) noexcept { fits[0] = fit; }

double lookBackSeconds() noexcept
{
    const Fit &f = fits[0];
    return 0.001 * static_cast<double>(std::max(0.f, f.windowMs) + std::max(0.f, f.windowPerHoldMs) * 250.f);
}

void prepare(GainState &, double, int) {}

void reset(GainState &state) noexcept
{
    state.clean.openTime[0] = state.clean.openTime[1] = 0.0;
    for (int c = 0; c < maxChannels; ++c)
    {
        state.clean.charge[c] = state.clean.slowExcess[c] = state.clean.tailExcess[c] = state.clean.lawBefore[c] = 0.0;
        state.clean.wait[c] = -1.0;
    }
    state.clean.lawValid = false;
}

void carryHistory(const GainState &from, GainState &to) noexcept
{
    // All of it is in seconds or a gain: the same at every rate.
    for (int c = 0; c < maxChannels; ++c)
    {
        to.clean.charge[c] = from.clean.charge[c];
        to.clean.slowExcess[c] = from.clean.slowExcess[c];
        to.clean.tailExcess[c] = from.clean.tailExcess[c];
        to.clean.lawBefore[c] = from.clean.lawBefore[c];
        to.clean.wait[c] = from.clean.wait[c];
        to.clean.openTime[c] = from.clean.openTime[c];
    }
    to.clean.lawValid = from.clean.lawValid;
}

void enter(GainState &state) noexcept
{
    state.clean.openTime[0] = state.clean.openTime[1] = 0.0;
    for (int c = 0; c < maxChannels; ++c)
    {
        state.clean.charge[c] = state.clean.slowExcess[c] = state.clean.tailExcess[c] = 0.0;
        state.clean.wait[c] = -1.0;
    }
    state.clean.lawValid = false; // the law's last value is taken from the gain the last style left
}

void leave(GainState &) noexcept {}

namespace
{
// The static law alone: the gain in dB a detected level settles at. `open`
// says the gate was fully open before (the closing curve).
float staticLawDb(const UserSettings &settings, float detectedLevelDb, bool open) noexcept
{
    const Fit &f = fits[0];
    const Law l = lawOf(settings);
    double aim = aimDb(l, f, detectedLevelDb, 0.0);
    if (open && detectedLevelDb >= l.threshold - f.hystDb)
        aim = 0.0;
    return static_cast<float>(aim);
}
} // namespace

void process(GainState &state, const UserSettings &settings, const float *const *trigger, float *const *gain,
             int numChannels, int numSamples, bool notesHeld) noexcept
{
    numChannels = std::clamp(numChannels, 0, maxChannels);
    if (numSamples <= 0 || numChannels == 0)
        return;

    const Fit &f = fits[0];
    const Law law = lawOf(settings);
    const double fs = state.sampleRate;
    const double dt = 1.0 / fs;

    // Coefficients for this block.
    const float att = std::clamp(settings.attackMs, 0.f, 1000.f);
    const float rel = std::clamp(settings.releaseMs, 0.f, 5000.f);
    const float hold = std::clamp(settings.holdMs, 0.f, 250.f);
    const float ratio = std::clamp(settings.ratio, 1.f, 100.f);
    const double detRise = coefficient(f.detRiseMs, fs);
    const double detFall = coefficient(std::max(0.f, f.detFallMs + f.detFallPerHoldMs * hold), fs);
    const double attCoef = coefficient(tableAt(attackGridMs, f.attTauMs, att), fs);
    const double attB = coefficient(tableAt(attackGridMs, f.attTau2Ms, att), fs);
    const double top = std::max(0.0, static_cast<double>(f.offsetDb));
    const double windowSeconds =
        std::clamp(0.001 * static_cast<double>(f.windowMs + f.windowPerHoldMs * hold), 0.0, maxWindowSeconds);
    const long long queueRoom = std::max<long long>(1, static_cast<long long>(state.channel[0].window.value.size()) - 1);
    const long long windowSamples = std::clamp<long long>(std::llround(windowSeconds * fs), 1, queueRoom);
    const double effectiveRelease = static_cast<double>(rel) + std::max(0.f, tableAt(ratioGrid, f.relRatioExtraMs, ratio));
    const double relFast = coefficient(f.relFastMs + f.relFastPerMs * effectiveRelease, fs);
    const double relSlow = coefficient((f.relSlowMs + f.relSlowPerMs * effectiveRelease) *
                                           tableAt(rangeGridDb, f.relRangeScale, static_cast<float>(law.range)),
                                       fs);
    const double chargeRise = f.chargeRiseMs + f.chargeRisePerMs * effectiveRelease;
    const double chargeStep = chargeRise > 1.0e-6 ? 1000.0 / (chargeRise * fs) : 1.0;
    const double relRound = coefficient(std::max(0.0, f.relRoundMs + f.relRoundPerMs * effectiveRelease), fs);
    const double relTail = coefficient(std::max(1.0, f.tailMs + f.tailPerMs * effectiveRelease), fs);
    const double letGoWait = 0.001 * std::max(0.0, f.relWaitMs + f.relWaitPerMs * effectiveRelease);
    const double chargeDelay = 0.001 * std::max(0.0, static_cast<double>(f.chargeDelayMs));
    const double chargeLeak = coefficient(f.chargeLeakMs, fs);

    const bool midiOpen = notesHeld && settings.midiTrigger;
    const double closeLevel = law.threshold - f.hystDb;
    const double rest = std::exp(ln10over20 * floorDb(law, f));

    // Levels beyond which the law is at one of its ends: there the logarithm
    // and the law are not needed. (As linear levels, with a hair of margin.)
    double linHi = 0.0, linLo = -1.0, aimLo = 0.0;
    const double aimHi = top;
    const bool lawActive = law.range > 0.0 && law.slope > 0.0;
    if (lawActive)
    {
        const double floor = floorDb(law, f);
        const double dbHi = law.threshold + std::max(0.0, top - f.offsetDb) / law.slope;
        const double dbLo = std::min(closeLevel, law.threshold - bentLineInverse(f.offsetDb - floor, law.slope, law.knee));
        aimLo = floor;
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
            c.linear = true;
            c.attWait = 0.0;
        }
    }
    for (auto &c : state.channel)
        if (!c.linear) // the style before this one kept its values in dB
        {
            c.sA = std::exp(ln10over20 * c.sA);
            c.out = std::exp(ln10over20 * c.out);
            c.linear = true;
        }
    for (auto &w : state.weight) // this style has no trigger weighting
        w[0] = w[1] = WeightSection{};
    if (!state.clean.lawValid) // a new start, or the first block after another style
    {
        for (int c = 0; c < maxChannels; ++c)
            state.clean.lawBefore[c] = std::min(state.channel[c].out, 1.0);
        state.clean.lawValid = true;
    }

    for (int ch = 0; ch < numChannels; ++ch)
    {
        GainChannel &c = state.channel[ch];
        c.lastOut = 1.0e30; // the style may have changed since the last block
        const float *own = trigger[ch];
        const float *other = numChannels > 1 ? trigger[1 - ch] : nullptr;
        float *out = gain[ch];
        const double wOwn = other != nullptr ? ownWeight[ch] : 1.0, wOther = otherWeight[ch], lev = level[ch];
        double env = c.env, sA = c.sA, o = c.out, wait = state.clean.wait[ch];
        double charge = state.clean.charge[ch], slowExcess = state.clean.slowExcess[ch], lawBefore = state.clean.lawBefore[ch];
        double tailExcess = state.clean.tailExcess[ch];
        double openTime = state.clean.openTime[ch];
        bool open = c.open;
        long long clock = c.clock;
        double loudest = c.env2;

        for (int i = 0; i < numSamples; ++i)
        {
            // 1. Detector.
            double a = static_cast<double>(own[i]);
            if (!(std::fabs(a) <= 1.0e9)) // not finite or absurd
                a = a != a ? 0.0 : 1.0e9;
            a = std::fabs(a) * wOwn;
            if (other != nullptr)
            {
                double b = static_cast<double>(other[i]);
                if (!(std::fabs(b) <= 1.0e9))
                    b = b != b ? 0.0 : 1.0e9;
                a = std::max(a, std::fabs(b) * wOther);
            }
            a *= lev;
            env += (a > env ? detRise : detFall) * (a - env);
            if (env < 1.0e-20)
                env = 0.0;
            loudest = pushWindow(c.window, env, clock++, windowSamples);
            // A held note opens the gate fully, whatever the threshold: it stands
            // in as a level beyond the law's upper end.
            if (midiOpen)
                loudest = std::max(loudest, 2.0 * linHi + 1.0);

            // 2. Static law and the open latch.
            // "Stays open": armed once the level has reached the threshold
            // itself (the law is fully open a little below it already); let go
            // when the level is hystDb below the threshold. A gate that has let
            // go still stands fully open for letGoWait.
            double aim;
            bool under; // the level is under the let-go level
            if (loudest >= linHi)
            {
                aim = aimHi;
                open = lawActive; // Ratio 1 or Range 0: fully open, but nothing to hold
                under = false;
            }
            else if (loudest <= linLo)
            {
                aim = aimLo;
                under = true;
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
                under = levelDb < closeLevel;
                if (aim >= 0.0 && levelDb >= law.threshold)
                    open = true;
            }
            if (open)
            {
                if (under)
                {
                    open = false;
                    wait = 0.0; // starts to wait
                }
                else
                    wait = -1.0;
            }
            if (open)
            {
                if (aim < 0.0)
                    aim = top; // held open (aim is in dB here)
            }
            else if (wait >= 0.0)
            {
                if (wait < letGoWait - 0.5 * dt)
                {
                    wait += dt;
                    if (aim < 0.0)
                        aim = top;
                }
                else
                    wait = -1.0;
            }
            // how far the charge may rise: the law's value above 0 dB as a share of its top
            const double chargeLimit = top > 1.0e-9 ? std::clamp(aim / top, 0.0, 1.0) : (aim >= 0.0 ? 1.0 : 0.0);
            if (aim != c.lastAim)
            {
                c.lastAim = aim;
                c.lastAimUnit = std::exp(ln10over20 * aim);
            }
            aim = c.lastAimUnit;

            // 3. The charge: up at the charge rate once the gate has been fully
            // open for the charge delay, else down with the slow pole.
            const bool fullyOpen = aim >= 1.0; // latched, waiting, or the law itself at 0 dB
            const double lawGain = std::min(aim, 1.0);
            if (fullyOpen)
            {
                if (openTime < chargeDelay)
                    openTime += dt;
                else if (charge < chargeLimit)
                    charge = std::min(chargeLimit, charge + chargeStep);
            }
            else
            {
                openTime -= openTime * chargeLeak;
                charge -= charge * relSlow;
            }

            // 4. Opening pole on the factor; closing: the law's value plus the
            // slow and the fast excess, each dying away with its own pole.
            if (aim > sA)
            {
                sA += (aim - sA) * attCoef;
                slowExcess = tailExcess = 0.0;
            }
            else if (aim < sA)
            {
                if (sA > 1.0 && aim < 1.0) // a gate that lets go starts from 0 dB
                    sA = 1.0;
                // what stood above the law's last value (a law that has risen
                // meanwhile takes its rise out of the excesses, the fast one first)
                const double base = std::max(lawBefore, lawGain);
                const double above = std::max(sA - base, 0.0);
                slowExcess = std::min(slowExcess, above);
                tailExcess = std::min(tailExcess, above - slowExcess);
                double fastExcess = above - slowExcess - tailExcess;
                // a drop of the law's value is shared out: a small share to the
                // tail, the rest by the charge
                const double drop = base - lawGain;
                const double tailShare = std::clamp(static_cast<double>(f.tailShare) + f.tailSharePerCharge * charge, 0.0, 1.0);
                const double shared = (1.0 - tailShare) * drop;
                tailExcess = tailExcess * (1.0 - relTail) + tailShare * drop;
                slowExcess = slowExcess * (1.0 - relSlow) + charge * shared;
                fastExcess = fastExcess * (1.0 - relFast) + (1.0 - charge) * shared;
                sA = std::min(sA, lawGain + slowExcess + tailExcess + fastExcess);
            }
            else
                slowExcess = tailExcess = 0.0;
            lawBefore = lawGain;

            // 5. Cut off at 0 dB, then the last pole: a very short one on the way
            // up, a longer one on the way down.
            const double cut = std::min(sA, 1.0);
            o += (cut - o) * (cut >= o ? attB : relRound);

            if (o != c.lastOut)
            {
                c.lastOut = o;
                c.lastGain = static_cast<float>(o);
            }
            out[i] = c.lastGain;
        }
        c.env = env;
        c.env2 = loudest;
        c.sA = sA;
        c.out = o;
        state.clean.charge[ch] = charge;
        state.clean.slowExcess[ch] = slowExcess;
        state.clean.tailExcess[ch] = tailExcess;
        state.clean.lawBefore[ch] = lawBefore;
        state.clean.wait[ch] = wait;
        state.clean.openTime[ch] = openTime;
        c.attWait = 0.0;
        c.open = open;
        c.clock = clock;
    }
}

float staticGainDb(const UserSettings &settings, float levelDb, bool previouslyOpen) noexcept
{
    const Fit &f = fits[0];
    return staticLawDb(settings, levelDb - f.underRead1kDb, previouslyOpen);
}
} // namespace adig::gain::clean
