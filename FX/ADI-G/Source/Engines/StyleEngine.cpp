// SPDX-License-Identifier: AGPL-3.0-or-later
#include "StyleEngine.hpp"
#include "adi/mix/gate/detail/KeyMix.hpp"
#include "adi/mix/gate/detail/ThresholdRamp.hpp"
#include "adi/mix/filters/FiniteInput.hpp"
#include "adi/mix/gate/ControlMapping.hpp"
#include "adi/mix/gate/detail/Envelopes.hpp"
#include "adi/mix/gate/detail/ClassicCurve.hpp"
#include "MovingPeakHold.hpp"
#include <cmath>
#include <numbers>
#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
#include <emmintrin.h>
#define ADI_GATE_PACKED_TIMES 1
#endif

namespace adi::mix::gate
{
namespace
{
using namespace detail::envelopes;
constexpr float toNepers = .1151292546497023f;
float dbGain(float db) noexcept
{
    return exp32(db * toNepers);
}
float envelopeGain(float db) noexcept
{
    return envelopeExp(db * toNepers);
}
float level(float v) noexcept
{
    return std::max(-180.f, log32(v) * 8.68588924407959f);
}
float timeLimit(float t) noexcept
{
    return std::clamp(t, 0.f, 1000.f);
}

float cleanBlend(float slow, float fast, float release) noexcept
{
    const auto first = std::min(fast, 1.f);
    const auto curve = slow * slow * slow * slow * slow * std::sqrt(slow);
    const auto balance = std::clamp((-1.f + release * .0200000014f) + slow * .00416666688f +
                                    curve * (.08333333582f + slow * 1.736110687f), -1.f, 1.f);
    const auto mix = (balance + 1.f) * .5f;
    return first * (1.f - mix) + std::max(first, slow) * mix;
}
struct Follower
{
    Envelope envelope;
    EnvelopePlan plan;
    void reset(float initial) noexcept
    {
        envelope = {};
        envelope.requestReset(initial);
        plan = {};
    }
    float tick(float input, float attack, float release, float smooth, float rate, int position,
               const ExpTable &table) noexcept
    {
        attack = timeLimit(attack);
        release = timeLimit(release);
        smooth = std::clamp(smooth, 0.f, 1.f);
        if (plan.rate != rate || plan.attack != attack || plan.release != release || plan.smoothing != smooth)
            plan.prepare(attack, release, smooth, rate);
        return envelope.step(input, plan, table, position);
    }

