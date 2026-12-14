// The Vocal style of the gain computer of ADI-G. Owned by the builder of the
// Vocal style (see GateGainVocal.h and ROUND2.md).
//
// What the recordings of this style show, and what this file does (every
// number is in GateGainVocalFitted.inc, written by fit/vocal/pipeline.py):
//
//  1. Weighting. Each trigger channel plus an amplified copy of its treble
//     (two second-order high-pass sections): high tones trigger the gate at
//     a much lower level than low ones.
//  2. Level. The loudest weighted sample of a short look-back window (longer
//     with Hold), of the own channel and the other one as Key Mix says, times
//     Key Level. There is no slower follower: the gate starts to open on the
//     first sample above the threshold.
//  3. Static law in dB: below the threshold the slope Ratio - 1, bent by
//     Knee, limited by Range. Once the level has reached the threshold the
//     gate stays open while the loudest sample of a slightly shorter
//     look-back is within some dB under the threshold (the latch).
//  4. Timing, on the gain as a linear factor, one pole whose time constant is
//     not fixed:
//       opening: the Attack pole (Attack / ln 10), plus a time that follows
//         the treble in the channel's own trigger. That is a peak follower
//         on the SIGNED amplified treble copy: up at once, back with a short
//         time constant. A tone that starts sends a click through the treble
//         copy, so an opening begins slowly and gets faster; the louder the
//         start, the slower. A start on a negative half-wave has no positive
//         click for two samples and opens at the plain Attack rate until it
//         arrives (even a little faster: the follower dips below zero).
//       closing: a fixed time plus a share of Release.
//         While the key has only just gone it is much longer: an extra time
//         in proportion to how far above the threshold the key was (1 - T/L),
//         which dies away, so the gain leaves "open" gently.
//         Every closing also begins with a somewhat shorter time, which grows
//         to the full one; shorter still when there is steady treble in the
//         trigger (its mean size, so that hiss does not count as a high tone
//         does).
//       the last stretch: after any opening the gain does not fall below a
//         bound that starts about 46 dB down (higher with a longer Release) and
//         dies away slowly, 11.5 dB per second. It shows only where the law
//         asks for more than about 46 dB of reduction.
//
// The forms of the opening, of the "just gone" time, of the latch and of the
// last stretch are read off the recordings sample by sample. The "shorter
// beginning" of a closing and its dependence on treble are forms chosen to fit
// what the recordings show (see the notes in fit/vocal/README.md).
#include "GateGainVocal.h"
#include "GateGain.h"
#include <algorithm>
#include <cmath>
#include <cstring>

