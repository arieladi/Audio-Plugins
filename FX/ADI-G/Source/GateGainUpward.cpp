// The Upward style of the gain computer of ADI-G. Owned by the builder of the
// Upward style (see GateGainUpward.h and ROUND2.md).
//
// What the recordings show, and what this file does (every number is in
// GateGainUpwardFitted.inc, written by fit/upward/pipeline.py):
//
//  1. Aim. Every trigger sample is rectified (after Key Mix and Key Level) and
//     put through the static law at once, with no level detector in between:
//     0 dB up to the threshold, (Ratio - 1) dB per dB above it, bent by Knee
//     (a parabola as wide as the knee, centred on the threshold), cut off at
//     Range. The aim is that gain as a factor.
//  2. Hold. The aim is held: the largest aim of the last holdFraction x Hold
//     counts (that many whole samples back, and the present one).
//  3. Every movement is one pole on a factor: per sample the distance to the
//     target is multiplied by 10^(-1 / (T x rate)), T being a "decade time".
//     That multiplier is kept as a 32-bit float, as the reference keeps it
//     (the recordings with long times show its rounding: a Release of 5 s
//     closes 1.4 % faster than its time says, one of 1 s 0.2 % slower); the
//     gain and the followers themselves are doubles.
//  4. Opening. While the held aim is above the gain, the gain moves to it
//     with T = Attack + attackFloorMs.
//  5. Closing. Otherwise the gain falls towards the larger of the held aim
//     and a slow follower p. p follows the held aim: up with T = chargeBaseMs
//     + chargePerAttack x Attack + chargePerHold x Hold, down with T =
//     slowBaseMs + slowPerRelease x Release (a Release under releaseFloorMs
//     counts as that). So the gain lets go quickly after a short sound and
//     slowly after a long one.
//  6. The closing's own time grows with the key and with p: with q, a quick
//     follower of the held aim (up at once, down with T = quickBaseMs +
//     quickPerHold x Hold),
//       T = closeBaseMs + closePerRelease x Release
//           + (closeQuickMs + closeQuickPerRelease x Release) x q
//           + closeSlowMs x p.
//     Right after a loud key the closing is slow; a few milliseconds after
//     the key has gone (q back at 1) it runs at its full speed.
//
// exactKeep is a switch for the fitting tools only: at 0 the multipliers stay
// doubles, which makes the gain a smooth function of the numbers (the
// pipeline's first search needs that). It is 1 in the plug-in.
#include "GateGainUpward.h"
#include "GateGain.h"
#include <algorithm>
#include <cmath>