    float instantAttack(float input, float release, float rate) noexcept
    {
        // This follower has an instantaneous attack and a signal-dependent release.
        // A rising sample does not consume the release coefficient.
        if (envelope.resetPending)
        {
            envelope.state = envelope.resetInitial;
            envelope.resetPending = false;
        }
        const double delta = static_cast<double>(input) - envelope.state;
        if (delta >= 0)
            envelope.state += delta;
        else
        {
            release = timeLimit(release);
            if (release != plan.release || rate != plan.rate)
            {
                // For guitar this release is at least 0.099 s and the minimum
                // processing rate is 1.2 kHz. Its exponential never leaves
                // the zero-exponent interval, even at the shortest release.
                const float argument = -2.3025851249694824f / (release * rate);
                plan.simpleRelease = 1.f - expReduced(argument);
                plan.release = release;
                plan.rate = rate;
            }
            envelope.state += delta * plan.simpleRelease;
        }
        return static_cast<float>(envelope.state);
    }
};
EnvelopePlan envelopePlan(float attack, float release, float smooth, float rate) noexcept
{
    EnvelopePlan plan;
    plan.prepare(timeLimit(attack), timeLimit(release), std::clamp(smooth, 0.f, 1.f), rate);
    return plan;
}
struct GateCurve
{
    bool open = false;
    float down(float inputDb, float threshold, float ratio, float knee, float hysteresis,
               float limit) noexcept
    {
        const float distance = threshold - inputDb;
        if (distance < 0)
            open = true;
        else if (distance > hysteresis)
            open = false;
        if (open)
            return 0;
        const float half = .5f * knee;
        float amount = distance - half;
        if (knee > epsilon && amount >= -half && amount <= half)
        {
            const auto fraction = distance / knee;
            amount = fraction * fraction * half;
        }
        return std::clamp(amount * (ratio - 1.f), 0.f, limit);
    }
    static float above(float inputDb, float threshold, float ratio, float knee, float limit) noexcept
    {
        auto d = inputDb - threshold;
        const float half = .5f * knee;
        if (knee > epsilon && d >= -half && d <= half)
        {
            const auto fraction = (half + d) / knee;
            d = fraction * fraction * half;
        }
        return std::clamp(d * (ratio - 1.f), 0.f, limit);
    }
};
// The upward controller maps a physical ratio to its dial and back before
// interpolating expansion. Keeping these float operations also preserves
// recall when a target is between labelled dial values.
float upwardExpansion(float ratio) noexcept
{
    const float expansion = ratio - 1.f;
    if (ratio > 4.f)
        return expansion;
    constexpr std::array xs{0.f, 1.f/990.f, 1.f/396.f, 1.f/198.f, 1.f/99.f, 7.f/396.f, 1.f/33.f};
    constexpr std::array ys{0.f, .1f, .2f, .3f, .4f, .5f, .6f};
    const float value = expansion * (1.f / 99.f);
    std::size_t i = 1;
    while (i + 1 < xs.size() && value > xs[i]) ++i;
    const float width = xs[i] - xs[i - 1];
    const float dialWidth = ys[i] - ys[i - 1];
    const float dial = ys[i - 1] + ((value - xs[i - 1]) / width) * dialWidth;
    const float scaled = xs[i - 1] + ((dial - ys[i - 1]) / dialWidth) * width;
    return scaled * 99.f;
}

struct HighPass
{
    double first = 0, second = 0;
    float tick(float x, double b0, double a1, double a2) noexcept
    {
        const double y = b0 * x + first;
        first = -2 * b0 * x + second - a1 * y;
        second = b0 * x - a2 * y;
        return static_cast<float>(y);
    }
};
struct Controls
{
    Style style{};
    float threshold{}, range{}, ratio{}, attack{}, release{}, hold{}, knee{}, ratioTarget{};
    std::array<detail::KeyMix, 2> mixes{};
    std::array<float, 2> keyLevel{1, 1};
    std::uint32_t holdSamples{};
    float initialGain{}, boostedRatio{}, vocalFloor{}, vocalFloorReduction{-1.f};
    float attackTarget{}, releaseTarget{};
    EnvelopePlan frontPlan, gainPlan, secondGainPlan;
    void updateVocalFloor(float level, float expansionRatio) noexcept
    {
        const float reduction = GateCurve{}.down(-180.f, level, expansionRatio, 0.f, 0.f, 180.f);
        if (reduction != vocalFloorReduction)
        {
            vocalFloorReduction = reduction;
            vocalFloor = dbGain(-reduction);
        }
    }
    bool configure(const Settings &s, float rate) noexcept
    {
        const auto valid = [](float x, float lo, float hi) { return x >= lo && x <= hi; };
        if (s.style < Style::Clean || s.style > Style::Ducking || !valid(s.thresholdDb, -60, 0) ||
            !valid(s.rangeDb, 0, 100) || !valid(s.ratio, 1, 100) || !valid(s.kneeDb, 0, 30) ||
            !valid(s.holdMs, 0, 250) || !valid(s.leftKeyMix, -1, 1) || !valid(s.rightKeyMix, -1, 1) ||
            !valid(s.leftKeyLevelDb, -36, 36) || !valid(s.rightKeyLevelDb, -36, 36) ||
            !effectiveAttackSeconds(s.attackSeconds, attackTarget) ||
            !effectiveReleaseSeconds(s.releaseSeconds, releaseTarget))
            return false;
        style = s.style;
        threshold = s.thresholdDb;
        range = s.rangeDb;
        ratioTarget = style == Style::Upward ? upwardExpansion(s.ratio) : s.ratio;
        ratio = style == Style::Upward ? 1.f + ratioTarget : s.ratio;
        hold = s.holdMs * .004f;
        const auto kneeControl = s.kneeDb * (1.f / 30.f);
        knee = kneeControl * 30.f;
        mixes = {detail::KeyMix::from(s.leftKeyMix, s.linearKeyMix),
                 detail::KeyMix::from(s.rightKeyMix, s.linearKeyMix)};
        keyLevel = {dbGain(s.leftKeyLevelDb), dbGain(s.rightKeyLevelDb)};
        const float expansion = ratio - 1;
        boostedRatio = std::min(100.f, ratio + kneeControl * (expansion * (expansion * .2f)));
        float holdTime = 0;
        switch (style)
        {
        case Style::Clean:
            range = std::clamp(range + 1.5f * 2.700000286f, 0.f, 180.f);
            holdTime = hold * 150.f;
            break;
        case Style::Vocal:
            hold = std::clamp(hold + .174999997f, 0.f, 1.f);
            holdTime = hold * 74.99997711f;
            updateVocalFloor(threshold, ratio);
            break;
        case Style::Guitar:
            holdTime = 1.f + hold * 15.00000095f;
            break;
        case Style::Upward:
            holdTime = hold * 150.f;
            break;
        case Style::Ducking:
            holdTime = 1.f + hold * 125.0000229f;
            threshold += kneeControl * 15.f;
            frontPlan = envelopePlan(.000067f, .00499999896f, 0, rate);
            break;
        default:
            return false;
        }
        setTimes(attackTarget, releaseTarget, rate);
        holdSamples = static_cast<std::uint32_t>(static_cast<double>(holdTime * rate) * .001);
        float silentReduction = range;
        if (style == Style::Vocal || style == Style::Clean) {
            const float bound = style == Style::Vocal ? boostedRatio : ratio;
            silentReduction = GateCurve{}.down(-180, threshold, bound, knee,
                    style == Style::Vocal ? 7.f : 10.f, range);
        }
        initialGain = static_cast<float>(std::exp(-static_cast<double>(silentReduction) * .1151292546497023));
        return true;
    }