namespace adig::gain::vocal
{
namespace
{
// The fitted numbers, in the order of GateGainVocalFitted.inc.
#define ADIG_VOCAL_NUMBERS(X)                                                                                           \
    X(weightGainDb)    /* the treble copy is amplified by this much */                                                 \
    X(weightHz)        /* corner of the first of its two second-order high-pass sections */                            \
    X(weightQ1)        /* Q of that section */                                                                         \
    X(weightHz2)       /* corner of the second section */                                                              \
    X(weightQ2)        /* Q of the second section */                                                                   \
    X(windowMs)        /* look-back window of the level */                                                             \
    X(windowPerHold)   /* ... plus this share of Hold */                                                               \
    X(windowHoldCapMs) /* ... but never more than this */                                                              \
    X(attackDivisor)   /* opening time constant = Attack / this */                                                     \
    X(slowPerLevelMs)  /* opening: extra time constant per unit of the treble follower (full scale = 1) */             \
    X(slowFallMs)      /* the treble follower falls back with this time constant */                                    \
    X(slowRateTrim)    /* above 48 kHz a sudden rise of the follower is caught this much higher (per octave, up to one) */\
    X(relBaseMs)       /* closing time constant at Release 0 */                                                        \
    X(relPerRelease)   /* ... plus this share of Release */                                                            \
    X(relCeilMs)       /* ... a share that cannot grow beyond this (it bends over at long Release times) */            \
    X(relYoung)        /* a closing begins with its time constant shorter by this share ... */                         \
    X(relYoungTreble)  /* ... and by this much more while the mean treble stands well above youngTrebleLevel */        \
    X(youngTrebleLevel)/* the treble level at which half of that is reached (full scale = 1) */                        \
    X(youngTreblePower)/* how sharply it sets in: share = 1 / (1 + (level / treble)^power) */                          \
    X(relYoungMs)      /* ... which dies away with this time constant */                                               \
    X(lingerMs)        /* the "key has just gone" memory dies away with this time constant */                          \
    X(lingerPerHold)   /* ... plus this share of Hold */                                                               \
    X(lingerHoldCapMs) /* ... but never more than this */                                                              \
    X(lingerFactor)    /* closing: extra time constant = this x that time constant x the memory */                     \
    X(tailPerMs)       /* after an opening the gain stays above this x the closing time constant in ms ... */          \
    X(tailFallMs)      /* ... a bound that dies away with this time constant */                                        \
    X(hystDb)          /* an open gate lets go this far below the threshold */                                         \
    X(latchShortMs)    /* ... judged on a look-back this much shorter than the level's */                              \
    X(kneeGain)        /* the knee steepens the slope by slope^2 * knee / this */                                      \
    X(kneeMaxSlope)    /* and never beyond this */                                                                     \
    X(midiLevelDb)     /* a held note acts as a trigger of this level */

struct Numbers
{
#define ADIG_VOCAL_FIELD(name) float name;
    ADIG_VOCAL_NUMBERS(ADIG_VOCAL_FIELD)
#undef ADIG_VOCAL_FIELD
};

Numbers numbers = {
#include "GateGainVocalFitted.inc"
};

constexpr double ln10over20 = 0.11512925464970228;

struct SectionCoefficients
{
    double b0, b1, b2, a1, a2;
};

// One section of a high-pass (the usual bilinear form, exact at its corner).
inline SectionCoefficients highPass(double cornerHz, double q, double sampleRate) noexcept
{
    const double w0 = 6.283185307179586 * std::min(cornerHz, 0.45 * sampleRate) / sampleRate;
    const double cs = std::cos(w0), alpha = std::sin(w0) / (2.0 * q), a0 = 1.0 + alpha;
    return {(1.0 + cs) * 0.5 / a0, -(1.0 + cs) / a0, (1.0 + cs) * 0.5 / a0, -2.0 * cs / a0, (1.0 - alpha) / a0};
}

inline double runSection(double &z1, double &z2, const SectionCoefficients &c, double x) noexcept
{
    const double y = c.b0 * x + z1;
    z1 = c.b1 * x - c.a1 * y + z2;
    z2 = c.b2 * x - c.a2 * y;
    return y;
}

// Adds the value of sample `n` and returns the loudest of the last `length`
// samples. The queue's size is a power of two (GateGain.cpp sizes it).
template <typename Window> inline double pushWindow(Window &w, double v, long long n, long long length) noexcept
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
    if (count == cap)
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

struct Law
{
    double threshold = 0.0, slope = 0.0, range = 0.0, knee = 0.0, steep = 0.0;
    bool flat = true; // Range 0 or Ratio 1: the gate does nothing
};

inline Law lawOf(const UserSettings &s) noexcept
{
    const Numbers &f = numbers;
    Law l;
    l.range = std::clamp(static_cast<double>(s.rangeDb), 0.0, 100.0);
    l.knee = std::clamp(static_cast<double>(s.kneeDb), 0.0, 30.0);
    l.threshold = s.thresholdDb;
    l.slope = std::max(0.0, static_cast<double>(s.ratio) - 1.0);
    l.flat = !(l.range > 0.0 && l.slope > 0.0);
    l.steep = l.slope;
    if (l.knee > 1.0e-6 && f.kneeGain > 0.f)
        l.steep = std::min(std::max(static_cast<double>(f.kneeMaxSlope), l.slope),
                           l.slope + l.slope * l.slope * l.knee / static_cast<double>(f.kneeGain));
    return l;
}

// The gain in dB the law asks for at a level `below` dB under the threshold.
inline double lawDb(const Law &l, double below) noexcept
{
    if (l.flat || below <= 0.0)
        return 0.0;
    double down;
    if (l.knee <= 1.0e-6)
        down = l.slope * below;
    else if (below < l.knee)
        down = l.steep * below * below / (2.0 * l.knee);
    else
        down = l.steep * (below - 0.5 * l.knee);
    return -std::min(down, l.range);
}
} // namespace

bool setNumberForTools(const char *name, float value) noexcept
{
#define ADIG_VOCAL_SET(field)                                                                                           \
    if (std::strcmp(name, #field) == 0)                                                                                 \
    {                                                                                                                   \
        numbers.field = value;                                                                                          \
        return true;                                                                                                    \
    }
    ADIG_VOCAL_NUMBERS(ADIG_VOCAL_SET)
#undef ADIG_VOCAL_SET
    return false;
}

double lookBackSeconds() noexcept
{
    const double extra = std::min(250.0 * std::max(0.0, static_cast<double>(numbers.windowPerHold)),
                                  std::max(0.0, static_cast<double>(numbers.windowHoldCapMs)));
    return 0.001 * (static_cast<double>(numbers.windowMs) + extra) + 0.001;
}

namespace
{
// A channel's memory as in a new instance; the queue keeps its room (nothing is freed here).
void clearChannel(State::Channel &c) noexcept
{
    State::Queue q = std::move(c.latch);
    q.head = 0;
    q.count = 0;
    c = State::Channel{};
    c.latch = std::move(q);
}
} // namespace

void prepare(GainState &state, double sampleRate, int)
{
    size_t cap = 16; // a power of two that holds the longest look-back
    while (static_cast<double>(cap) < lookBackSeconds() * sampleRate + 2.0)
        cap *= 2;
    for (auto &c : state.vocal.channel)
    {
        c.latch.value.assign(cap, 0.0);
        c.latch.index.assign(cap, 0);
    }
}

void reset(GainState &state) noexcept
{
    for (auto &c : state.vocal.channel)
        clearChannel(c);
    state.vocal.started = false;
}

void carryHistory(const GainState &from, GainState &to) noexcept
{
    // The gain and the two memories do not depend on the rate; the filters start anew.
    for (int c = 0; c < maxChannels; ++c)
    {
        to.vocal.channel[c].gain = from.vocal.channel[c].gain;
        to.vocal.channel[c].treble = from.vocal.channel[c].treble;
        to.vocal.channel[c].trebleLift = from.vocal.channel[c].trebleLift;
        to.vocal.channel[c].trebleMean = from.vocal.channel[c].trebleMean;
        to.vocal.channel[c].linger = from.vocal.channel[c].linger;
        to.vocal.channel[c].young = from.vocal.channel[c].young;
        to.vocal.channel[c].slow = from.vocal.channel[c].slow;
        to.vocal.channel[c].open = from.vocal.channel[c].open;
    }
    to.vocal.started = from.vocal.started;
}

void enter(GainState &state) noexcept
{
    // Go on from the gain the last style left in the shared memory.
    for (int c = 0; c < maxChannels; ++c)
    {
        const GainChannel &shared = state.channel[c];
        double g = shared.linear ? shared.out : std::exp(ln10over20 * shared.out);
        if (!(g >= 0.0))
            g = 0.0;
        State::Channel &own = state.vocal.channel[c];
        clearChannel(own);
        own.gain = std::min(g, 1.0);
        own.open = shared.open;
    }
    state.vocal.started = true;
}

void leave(GainState &state) noexcept
{
    for (int c = 0; c < maxChannels; ++c)
    {
        GainChannel &shared = state.channel[c];
        const State::Channel &own = state.vocal.channel[c];
        shared.linear = true;
        shared.sA = shared.out = own.gain;
        shared.open = own.open;
        shared.attWait = 0.0;
        shared.lastOut = 1.0e30;
        shared.lastAim = 1.0e30;
    }
}

void process(GainState &state, const UserSettings &settings, const float *const *trigger, float *const *gain,
             int numChannels, int numSamples, bool notesHeld) noexcept
{
    numChannels = std::clamp(numChannels, 0, maxChannels);
    if (numSamples <= 0 || numChannels == 0)
        return;

    const Numbers &f = numbers;
    const Law law = lawOf(settings);
    const double fs = state.sampleRate;
    const double att = std::clamp(static_cast<double>(settings.attackMs), 0.0, 1000.0);
    const double rel = std::clamp(static_cast<double>(settings.releaseMs), 0.0, 5000.0);
    const double hold = std::clamp(static_cast<double>(settings.holdMs), 0.0, 250.0);

    // Time constants in samples.
    // The Attack pole itself: 1 / (1 - exp(-1 / tau)) samples, 1 at Attack 0.
    const double attTau = 0.001 * fs * att / std::max(1.0e-3, static_cast<double>(f.attackDivisor));
    const double attSamples = attTau > 1.0e-9 ? 1.0 / (1.0 - std::exp(-1.0 / attTau)) : 1.0;
    // A click through the treble copy (a tone that starts) is caught more fully at 48 kHz than at
    // higher rates, and the recordings show the same: the reference opens about 1 dB earlier at
    // 96 kHz, 10 ms into such an opening. The common checks allow 0.6 dB between rates there, so
    // above 48 kHz a SUDDEN rise of the follower is caught a little higher (in proportion to how
    // sudden it is); steady treble, noise and programme are left as they are.
    const double rateTrim = std::max(0.0, static_cast<double>(f.slowRateTrim)) * std::clamp(std::log2(fs / 48000.0), 0.0, 1.0);
    const double slowPerLevel = 0.001 * fs * f.slowPerLevelMs;
    const double relShare = f.relPerRelease * rel, relCeil = std::max(1.0, static_cast<double>(f.relCeilMs));
    const double relMs = f.relBaseMs + relShare * relCeil / (relShare + relCeil);
    const double relSamples = 0.001 * fs * relMs;
    const double lingerSamples =
        std::max(1.0, 0.001 * fs * (f.lingerMs + std::min(f.lingerPerHold * hold, static_cast<double>(f.lingerHoldCapMs))));
    const double lingerScale = f.lingerFactor * lingerSamples;
    const double trebleKeep = std::exp(-1000.0 / (std::max(1.0e-3, static_cast<double>(f.slowFallMs)) * fs));
    const double lingerKeep = std::exp(-1.0 / lingerSamples);
    const double relYoung = std::clamp(static_cast<double>(f.relYoung), 0.0, 0.95);
    const double relYoungTreble = std::clamp(static_cast<double>(f.relYoungTreble), 0.0, 0.95 - relYoung);
    const double youngLevel = std::max(1.0e-9, static_cast<double>(f.youngTrebleLevel));
    const double youngPower = std::clamp(static_cast<double>(f.youngTreblePower), 0.1, 16.0);
    const double youngKeep = std::exp(-1000.0 / (std::max(1.0e-3, static_cast<double>(f.relYoungMs)) * fs));
    const double tailLevel = std::max(0.0, static_cast<double>(f.tailPerMs)) * relMs;
    const double tailKeep = std::exp(-1000.0 / (std::max(1.0e-3, static_cast<double>(f.tailFallMs)) * fs));
    const double windowSeconds = std::clamp(
        0.001 * (f.windowMs + std::min(f.windowPerHold * hold, static_cast<double>(f.windowHoldCapMs))), 0.0, maxWindowSeconds);
    const long long queueRoom = std::max<long long>(1, static_cast<long long>(state.channel[0].window.value.size()) - 1);
    const long long windowSamples = std::clamp<long long>(std::llround(windowSeconds * fs), 1, queueRoom);
    const long long latchRoom = std::max<long long>(1, static_cast<long long>(state.vocal.channel[0].latch.value.size()) - 1);
    const long long latchSamples =
        std::clamp<long long>(windowSamples - std::llround(0.001 * f.latchShortMs * fs), 1, std::min(windowSamples, latchRoom));

    const double weightGain = std::exp(ln10over20 * f.weightGainDb);
    const SectionCoefficients w1 = highPass(f.weightHz, std::max(0.05, static_cast<double>(f.weightQ1)), fs);
    const SectionCoefficients w2 = highPass(f.weightHz2, std::max(0.05, static_cast<double>(f.weightQ2)), fs);

    const bool midiOpen = notesHeld && settings.midiTrigger;
    const double midiLevel = std::exp(ln10over20 * f.midiLevelDb);
    const double thresholdLin = std::exp(ln10over20 * law.threshold);
    const double closeLin = std::exp(ln10over20 * (law.threshold - f.hystDb));
    const double floorGain = law.flat ? 1.0 : std::exp(-ln10over20 * law.range);
    // Below this level the law is at its floor: no logarithm needed there.
    double floorLin = 0.0;
    if (!law.flat)
    {
        const double below = law.knee <= 1.0e-6 ? law.range / law.slope
                                                : (law.range < law.steep * 0.5 * law.knee
                                                       ? std::sqrt(2.0 * law.knee * law.range / law.steep)
                                                       : law.range / law.steep + 0.5 * law.knee);
        floorLin = std::exp(ln10over20 * (law.threshold - below - 1.0e-6));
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

    State &own = state.vocal;
    if (state.fresh || !own.started)
    {
        // A new instance stands closed.
        state.fresh = false;
        for (auto &c : own.channel)
        {
            clearChannel(c);
            c.gain = floorGain;
        }
        own.started = true;
    }

    constexpr int stretch = 128;
    double full[maxChannels][stretch], treble[maxChannels][stretch]; // |weighted trigger|, signed treble copy
    for (int start = 0; start < numSamples; start += stretch)
    {
        const int count = std::min(stretch, numSamples - start);
        // The weighted trigger of every channel, and its positive treble.
        for (int ch = 0; ch < numChannels; ++ch)
        {
            const float *in = trigger[ch] + start;
            State::Channel &c = own.channel[ch];
            for (int i = 0; i < count; ++i)
            {
                double x = static_cast<double>(in[i]);
                if (!(std::fabs(x) <= 1.0e9)) // not finite or absurd
                    x = x != x ? 0.0 : (x > 0.0 ? 1.0e9 : -1.0e9);
                const double hp = weightGain * runSection(c.z[2], c.z[3], w2, runSection(c.z[0], c.z[1], w1, x));
                full[ch][i] = std::fabs(x + hp);
                treble[ch][i] = hp;
            }
            for (double &z : c.z)
                if (!(std::fabs(z) > 1.0e-30))
                    z = 0.0;
        }

        for (int ch = 0; ch < numChannels; ++ch)
        {
            State::Channel &c = own.channel[ch];
            GainChannel &shared = state.channel[ch];
            const int o = numChannels > 1 ? 1 - ch : ch;
            const double wOwn = numChannels > 1 ? ownWeight[ch] : 1.0, wOther = numChannels > 1 ? otherWeight[ch] : 0.0;
            const double lev = level[ch];
            float *out = gain[ch] + start;
            double g = c.gain, d = c.treble, m = c.linger, slow = c.slow, young = c.young, steady = c.trebleMean;
            double lift = c.trebleLift, riseFrom = c.riseFrom;
            bool rising = c.rising;
            bool open = c.open;
            long long clock = shared.clock;

            for (int i = 0; i < count; ++i)
            {
                // 1, 2. The weighted level over the look-back window.
                const double a = std::max(full[ch][i] * wOwn, full[o][i] * wOther) * lev;
                // The treble that slows the opening is the channel's own trigger's, whatever Key
                // Mix says (with the mixes crossed a channel opened by the other one's burst opens
                // at the plain Attack rate): the level is linked or mixed, this is not. Key Level
                // does not scale it (nor the "just gone" memory below): the recordings with
                // unequal Key Levels show it acting on the level for the law only.
                const double t = treble[ch][i];
                double held = pushWindow(c.latch, a, clock, latchSamples);
                double loudest = pushWindow(shared.window, a, clock++, windowSamples);
                if (midiOpen)
                {
                    loudest = std::max(loudest, midiLevel);
                    held = std::max(held, midiLevel);
                }
                // A follower on the signed treble: up at once, back towards it with one pole. Below a
                // negative treble it goes negative itself, and the opening is then faster than the
                // Attack pole alone (a tone that starts on a negative half-wave).
                if (t > d)
                {
                    if (!rising) // a rise begins: remember where from
                    {
                        riseFrom = std::max(d, 0.0);
                        rising = true;
                    }
                    d = t;
                    lift = rateTrim * (t - riseFrom); // 0 at 48 kHz and below
                }
                else
                {
                    rising = false;
                    d = t + (d - t) * trebleKeep;
                    lift *= trebleKeep;
                }
                // The mean size of the treble (same time constant): a steady high tone counts in
                // full, the peaks of hiss do not.
                steady = std::fabs(t) + (steady - std::fabs(t)) * trebleKeep;
                m *= lingerKeep;

                // 3. The law.
                double aim;
                if (law.flat)
                    aim = 1.0;
                else if (loudest >= thresholdLin)
                {
                    aim = 1.0;
                    open = true;
                    const double above = 1.0 - thresholdLin * lev / loudest;
                    if (above > m)
                        m = above;
                }
                else if (open && held >= closeLin)
                    aim = 1.0;
                else
                {
                    open = false;
                    if (loudest <= floorLin)
                        aim = floorGain;
                    else
                    {
                        if (loudest != c.lastLoudest)
                        {
                            c.lastLoudest = loudest;
                            c.lastAim = std::exp(ln10over20 * lawDb(law, law.threshold - 8.685889638065035 * std::log(loudest)));
                        }
                        aim = c.lastAim;
                    }
                }

                // The slow bound under the aim.
                slow *= tailKeep;
                if (aim > slow)
                    slow = aim;
                if (!law.flat && aim < tailLevel * slow)
                    aim = tailLevel * slow;

                // 4. One pole on the gain.
                if (aim > g)
                    g += (aim - g) / std::max(1.0, attSamples + slowPerLevel * (d + lift));
                else if (aim < g)
                {
                    // With treble in the trigger a closing starts quicker still.
                    double share = relYoung;
                    if (steady > 0.05 * youngLevel)
                    {
                        // (the power is worked out afresh only when the treble has moved by a part in 500)
                        if (std::fabs(steady - c.lastTreble) > 0.002 * steady)
                        {
                            c.lastTreble = steady;
                            c.lastShare = relYoungTreble / (1.0 + std::pow(youngLevel / steady, youngPower));
                        }
                        share += c.lastShare;
                    }
                    g += (aim - g) / std::max(1.0, relSamples * (1.0 - std::min(share, 0.95) * young) + lingerScale * m);
                    young *= youngKeep;
                }
                if (aim >= g)
                    young = 1.0;
                out[i] = static_cast<float>(g);
            }
            if (!(std::fabs(d) > 1.0e-30))
                d = 0.0;
            if (!(m > 1.0e-30))
                m = 0.0;
            c.gain = g;
            c.treble = d;
            c.trebleLift = std::fabs(lift) > 1.0e-30 ? lift : 0.0;
            c.riseFrom = riseFrom;
            c.rising = rising;
            c.linger = m;
            c.trebleMean = steady > 1.0e-30 ? steady : 0.0;
            c.young = young > 1.0e-30 ? young : 0.0;
            c.slow = slow > 1.0e-30 ? slow : 0.0;
            c.open = open;
            shared.clock = clock;
        }
    }
}

float staticGainDb(const UserSettings &settings, float levelDb, bool previouslyOpen) noexcept
{
    const Law law = lawOf(settings);
    const double below = law.threshold - static_cast<double>(levelDb);
    if (previouslyOpen && below <= static_cast<double>(numbers.hystDb))
        return 0.f;
    return static_cast<float>(lawDb(law, below));
}
} // namespace adig::gain::vocal