namespace adig::gain::upward
{
namespace
{
Fit fit = {
#include "GateGainUpwardFitted.inc"
};

const char *const numberNames[] = {
#define ADIG_UPWARD_NUMBER(name) #name,
#include "GateGainUpwardNumbers.h"
#undef ADIG_UPWARD_NUMBER
};
constexpr int numberCount = static_cast<int>(sizeof(numberNames) / sizeof(numberNames[0]));
static_assert(sizeof(Fit) == sizeof(float) * static_cast<size_t>(numberCount));

constexpr double ln10over20 = 0.11512925464970228;
constexpr double maxHoldMs = 250.0;

struct Law
{
    double threshold = 0.0, slope = 0.0, range = 0.0, knee = 0.0;
};

inline Law lawOf(const UserSettings &s) noexcept
{
    Law l;
    l.range = std::clamp(static_cast<double>(s.rangeDb), 0.0, 100.0);
    l.knee = std::clamp(static_cast<double>(s.kneeDb), 0.0, 30.0);
    l.threshold = s.upwardThresholdDb;
    l.slope = std::max(0.0, static_cast<double>(s.upwardRatio) - 1.0);
    return l;
}

// The gain in dB the law gives a level.
inline double lawDb(const Law &l, double levelDb) noexcept
{
    const double d = levelDb - l.threshold;
    double g;
    if (l.knee > 1.0e-9 && d < 0.5 * l.knee)
    {
        const double u = d + 0.5 * l.knee;
        g = u > 0.0 ? l.slope * u * u / (2.0 * l.knee) : 0.0;
    }
    else
        g = d > 0.0 ? l.slope * d : 0.0;
    return std::min(g, l.range);
}

// The multiplier per sample for a decade time of timeMs.
inline double keepOf(double timeMs, double sampleRate, bool asFloat) noexcept
{
    if (!(timeMs > 1.0e-9))
        return 0.0;
    const double k = std::exp(-2302.585092994046 / (timeMs * sampleRate));
    return asFloat ? static_cast<double>(static_cast<float>(k)) : k;
}

inline double pushHold(HoldWindow &w, double v, long long n, long long length) noexcept
{
    const int cap = static_cast<int>(w.value.size());
    if (cap == 0 || length <= 1)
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
} // namespace

const Fit &fitForTools() noexcept { return fit; }
void setFitForTools(const Fit &f) noexcept { fit = f; }
int fitNumberCount() noexcept { return numberCount; }
const char *fitNumberName(int i) noexcept { return numberNames[i]; }
float &fitNumber(Fit &f, int i) noexcept { return reinterpret_cast<float *>(&f)[i]; }

double lookBackSeconds() noexcept { return 0.0; }

void prepare(GainState &state, double sampleRate, int)
{
    // Room for the longest hold window at this rate, as a power of two.
    const double longest = 0.001 * maxHoldMs * std::max(0.f, fit.holdFraction) + 0.001;
    size_t cap = 16;
    while (static_cast<double>(cap) < longest * std::max(sampleRate, 1.0) + 8.0 && cap < (size_t{1} << 24))
        cap <<= 1;
    for (auto &c : state.upward.channel)
    {
        c.hold.value.assign(cap, 0.0);
        c.hold.index.assign(cap, 0);
    }
}

void reset(GainState &state) noexcept
{
    state.upward.clock = 0;
    for (auto &c : state.upward.channel)
    {
        c.gain = c.slow = 1.0;
        c.quick = 1.0;
        c.lastAbs = -1.0;
        c.lastAim = 1.0;
        c.hold.head = c.hold.count = 0;
    }
}

void carryHistory(const GainState &from, GainState &to) noexcept
{
    for (int ch = 0; ch < maxChannels; ++ch)
    {
        to.upward.channel[ch].gain = from.upward.channel[ch].gain;
        to.upward.channel[ch].slow = from.upward.channel[ch].slow;
        to.upward.channel[ch].quick = from.upward.channel[ch].quick;
    }
}

void enter(GainState &state) noexcept
{
    // The style before left its gain in the shared memory, as "amount of
    // signal present": only a gain above 1 means anything here.
    for (int ch = 0; ch < maxChannels; ++ch)
    {
        ChannelState &c = state.upward.channel[ch];
        c.gain = c.slow = 1.0;
        c.quick = 1.0;
        c.lastAbs = -1.0;
        c.hold.head = c.hold.count = 0;
    }
}

void leave(GainState &state) noexcept
{
    for (int ch = 0; ch < maxChannels; ++ch)
    {
        GainChannel &g = state.channel[ch];
        const double y = state.upward.channel[ch].gain;
        g.linear = true;
        g.sA = g.out = y;
        g.open = false;
        g.attWait = 0.0;
        g.env = g.env2 = 0.0;
        g.window.head = g.window.count = 0;
        g.lastOut = 1.0e30;
        g.lastLoudest = -1.0;
        g.lastAim = 1.0e30;
    }
}

void process(GainState &state, const UserSettings &settings, const float *const *trigger, float *const *gain,
             int numChannels, int numSamples, bool) noexcept
{
    numChannels = std::clamp(numChannels, 0, maxChannels);
    if (numSamples <= 0 || numChannels == 0)
        return;
    State &st = state.upward;
    state.fresh = false;

    const Law law = lawOf(settings);
    const double fs = state.sampleRate;
    const double att = std::clamp(static_cast<double>(settings.attackMs), 0.0, 1000.0);
    const double rel = std::clamp(static_cast<double>(settings.releaseMs), static_cast<double>(fit.releaseFloorMs), 5000.0);
    const double hold = std::clamp(static_cast<double>(settings.holdMs), 0.0, maxHoldMs);

    const bool asFloat = fit.exactKeep > 0.5f;
    const double attackKeep = keepOf(att + fit.attackFloorMs, fs, asFloat);
    const double chargeKeep = keepOf(fit.chargeBaseMs + fit.chargePerAttack * att + fit.chargePerHold * hold, fs, asFloat);
    const double slowKeep = keepOf(fit.slowBaseMs + fit.slowPerRelease * rel, fs, asFloat);
    const double quickKeep = keepOf(fit.quickBaseMs + fit.quickPerHold * hold, fs, asFloat);
    // The closing's decade time in ms is closeTime + closeQuick x q + closeSlow x p.
    const double closeTime = fit.closeBaseMs + fit.closePerRelease * rel;
    const double closeQuick = fit.closeQuickMs + fit.closeQuickPerRelease * rel;
    const double closeSlow = fit.closeSlowMs;
    const double closeScale = -2302.585092994046 / fs;
    const long long room = std::max<long long>(1, static_cast<long long>(st.channel[0].hold.value.size()) - 1);
    const long long holdSamples =
        std::clamp<long long>(static_cast<long long>(std::floor(0.001 * fit.holdFraction * hold * fs + 1.0e-9)) + 1, 1, room);

    const bool still = !(law.range > 0.0) || !(law.slope > 0.0);
    const double topAim = std::exp(ln10over20 * law.range);
    // Below this trigger value the law gives 0 dB.
    const double quiet = std::exp(ln10over20 * (law.threshold - 0.5 * law.knee)) * (1.0 - 1.0e-12);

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

    const long long clock0 = st.clock;
    for (int ch = 0; ch < numChannels; ++ch)
    {
        ChannelState &c = st.channel[ch];
        const float *own = trigger[ch];
        const float *other = numChannels > 1 ? trigger[1 - ch] : nullptr;
        float *out = gain[ch];
        const double wOwn = other != nullptr ? ownWeight[ch] : 1.0, wOther = otherWeight[ch], lev = level[ch];
        double y = c.gain, p = c.slow, q = c.quick;
        c.lastAbs = -1.0; // the law may have changed since the last block
        long long clock = clock0;

        for (int i = 0; i < numSamples; ++i)
        {
            double a = std::fabs(static_cast<double>(own[i])) * wOwn;
            if (other != nullptr)
                a = std::max(a, std::fabs(static_cast<double>(other[i])) * wOther);
            a *= lev;
            if (!(a <= 1.0e9)) // not finite or absurd
                a = a != a ? 0.0 : 1.0e9;

            // 1. The aim.
            double aim;
            if (still || a <= quiet)
                aim = 1.0;
            else if (a == c.lastAbs)
                aim = c.lastAim;
            else
            {
                aim = std::min(topAim, std::exp(ln10over20 * lawDb(law, 8.685889638065035 * std::log(a))));
                c.lastAbs = a;
                c.lastAim = aim;
            }
            // 2. Hold.
            const double held = pushHold(c.hold, aim, clock++, holdSamples);

            // The quick follower of the held aim.
            const double target = std::max(held, p);
            q = held > q ? held : held + quickKeep * (q - held);
            // Opening, or closing.
            if (held > y)
                y = held + attackKeep * (y - held);
            else if (y > target)
            {
                const double time = std::max(1.0e-3, closeTime + closeQuick * q + closeSlow * p);
                double keep = std::exp(closeScale / time);
                if (asFloat)
                    keep = static_cast<double>(static_cast<float>(keep));
                y = target + keep * (y - target);
            }
            // The slow follower.
            p = held + (held > p ? chargeKeep : slowKeep) * (p - held);
            if (still)
            {
                y = p = q = 1.0;
            }
            out[i] = static_cast<float>(y);
        }
        c.gain = y;
        c.slow = p;
        c.quick = q;
    }
    st.clock = clock0 + numSamples;
}

float staticGainDb(const UserSettings &settings, float levelDb, bool) noexcept
{
    const Law l = lawOf(settings);
    if (!(l.range > 0.0) || !(l.slope > 0.0))
        return 0.f;
    return static_cast<float>(lawDb(l, levelDb));
}
} // namespace adig::gain::upward