    template<Style activeStyle>
    void updateMovingTimes(float secondsAttack, float secondsRelease, float rate) noexcept
    {
#if defined(ADI_GATE_PACKED_TIMES)
        if constexpr (activeStyle == Style::Guitar)
        {
            // At these rates even the shortest gain time is at least seven
            // samples. All four exponentials then share the same interval.
            if (rate >= 16000.f)
            {
                const float detectorAttack = .00500000035f + secondsAttack * 19.9999981f;
                const float gainAttack = .00050000008f + secondsAttack * .300000012f;
                const float gainRelease = .00499999896f + secondsRelease;
                const float detectorRelease = .00999999791f + hold * .099999994f;
                const auto times = _mm_setr_ps(detectorAttack, gainAttack, gainRelease, detectorRelease);
                const auto scaled = _mm_mul_ps(times, _mm_set1_ps(rate));
                const auto x = _mm_div_ps(_mm_set1_ps(-2.3025851249694824f), scaled);
                const auto one = _mm_set1_ps(1.f);
                auto y = _mm_set1_ps(.00019875691214110702f);
                y = _mm_add_ps(_mm_mul_ps(y,x), _mm_set1_ps(.001398199936375022f));
                y = _mm_add_ps(_mm_mul_ps(y,x), _mm_set1_ps(.008333452045917511f));
                y = _mm_add_ps(_mm_mul_ps(y,x), _mm_set1_ps(.04166579619050026f));
                y = _mm_add_ps(_mm_mul_ps(y,x), _mm_set1_ps(.1666666567325592f));
                y = _mm_add_ps(_mm_mul_ps(y,x), _mm_set1_ps(.5f));
                const auto ex = _mm_add_ps(_mm_add_ps(_mm_mul_ps(_mm_mul_ps(y,x),x), x), one);
                alignas(16) float coefficients[4];
                _mm_store_ps(coefficients, _mm_sub_ps(one, ex));
                frontPlan.simpleAttack = coefficients[0];
                frontPlan.attack = detectorAttack;
                frontPlan.simpleRelease = coefficients[3];
                frontPlan.release = detectorRelease;
                gainPlan.simpleAttack = coefficients[1];
                gainPlan.attack = gainAttack;
                gainPlan.simpleRelease = coefficients[2];
                gainPlan.release = gainRelease;
                return;
            }
        }
#endif
        setTimes(secondsAttack, secondsRelease, rate);
    }

    void setTimes(float secondsAttack, float secondsRelease, float rate) noexcept
    {
        attack = secondsAttack;
        release = secondsRelease;
        switch (style)
        {
        case Style::Clean:
            // Ratio reduces the additional recovery time down to the user release.
            release = timeLimit(release + std::max(0.f, .8333333135f + (ratio - 1.f) * -.2583332956f));
            break;
        case Style::Vocal:
            release = timeLimit(release + .25f);
            break;
        case Style::Guitar:
            frontPlan.prepare(timeLimit(.00500000035f + attack * 19.9999981f),
                              timeLimit(.00999999791f + hold * .099999994f), 0, rate);
            gainPlan.prepare(timeLimit(.00050000008f + attack * .300000012f),
                             timeLimit(.00499999896f + release), 0, rate);
            break;
        case Style::Ducking:
            gainPlan.prepare(attack, timeLimit(.0250000022f + release * .5f),
                             std::clamp(release * 1.249999762f, 0.f, 1.f), rate);
            secondGainPlan.prepare(0, timeLimit(.05000000447f + release * .09614073485f), hold, rate);
            break;
        default:
            break;
        }
    }
};

struct AutomatedValue
{
    detail::ThresholdRamp ramp;
    double cursor{};
    bool newTarget = false;

    void configure(float value, float rate, float span, bool first) noexcept
    {
        if (first)
            ramp.settle(value);
        else if (value != ramp.target)
        {
            ramp.admit(value, rate, span);
            newTarget = true;
        }
    }
    void beginBlock(int offset) noexcept
    {
        if (offset == 0 || newTarget)
            cursor = ramp.current();
        newTarget = false;
    }
    int remaining() const noexcept { return ramp.length - ramp.index; }

    float next() noexcept
    {
        if (ramp.index >= ramp.length)
            return ramp.target;
        const auto value = static_cast<float>(cursor);
        cursor += ramp.slope;
        ++ramp.index;
        return value;
    }
};
struct Front
{
    detail::MovingPeakHold hold;
    Follower shape, smooth;
    HighPass highA, highB;
    float brightness = 0;
    void reset(Style s) noexcept
    {
        hold.reset();
        shape.reset(s == Style::Ducking ? 1.f : 0.f);
        smooth.reset(0);
        highA = {};
        highB = {};
        brightness = 0;
    }
};
struct Output
{
    std::array<Follower, 4> env;
    GateCurve primary;
    void reset(const Controls &c) noexcept
    {
        primary = {};
        for (auto &e : env)
            e.reset(0);
        switch (c.style)
        {
        case Style::Clean:
            env[0].reset(c.initialGain);
            env[1].reset(c.initialGain * 1.65899992f);
            env[2].reset(std::min(1.f, c.initialGain * 1.65899992f));
            break;
        case Style::Vocal:
            env[2].reset(c.initialGain - c.vocalFloor);
            env[3].reset(c.initialGain - c.vocalFloor);
            break;
        case Style::Guitar:
            env[0].reset(-c.range);
            break;
        case Style::Upward:
        case Style::Ducking:
            for (auto &e : env)
                e.reset(1);
            break;
        default:
            break;
        }
    }
};
} // namespace

float targetGainDb(const Settings& s, float detectorDb, bool previouslyOpen) noexcept
{
    if (!std::isfinite(detectorDb))
        return 0;
    detectorDb = std::max(detectorDb, -180.f);
    if (s.style == Style::Classic)
        return detail::classicTargetGainDb(s, detectorDb, previouslyOpen);
    Controls c;
    if (!c.configure(s, 1.f))
        return 0;
    GateCurve curve{previouslyOpen};
    switch (s.style)
    {
    case Style::Clean:
    {
        const auto slow = dbGain(-curve.down(detectorDb, c.threshold, c.ratio, c.knee, 10, c.range));
        return level(cleanBlend(slow, slow * 1.65899992f, c.release));
    }
    case Style::Vocal:
        return -curve.down(detectorDb, c.threshold, c.boostedRatio, c.knee, 7, c.range);
    case Style::Guitar:
        return -curve.down(detectorDb, c.threshold, c.boostedRatio, c.knee, 0, c.range);
    case Style::Upward:
        return GateCurve::above(detectorDb, c.threshold, c.ratio, c.knee, c.range);
    case Style::Ducking:
        return -GateCurve::above(detectorDb, c.threshold, c.ratio, c.knee, c.range);
    default:
        return 0;
    }
}
struct StyleEngine::Impl
{
    std::array<Front, 2> front;
    std::array<Output, 2> output;
    double b0{}, a1{}, a2{};
    const ExpTable *lut = nullptr;
    float rate = 0;
    int maximum = 0;
    bool active = false;
    bool sharedOutput = false;
    Controls controls{};
    AutomatedValue thresholdControl, attackControl, releaseControl;
    AutomatedValue rangeControl, ratioControl, holdControl;
    AutomatedValue kneeControl;
    Settings current{};
    bool configure(const Settings &settings) noexcept
    {
        if (active && settings == current)
            return true;
        Controls next;
        if (!next.configure(settings, rate))
            return false;
        const bool first = !active || current.style != settings.style;
        thresholdControl.configure(settings.thresholdDb, rate, 120.f, first);
        attackControl.configure(next.attackTarget, rate, 1000.f, first);
        releaseControl.configure(next.releaseTarget, rate, 1000.f, first);
        rangeControl.configure(settings.rangeDb, rate, 180.f, first);
        ratioControl.configure(next.ratioTarget, rate, 100.f, first);
        holdControl.configure(next.hold, rate, 1.f, first);
        if (next.style == Style::Upward || next.style == Style::Vocal)
            kneeControl.configure(settings.kneeDb * (1.f / 30.f), rate, 1.f, first);
        const bool sameKey = next.mixes[0] == next.mixes[1] && next.keyLevel[0] == next.keyLevel[1];
        // These styles use only the combined key after the two independent front ends.
        const bool canShare = sameKey;
        if (first) {
            sharedOutput = canShare;
        } else if (sharedOutput && !canShare) {
            if (next.style == Style::Vocal) {
                // Brightness and the final envelope stay independent throughout.
                output[1].primary = output[0].primary;
                output[1].env[2] = output[0].env[2];
            } else {
                output[1] = output[0];
            }
            sharedOutput = false;
        }
        for (std::size_t i = 0; i < 2; ++i)
        {
            if (first)
            {
                front[i].reset(next.style);
                output[i].reset(next);
            }
            front[i].hold.setWindow(next.holdSamples);
        }
        current = settings;
        controls = next;
        active = true;
        return true;
    }

    float follow(Follower &e, float x, float attack, float release, float smooth, int pos) const noexcept
    {
        return e.tick(x, attack, release, smooth, rate, pos, *lut);
    }
    template<Style style>
    float detect(Front &f, float x, int pos) const noexcept
    {
        const auto &c = controls;
        switch (style)
        {
        case Style::Clean:
            return f.hold.push(
                follow(f.shape, std::abs(x), .0001f, .00999999791f + c.hold * .0800000057f, 0, pos));
        case Style::Ducking:
            return f.hold.push(f.shape.envelope.step(std::abs(x), c.frontPlan, *lut, pos));
        case Style::Vocal:
            f.brightness = f.highB.tick(f.highA.tick(x, b0, a1, a2), b0, a1, a2);
            return f.hold.push(std::abs(x + f.brightness * 19.99999809f));
        case Style::Guitar:
        {
            const auto held = f.hold.push(std::abs(x));
            const auto shortLevel = f.shape.envelope.step(held, c.frontPlan, *lut, pos);
            return f.smooth.instantAttack(shortLevel, .0999999866f + shortLevel * 6.250000477f, rate);
        }
        case Style::Upward:
            return std::abs(x);
        default:
            return 0;
        }
    }

    float vocalTarget(Output& o, float joined, int pos) const noexcept
    {
        const auto& c = controls;
        const float db = level(joined);
        const float g = dbGain(-o.primary.down(db, c.threshold, c.boostedRatio, c.knee, 7, c.range));
        const float difference = g - c.vocalFloor;
        const float low = follow(o.env[2], difference, 0, 1, 1, pos);
        return std::max(difference, low * (c.release * .02000000142f));
    }
    float vocalOutput(Output& o, float target, float high, float activity, int pos) const noexcept
    {
        const auto& c = controls;
        const float trans = follow(o.env[0], high * 50.f, 0, .0250000022f, 0, pos);
        const float release = (activity * (c.hold * 12.5f) + c.release * .200000003f) + high * 49.99999237f;
        return follow(o.env[3], target, c.attack + trans * .416666657f, release, c.release * .200000003f, pos)
             + c.vocalFloor;
    }
    float upwardLift(float x) const noexcept
    {
        const auto& c = controls;
        const float db = x > 0 ? std::max(-180.f, std::log10(x) * 20.f) : -180.f;
        const auto excess = GateCurve::above(db, c.threshold, c.ratio, c.knee, c.range);
        return static_cast<float>(std::exp(static_cast<double>(excess) * .1151292546497023));
    }
    float upwardEnvelope(Output& o, float held, int pos) const noexcept
    {
        const auto& c = controls;
        const auto slow =
            follow(o.env[0], held, (.149999991f + c.attack * 4.999999046f) + c.hold * 1.49999988f,
                   .5f + c.release * 4.999999046f, 0, pos);
        const auto quick = follow(o.env[1], held, 0, .00499999896f + c.hold * .25000009f, 0, pos);
        const auto release =
            (c.release * .5f + quick * (.08333333582f + c.release * .416666657f)) + slow * .00833333563f;
        return follow(o.env[2], std::max(held, slow), .00020000005f + c.attack, release, 0, pos);
    }
    template<Style style>
    float gain(Output &o, float x, int pos) const noexcept
    {
        const auto &c = controls;
        switch (style)
        {
        case Style::Clean:
        {
            const auto g = dbGain(-o.primary.down(level(x), c.threshold, c.ratio, c.knee, 10, c.range));
            const auto slow =
                follow(o.env[0], g, .199999988f, 1.49999988f + c.release * 2.500000477f, 0, pos);
            const auto fast = follow(o.env[1], g * 1.65899992f, c.attack * 1.499999523f,
                                     c.release * .1200000048f, .0249999985f + c.release * .1200000048f, pos);
            const auto target = cleanBlend(slow, fast, c.release);
            const auto recovery = (.0250000022f + c.release * .05000000075f) + slow * .02083333395f +
                                  fast * (c.hold * .2083333135f + c.release * .03333333507f);
            return follow(o.env[2], target, .00020000005f, recovery, 0, pos);
        }
        case Style::Guitar:
            return envelopeGain(o.env[0].envelope.step(
                -o.primary.down(level(x), c.threshold, c.boostedRatio, c.knee, 0, c.range), c.gainPlan, *lut, pos));
        case Style::Ducking:
        {
            const auto depth = GateCurve::above(level(x), c.threshold, c.ratio, c.knee, c.range);
            const auto first = o.env[0].envelope.step(depth, c.gainPlan, *lut, pos);
            return envelopeGain(-o.env[1].envelope.step(first, c.secondGainPlan, *lut, pos));
        }
        default:
            return 1;
        }
    }
    template <bool gainsOnly, bool publish = false>
    bool run(float *const *dest, const float *const *key, int frames, const Settings &settings,
             int offset, float *const *gainsNow = nullptr) noexcept
    {
        if (!dest || !dest[0] || !dest[1] || dest[0] == dest[1] || frames < 0 || frames > maximum ||
            offset < 0 || offset > maximum - frames || rate <= 0 || !configure(settings))
            return false;
        switch (settings.style) {
        case Style::Clean:   return render<Style::Clean, gainsOnly, publish>(dest,key,frames,offset,gainsNow);
        case Style::Vocal:   return render<Style::Vocal, gainsOnly, publish>(dest,key,frames,offset,gainsNow);
        case Style::Guitar:  return render<Style::Guitar, gainsOnly, publish>(dest,key,frames,offset,gainsNow);
        case Style::Upward:  return render<Style::Upward, gainsOnly, publish>(dest,key,frames,offset,gainsNow);
        case Style::Ducking: return render<Style::Ducking, gainsOnly, publish>(dest,key,frames,offset,gainsNow);
        default: return false;
        }
    }
    template<Style style, bool gainsOnly, bool publish>
    bool render(float *const *dest, const float *const *key, int frames,
                int offset, float *const *gainsNow) noexcept
    {
        const int timeFrames = std::max(attackControl.remaining(), releaseControl.remaining());
        constexpr bool hasShapeRamps = style != Style::Classic;
        int shapeFrames = hasShapeRamps
            ? std::max({ rangeControl.remaining(), ratioControl.remaining(), holdControl.remaining() }) : 0;
        if constexpr (style == Style::Upward || style == Style::Vocal)
            shapeFrames = std::max(shapeFrames, kneeControl.remaining());
        const int moving = std::min(frames, std::max({ thresholdControl.remaining(), timeFrames, shapeFrames }));
        if (moving > 0)
        {
            // Continue all accumulators across slices of the same callback.
            thresholdControl.beginBlock(offset);
            attackControl.beginBlock(offset);
            releaseControl.beginBlock(offset);
            const float settledThreshold = controls.threshold;
            const float kneeOffset = settledThreshold - current.thresholdDb;
            int startOfTimeOnly = 0;
            if constexpr (hasShapeRamps)
            {
                if (shapeFrames > 0)
                {
                    rangeControl.beginBlock(offset);
                    ratioControl.beginBlock(offset);
                    holdControl.beginBlock(offset);
                    if constexpr (style == Style::Upward || style == Style::Vocal)
                        kneeControl.beginBlock(offset);
                    startOfTimeOnly = std::min(moving, shapeFrames);
                    if (timeFrames > 0)
                        renderRange<style, gainsOnly, publish, true, true, true>(dest, key, 0, startOfTimeOnly, offset, gainsNow, kneeOffset);
                    else
                        renderRange<style, gainsOnly, publish, true, false, true>(dest, key, 0, startOfTimeOnly, offset, gainsNow, kneeOffset);
                    const float knee = style == Style::Vocal || style == Style::Upward
                        ? kneeControl.ramp.target : current.kneeDb * (1.f / 30.f);
                    const bool holdSettled = setShape<style>(rangeControl.ramp.target, ratioControl.ramp.target,
                                                            holdControl.ramp.target, knee);
                    if (holdSettled && startOfTimeOnly < moving && timeFrames == 0)
                        controls.updateMovingTimes<style>(controls.attackTarget, controls.releaseTarget, rate);
                }
            }
            if (timeFrames > 0)
                renderRange<style, gainsOnly, publish, true, true>(dest, key, startOfTimeOnly, moving, offset, gainsNow, kneeOffset);
            else
                renderRange<style, gainsOnly, publish, true, false>(dest, key, startOfTimeOnly, moving, offset, gainsNow, kneeOffset);
            controls.threshold = settledThreshold;
            if constexpr (style == Style::Vocal)
                controls.updateVocalFloor(settledThreshold, controls.ratio);
            if (timeFrames > 0 || shapeFrames > 0)
                controls.setTimes(controls.attackTarget, controls.releaseTarget, rate);
        }
        renderRange<style, gainsOnly, publish, false, false>(dest, key, moving, frames, offset, gainsNow, 0.f);
        if (frames > 0) {
            thresholdControl.ramp.demanded = true;
            if constexpr (hasShapeRamps)
                rangeControl.ramp.demanded = ratioControl.ramp.demanded = holdControl.ramp.demanded = true;
            if constexpr (style == Style::Upward || style == Style::Vocal)
                kneeControl.ramp.demanded = true;
            if constexpr (style == Style::Upward) {
                // At unity the lift bypasses both time-dependent followers. Keep
                // a time edit immediate until a detector first asks for lift.
                if (!attackControl.ramp.demanded &&
                    (output[0].env[0].envelope.state != 1. || (!sharedOutput && output[1].env[0].envelope.state != 1.)))
                    attackControl.ramp.demanded = releaseControl.ramp.demanded = true;
            } else {
                attackControl.ramp.demanded = releaseControl.ramp.demanded = true;
            }
        }
        return true;
    }

    template<Style style>
    bool setShape(float range, float ratio, float hold, float knee) noexcept
    {
        const bool ratioChanged = ratio != controls.ratio;
        if constexpr (style == Style::Clean)
            range = std::min(180.f, range + 1.5f * 2.700000286f);
        controls.range = range;
        if constexpr (style == Style::Vocal || style == Style::Upward)
            controls.knee = knee * 30.f;
        controls.ratio = style == Style::Upward ? 1.f + ratio : ratio;
        if constexpr (style == Style::Guitar || style == Style::Vocal)
        {
            const float expansion = ratio - 1.f;
            controls.boostedRatio = std::min(100.f, ratio + knee * (expansion * (expansion * .2f)));
        }
        if constexpr (style == Style::Vocal)
            controls.updateVocalFloor(controls.threshold, ratio);
        if (hold != controls.hold)
        {
            controls.hold = hold;
            const float ms = style == Style::Upward || style == Style::Clean ? hold * 150.f :
                style == Style::Vocal ? hold * 74.99997711f : 1.f + hold * (style == Style::Guitar ? 15.00000095f : 125.0000229f);
            const auto samples = static_cast<std::uint32_t>(ms * static_cast<float>(static_cast<double>(rate) * .001));
            if (samples != controls.holdSamples)
            {
                controls.holdSamples = samples;
                for (auto& detector : front)
                    detector.hold.setWindow(samples);
            }
            return true;
        }
        return style == Style::Clean && ratioChanged;
    }

    template<Style style, bool gainsOnly, bool publish, bool moving, bool movingTimes, bool movingShape = false>
    void renderRange(float *const *dest, const float *const *key, int first, int end,
                     int offset, float *const *gainsNow, float kneeOffset) noexcept
    {
        for (int n = first; n < end; ++n)
        {
            if constexpr (moving)
            {
                const float threshold = thresholdControl.next() + kneeOffset;
                if constexpr (style == Style::Vocal && !movingShape)
                    if (threshold != controls.threshold)
                        controls.updateVocalFloor(threshold, controls.ratio);
                controls.threshold = threshold;
            }
            if constexpr (movingShape)
            {
                const float knee = style == Style::Vocal || style == Style::Upward
                    ? kneeControl.next() : current.kneeDb * (1.f / 30.f);
                const bool holdChanged = setShape<style>(rangeControl.next(), ratioControl.next(), holdControl.next(), knee);
                if constexpr (!movingTimes)
                    if (holdChanged)
                        controls.updateMovingTimes<style>(controls.attackTarget, controls.releaseTarget, rate);
            }
            if constexpr (movingTimes)
            {
                const float a = attackControl.next();
                const float r = releaseControl.next();
                controls.updateMovingTimes<style>(a, r, rate);
            }
            const int pos = offset + n;
            float detector[2];
            for (std::size_t ch = 0; ch < 2; ++ch)
            {
                float x = key && key[ch] ? filters::finiteInput(key[ch][n]) : 0.f;
                detector[ch] = detect<style>(front[ch], std::clamp(x, -1e20f, 1e20f), pos);
            }
            const auto joined = [&](std::size_t ch) {
                return controls.mixes[ch].apply(detector[0], detector[1]) * controls.keyLevel[ch];
            };
            float channelGain[2];
            if constexpr (style == Style::Vocal) {
                const float removed = 1.f - dbGain(-std::max(0.f, level(std::max(detector[0], detector[1])) - controls.threshold));
                const auto activity = follow(output[0].env[1], removed, 0, controls.hold * .2999999523f, 0, pos);
                const float leftTarget = vocalTarget(output[0], joined(0), pos);
                const float rightTarget = sharedOutput ? leftTarget : vocalTarget(output[1], joined(1), pos);
                channelGain[0] = vocalOutput(output[0], leftTarget, front[0].brightness, activity, pos);
                channelGain[1] = vocalOutput(output[1], rightTarget, front[1].brightness, activity, pos);
            } else if constexpr (style == Style::Upward) {
                const float leftLift = upwardLift(joined(0));
                const float rightLift = sharedOutput ? leftLift : upwardLift(joined(1));
                // Both peak queues must be current when the user unlinks the channels.
                const float leftHeld = front[0].hold.push(leftLift);
                const float rightHeld = front[1].hold.push(rightLift);
                channelGain[0] = upwardEnvelope(output[0], leftHeld, pos);
                channelGain[1] = sharedOutput ? channelGain[0] : upwardEnvelope(output[1], rightHeld, pos);
            } else {
                channelGain[0] = gain<style>(output[0], joined(0), pos);
                channelGain[1] = sharedOutput ? channelGain[0] : gain<style>(output[1], joined(1), pos);
            }
            for (std::size_t ch = 0; ch < 2; ++ch) {
                const float envelope = channelGain[ch];
                if constexpr (publish)
                    gainsNow[ch][n] = envelope;
                if constexpr (gainsOnly)
                    dest[ch][n] = envelope;
                else
                    dest[ch][n] = filters::finiteInput(filters::finiteInput(dest[ch][n]) * envelope);
            }
        }
    }
};
StyleEngine::StyleEngine() : impl(std::make_unique<Impl>()) {}
StyleEngine::~StyleEngine() = default;
bool StyleEngine::prepare(double fs, int maximumFrames)
{
    if (!std::isfinite(fs) || fs < 1200 || fs > 768000. * 4 || maximumFrames < 1 ||
        maximumFrames > (1 << 24))
        return false;
    auto candidate = std::make_unique<Impl>();
    candidate->rate = static_cast<float>(fs);
    candidate->maximum = maximumFrames;
    // Clean and Upward reach 150 ms; the remaining styles require less.
    const auto maxHold = static_cast<std::uint32_t>(std::ceil(.150 * fs)) + 1;
    for (auto &f : candidate->front)
        f.hold.prepare(maxHold);
    candidate->lut = &detail::envelopes::sharedTable();
    const float omega = static_cast<float>(std::min(9999.998046875, fs * .98) * std::numbers::pi / fs);
    const double k = std::tan(.5f * omega), damping = std::sqrt(2.f);
    const auto norm = 1. / (1. + k * k + damping * k);
    candidate->b0 = norm;
    candidate->a1 = 2. * (k * k - 1.) * norm;
    candidate->a2 = (1. + k * k - damping * k) * norm;
    impl.swap(candidate);
    return true;
}
void StyleEngine::reset() noexcept
{
    impl->active = false;
}
bool StyleEngine::process(float *const *out, const float *const *key, int frames, const Settings &s,
                          int offset, float *const *gainsNow) noexcept
{
    if (gainsNow)
    {
        if (!gainsNow[0] || !gainsNow[1] || gainsNow[0] == gainsNow[1])
            return false;
        return impl->run<false, true>(out, key, frames, s, offset, gainsNow);
    }
    return impl->run<false>(out, key, frames, s, offset);
}
bool StyleEngine::processGains(float *const *out, const float *const *key, int frames, const Settings &s,
                               int offset) noexcept
{
    return impl->run<true>(out, key, frames, s, offset);
}
} // namespace adi::mix::gate
