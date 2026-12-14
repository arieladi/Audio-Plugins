// The signal path of ADI-G, rebuilt from recordings of the reference.
//
// What a block goes through (every step was read from the measurement pack;
// fit/README.md names the recordings and the scripts):
//
//   input --+--> [late by the latency] ------------------------> dry, bypass
//           |
//           +--> (mid/side) -> Input Level, Input Pan --+--> look-ahead delay
//                                                       |    -> up -> x gain -> down
//                 key bus (mid/side) or the line above -+--> key filters
//                                                            -> up -> delay -> gain computer
//
//   out = Output Level, Output Pan ( Wet Level, Wet Pan (gated)
//                                    + Dry Level, Dry Pan (late input) ), then left/right
//
// Listen to Key plays the filtered key with Key Level and Key Mix, not late.
// Bypass plays the late input. Numbers found by fitting are in
// GatePathFitted.h (generated); everything else here is plain arithmetic.
#include "GatePath.h"
#include "GatePathFitted.h"
#include <algorithm>
#include <cmath>
#include <cstring>

namespace adig::path
{
namespace
{
using detail::Delay;
using detail::DownStage;
using detail::Halfband;
using detail::KeyFilter;
using detail::Ramp;
using detail::UpStage;

constexpr double pi = 3.14159265358979323846;
constexpr float keyHighPassOffHz = 5.f;     // the low end of the control: filter out of circuit
constexpr float keyLowPassOffHz = 30000.f;  // the high end of the control: filter out of circuit

// ---------------------------------------------------------------- set-up

// Modified Bessel function of the first kind, order 0 (power series).
double besselI0(double x)
{
    double sum = 1.0, term = 1.0;
    const double quarter = 0.25 * x * x;
    for (int k = 1; k < 200; ++k)
    {
        term *= quarter / (static_cast<double>(k) * static_cast<double>(k));
        sum += term;
        if (term < 1e-18 * sum)
            break;
    }
    return sum;
}

// Kaiser's estimate of the order of a low-pass with the stop-band figure of
// GatePathFitted.h and a transition of `transition` (fraction of the sampling
// rate), rounded to the nearest multiple of four; `half` is half of it.
int halfbandHalf(double transition)
{
    const double order = (fitted::oversamplingStopbandDb - 7.95) / (14.36 * transition);
    const int half = 2 * static_cast<int>(std::lround(order / 4.0));
    return std::clamp(half, 2, 512);
}

// A Kaiser-window half-band low-pass of 2 * half + 1 taps (the end taps are
// zero). The interpolator's two branches each get unit gain; the decimator is
// scaled to unit gain as a whole.
void designHalfband(Halfband &filter, int half)
{
    const double beta = 0.1102 * (fitted::oversamplingStopbandDb - 8.7);
    const double i0Beta = besselI0(beta);
    const auto folded = static_cast<std::size_t>(half / 2);
    std::vector<double> odd(static_cast<std::size_t>(half));
    double oddSum = 0.0;
    for (int i = 0; i < half; ++i)
    {
        const double offset = static_cast<double>(2 * i + 1 - half); // odd, from the centre
        const double position = offset / static_cast<double>(half);
        const double window = besselI0(beta * std::sqrt(std::max(0.0, 1.0 - position * position))) / i0Beta;
        const double argument = pi * offset * 0.5;
        odd[static_cast<std::size_t>(i)] = 0.5 * std::sin(argument) / argument * window;
        oddSum += odd[static_cast<std::size_t>(i)];
    }
    filter.half = half;
    filter.up.resize(folded);
    filter.down.resize(folded);
    const double total = 0.5 + oddSum;
    for (std::size_t i = 0; i < folded; ++i)
    {
        filter.up[i] = static_cast<float>(odd[i] / oddSum);
        filter.down[i] = static_cast<float>(odd[i] / total);
    }
    filter.downCentre = static_cast<float>(0.5 / total);
}

void prepareDelay(Delay &delay, int capacity)
{
    int size = 16;
    while (size < capacity + 1)
        size *= 2;
    delay.data.assign(static_cast<std::size_t>(size), 0.f);
    delay.mask = size - 1;
    delay.position = 0;
}

void clearDelay(Delay &delay) noexcept
{
    std::fill(delay.data.begin(), delay.data.end(), 0.f);
    delay.position = 0;
}

void clearUp(UpStage &stage) noexcept { std::fill(stage.buffer.begin(), stage.buffer.end(), 0.f); }

void clearDown(DownStage &stage) noexcept
{
    std::fill(stage.even.begin(), stage.even.end(), 0.f);
    std::fill(stage.odd.begin(), stage.odd.end(), 0.f);
}

void clearFilter(KeyFilter &filter) noexcept
{
    for (auto &channel : filter.memory)
        channel.fill(0.0);
}

// ---------------------------------------------------------------- pieces

// out[i] = in[i - delaySamples]. in and out may be the same.
void runDelay(Delay &delay, const float *in, float *out, int count, int delaySamples) noexcept
{
    float *const data = delay.data.data();
    const int mask = delay.mask;
    int position = delay.position;
    if (delaySamples <= 0)
    {
        for (int i = 0; i < count; ++i)
        {
            const float x = in[i];
            data[position] = x;
            out[i] = x;
            position = (position + 1) & mask;
        }
    }
    else
    {
        for (int i = 0; i < count; ++i)
        {
            const float x = in[i];
            out[i] = data[(position - delaySamples) & mask];
            data[position] = x;
            position = (position + 1) & mask;
        }
    }
    delay.position = position;
}

// count samples in, 2 * count out, late by filter.half output samples.
void runUp(const Halfband &filter, UpStage &stage, const float *in, float *out, int count) noexcept
{
    const int half = filter.half;
    const int folded = half / 2;
    float *const buffer = stage.buffer.data();
    std::memcpy(buffer + half, in, static_cast<std::size_t>(count) * sizeof(float));
    const float *const taps = filter.up.data();
    for (int n = 0; n < count; ++n)
    {
        const float *const newest = buffer + half + n;
        const float *const oldest = buffer + n + 1;
        float sum = 0.f;
        for (int i = 0; i < folded; ++i)
            sum += taps[i] * (newest[-i] + oldest[i]);
        out[2 * n] = buffer[folded + n];
        out[2 * n + 1] = sum;
    }
    std::memmove(buffer, buffer + count, static_cast<std::size_t>(half) * sizeof(float));
}

// 2 * count samples in, count out, late by filter.half input samples.
void runDown(const Halfband &filter, DownStage &stage, const float *in, float *out, int count) noexcept
{
    const int half = filter.half;
    const int folded = half / 2;
    float *const even = stage.even.data();
    float *const odd = stage.odd.data();
    for (int n = 0; n < count; ++n)
    {
        even[folded + n] = in[2 * n];
        odd[half + n] = in[2 * n + 1];
    }
    const float *const taps = filter.down.data();
    const float centre = filter.downCentre;
    for (int n = 0; n < count; ++n)
    {
        const float *const newest = odd + half + n - 1;
        const float *const oldest = odd + n;
        float sum = centre * even[n];
        for (int i = 0; i < folded; ++i)
            sum += taps[i] * (newest[-i] + oldest[i]);
        out[n] = sum;
    }
    std::memmove(even, even + count, static_cast<std::size_t>(folded) * sizeof(float));
    std::memmove(odd, odd + count, static_cast<std::size_t>(half) * sizeof(float));
}

// Second-order Butterworth section by the bilinear transform with the corner
// frequency pre-warped (textbook); the pack's Listen to Key impulses fit it.
void designKeyFilter(KeyFilter &filter, bool highPass, double frequency, double rate) noexcept
{
    // A corner above the top share of the rate is held there (the pack's
    // Low Pass 29700 Hz at 48 kHz).
    const double corner = std::clamp(frequency, 1.0, fitted::keyFilterTopShareOfRate * rate);
    const double k = std::tan(pi * corner / rate);
    const double norm = 1.0 / (1.0 + k / fitted::keyFilterQ + k * k);
    if (highPass)
    {
        filter.b0 = norm;
        filter.b1 = -2.0 * norm;
        filter.b2 = norm;
    }
    else
    {
        filter.b0 = k * k * norm;
        filter.b1 = 2.0 * filter.b0;
        filter.b2 = filter.b0;
    }
    filter.a1 = 2.0 * (k * k - 1.0) * norm;
    filter.a2 = (1.0 - k / fitted::keyFilterQ + k * k) * norm;
    filter.frequency = frequency;
}

void updateKeyFilter(KeyFilter &filter, bool highPass, float frequency, double rate) noexcept
{
    const bool active = highPass ? frequency > keyHighPassOffHz : frequency < keyLowPassOffHz;
    if (!active)
    {
        if (filter.active)
            clearFilter(filter);
        filter.active = false;
        return;
    }
    if (!filter.active || static_cast<double>(frequency) != filter.frequency)
        designKeyFilter(filter, highPass, static_cast<double>(frequency), rate);
    filter.active = true;
}

// Keeps filter memory out of the very small numbers that slow a processor down.
inline double settled(double value) noexcept { return std::abs(value) < 1e-100 ? 0.0 : value; }

// One or two channels through all sections. Two channels share each loop, so
// that the processor can work on both at once.
void runKeyFilter(KeyFilter &filter, float *const *samples, int channels, int count) noexcept
{
    const double b0 = filter.b0, b1 = filter.b1, b2 = filter.b2, a1 = filter.a1, a2 = filter.a2;
    double *const left = filter.memory[0].data();
    double *const right = filter.memory[1].data();
    for (int section = 0; section < fitted::keyFilterSections; ++section)
    {
        double z1 = left[2 * section], z2 = left[2 * section + 1];
        if (channels >= 2)
        {
            double w1 = right[2 * section], w2 = right[2 * section + 1];
            float *const l = samples[0];
            float *const r = samples[1];
            for (int i = 0; i < count; ++i)
            {
                const double xl = static_cast<double>(l[i]), xr = static_cast<double>(r[i]);
                const double yl = b0 * xl + z1, yr = b0 * xr + w1;
                z1 = b1 * xl - a1 * yl + z2;
                w1 = b1 * xr - a1 * yr + w2;
                z2 = b2 * xl - a2 * yl;
                w2 = b2 * xr - a2 * yr;
                l[i] = static_cast<float>(yl);
                r[i] = static_cast<float>(yr);
            }
            right[2 * section] = settled(w1);
            right[2 * section + 1] = settled(w2);
        }
        else
        {
            float *const l = samples[0];
            for (int i = 0; i < count; ++i)
            {
                const double x = static_cast<double>(l[i]);
                const double y = b0 * x + z1;
                z1 = b1 * x - a1 * y + z2;
                z2 = b2 * x - a2 * y;
                l[i] = static_cast<float>(y);
            }
        }
        left[2 * section] = settled(z1);
        left[2 * section + 1] = settled(z2);
    }
}

void setRamp(Ramp &ramp, float target, int steps, bool jump) noexcept
{
    if (jump)
    {
        ramp.value = ramp.start = ramp.target = target;
        ramp.left = 0;
    }
    else if (target != ramp.target)
    {
        ramp.start = ramp.value;
        ramp.target = target;
        ramp.length = steps;
        ramp.left = steps;
    }
}

// The value for this sample; then one step on.
inline float nextRamp(Ramp &ramp) noexcept
{
    const float value = ramp.value;
    if (ramp.left > 0)
    {
        // Computed from the two ends each time, so that nothing adds up.
        --ramp.left;
        const double done = static_cast<double>(ramp.length - ramp.left) / static_cast<double>(ramp.length);
        ramp.value = ramp.left == 0 ? ramp.target
                                    : static_cast<float>(static_cast<double>(ramp.start) +
                                                         done * (static_cast<double>(ramp.target) -
                                                                 static_cast<double>(ramp.start)));
    }
    return value;
}

// A pan control lowers one channel in a straight line and leaves the other.
inline float panGain(float pan, int channel) noexcept
{
    if (channel == 0)
        return pan > 0.f ? 1.f - pan : 1.f;
    return pan < 0.f ? 1.f + pan : 1.f;
}

// A level with its pan, for one block: either two fixed factors or a course
// per sample in the two `course` planes.
struct LevelAndPan
{
    bool moving = false;
    float fixed[2]{1.f, 1.f};
    const float *course[2]{nullptr, nullptr};
};

LevelAndPan takeLevelAndPan(Ramp &level, Ramp &pan, bool stereo, int count, float *courseLeft,
                            float *courseRight) noexcept
{
    LevelAndPan result;
    if (level.left == 0 && pan.left == 0)
    {
        result.fixed[0] = level.value * (stereo ? panGain(pan.value, 0) : 1.f);
        result.fixed[1] = level.value * (stereo ? panGain(pan.value, 1) : 1.f);
        return result;
    }
    result.moving = true;
    result.course[0] = courseLeft;
    result.course[1] = courseRight;
    for (int i = 0; i < count; ++i)
    {
        const float amplitude = nextRamp(level);
        const float position = nextRamp(pan);
        courseLeft[i] = amplitude * (stereo ? panGain(position, 0) : 1.f);
        courseRight[i] = amplitude * (stereo ? panGain(position, 1) : 1.f);
    }
    return result;
}

inline void applyLevelAndPan(const LevelAndPan &gain, int channel, float *samples, int count) noexcept
{
    if (gain.moving)
    {
        const float *const course = gain.course[channel];
        for (int i = 0; i < count; ++i)
            samples[i] *= course[i];
    }
    else if (gain.fixed[channel] != 1.f)
    {
        const float factor = gain.fixed[channel];
        for (int i = 0; i < count; ++i)
            samples[i] *= factor;
    }
}

inline void toMidSide(float *left, float *right, int count) noexcept
{
    const auto scale = static_cast<float>(fitted::midSideScale);
    for (int i = 0; i < count; ++i)
    {
        const float l = left[i], r = right[i];
        left[i] = scale * (l + r);
        right[i] = scale * (r - l);
    }
}

inline void toLeftRight(float *mid, float *side, int count) noexcept
{
    const float back = 0.5f / static_cast<float>(fitted::midSideScale);
    for (int i = 0; i < count; ++i)
    {
        const float m = mid[i], s = side[i];
        mid[i] = back * (m - s);
        side[i] = back * (m + s);
    }
}

int oversamplingLatency(const PathState &state, int oversampling) noexcept
{
    if (oversampling == 1)
        return state.stage1.half;
    if (oversampling == 2)
        return state.stage1.half + state.stage2.half / 2;
    return 0;
}

// Everything the gated signal and the trigger pass through, and the gate
// itself, as new. The late input (dry and bypass) is left alone.
void resetWetPath(PathState &state) noexcept
{
    for (int c = 0; c < maxChannels; ++c)
    {
        const auto index = static_cast<std::size_t>(c);
        clearDelay(state.lookaheadDelay[index]);
        clearDelay(state.triggerDelay[index]);
        clearUp(state.audioUp1[index]);
        clearUp(state.audioUp2[index]);
        clearUp(state.triggerUp1[index]);
        clearUp(state.triggerUp2[index]);
        clearDown(state.audioDown1[index]);
        clearDown(state.audioDown2[index]);
    }
    clearFilter(state.highPass);
    clearFilter(state.lowPass);
    for (auto &gainState : state.gainState)
        gain::reset(gainState);
}
} // namespace

void prepare(PathState &state, double hostRate, int maxBlock)
{
    const double rate = hostRate > 1.0 ? hostRate : 48000.0;
    const int block = std::max(1, maxBlock);
    state.hostRate = rate;
    state.maxBlock = block;

    state.lookaheadLatency = static_cast<int>(std::lround(fitted::lookaheadSeconds * rate));
    state.levelRampSteps =
        std::max(1, static_cast<int>(std::lround(fitted::levelRampSeconds * rate)) - fitted::levelRampShorterBy);
    state.panRampSteps = std::max(1, static_cast<int>(std::lround(fitted::panRampSeconds * rate)));
    state.listenFadeSteps = std::max(1, static_cast<int>(std::lround(fitted::listenFadeSeconds * rate)));
    state.bypassFadeSteps = std::max(1, static_cast<int>(std::lround(fitted::bypassFadeSeconds * rate)));

    // First stage: flat up to the pass-band edge (or the same share of a
    // lower rate), stopping at the mirror of that edge. Second stage: fixed.
    const double edge = std::min(fitted::oversamplingPassbandHz, rate * (fitted::oversamplingPassbandHz / 44100.0));
    designHalfband(state.stage1, halfbandHalf((rate - 2.0 * edge) / (2.0 * rate)));
    designHalfband(state.stage2, halfbandHalf(fitted::oversamplingStage2Transition));

    const int latencyMax = state.lookaheadLatency + oversamplingLatency(state, 1) + oversamplingLatency(state, 2);
    const auto size1 = static_cast<std::size_t>(block);
    const auto size2 = static_cast<std::size_t>(2 * block);
    const auto size4 = static_cast<std::size_t>(4 * block);
    const auto half1 = static_cast<std::size_t>(state.stage1.half);
    const auto half2 = static_cast<std::size_t>(state.stage2.half);
    for (int c = 0; c < maxChannels; ++c)
    {
        const auto index = static_cast<std::size_t>(c);
        prepareDelay(state.inputDelay[index], latencyMax);
        prepareDelay(state.lookaheadDelay[index], 4 * state.lookaheadLatency);
        prepareDelay(state.triggerDelay[index], 4 * state.lookaheadLatency + 4);
        state.audioUp1[index].buffer.assign(half1 + size1, 0.f);
        state.triggerUp1[index].buffer.assign(half1 + size1, 0.f);
        state.audioUp2[index].buffer.assign(half2 + size2, 0.f);
        state.triggerUp2[index].buffer.assign(half2 + size2, 0.f);
        state.audioDown1[index].even.assign(half1 / 2 + size1, 0.f);
        state.audioDown1[index].odd.assign(half1 + size1, 0.f);
        state.audioDown2[index].even.assign(half2 / 2 + size2, 0.f);
        state.audioDown2[index].odd.assign(half2 + size2, 0.f);
        state.late[index].assign(size1, 0.f);
        state.wet[index].assign(size1, 0.f);
        state.trigger[index].assign(size1, 0.f);
        state.listen[index].assign(size1, 0.f);
        state.twice[index].assign(size2, 0.f);
        state.audioOs[index].assign(size4, 0.f);
        state.triggerOs[index].assign(size4, 0.f);
        state.gainOs[index].assign(size4, 1.f);
    }
    for (auto &plane : state.factor)
        plane.assign(size1, 1.f);
    state.fade.assign(size1, 0.f);

    gain::prepare(state.gainState[0], rate, block);
    gain::prepare(state.gainState[1], 2.0 * rate, 2 * block);
    gain::prepare(state.gainState[2], 4.0 * rate, 4 * block);
    reset(state);
}

void reset(PathState &state) noexcept
{
    resetWetPath(state);
    for (auto &delay : state.inputDelay)
        clearDelay(delay);
    state.highPass.active = false;
    state.lowPass.active = false;
    state.started = false;
    state.bypassPosition = 0;
    state.bypassWait = 0;
    state.wetIdle = false;
    state.wetPosition = state.listenFadeSteps;
}

int latencySamples(const PathState &state, const UserSettings &settings) noexcept
{
    const int oversampling = std::clamp(settings.oversampling, 0, 2);
    return (settings.lookaheadOn ? state.lookaheadLatency : 0) + oversamplingLatency(state, oversampling);
}

void process(PathState &state, const UserSettings &settings, const Block &block) noexcept
{
    const int channels = std::clamp(block.numChannels, 1, maxChannels);
    const int count = block.numSamples;
    if (count <= 0 || count > state.maxBlock || block.main == nullptr)
        return;
    const bool stereo = channels == 2;
    const bool report = block.gainLow != nullptr && block.gainHigh != nullptr;
    if (report)
    {
        std::fill_n(block.gainLow, count, 1.f);
        std::fill_n(block.gainHigh, count, 1.f);
    }

    // What the settings mean now. With Expert Mode off the reference ignores
    // Mid/Side, External Key, the key filters, Listen to Key and the wet and
    // dry controls; the input and output pans stay.
    const bool expert = settings.expertMode;
    const bool midSide = expert && settings.midSide && stereo;
    const bool external = expert && settings.externalKey;
    const bool listenWanted = expert && settings.listenToKey;
    const bool bypassWanted = settings.bypass || block.hostBypassed;
    const int oversampling = std::clamp(settings.oversampling, 0, 2);
    const int factor = 1 << oversampling;
    const int latency = latencySamples(state, settings);

    // Oversampling or Enable Lookahead moved: the reference starts over (its
    // output is silent for the new latency and its gate begins closed).
    const bool first = !state.started;
    if (!first && (oversampling != state.oversampling || settings.lookaheadOn != state.lookaheadOn))
    {
        resetWetPath(state);
        for (auto &delay : state.inputDelay)
            clearDelay(delay);
    }
    state.oversampling = oversampling;
    state.lookaheadOn = settings.lookaheadOn;

    setRamp(state.inputLevel, settings.inputAmplitude, state.levelRampSteps, first);
    setRamp(state.outputLevel, settings.outputAmplitude, state.levelRampSteps, first);
    setRamp(state.wetLevel, expert ? settings.wetAmplitude : 1.f, state.levelRampSteps, first);
    setRamp(state.dryLevel, expert ? settings.dryAmplitude : 0.f, state.levelRampSteps, first);
    setRamp(state.inputPan, settings.inputPan, state.panRampSteps, first);
    setRamp(state.outputPan, settings.outputPan, state.panRampSteps, first);
    setRamp(state.wetPan, expert ? settings.wetPan : 0.f, state.panRampSteps, first);
    setRamp(state.dryPan, expert ? settings.dryPan : 0.f, state.panRampSteps, first);
    if (first)
    {
        state.bypassPosition = bypassWanted ? state.bypassFadeSteps : 0;
        state.wetIdle = bypassWanted;
        state.bypassWait = 0;
        state.wetPosition = listenWanted ? 0 : state.listenFadeSteps;
        state.started = true;
    }

    // The input, late by the latency: what Dry Level and Bypass play.
    float *late[maxChannels]{};
    for (int c = 0; c < channels; ++c)
    {
        const auto index = static_cast<std::size_t>(c);
        late[c] = state.late[index].data();
        runDelay(state.inputDelay[index], block.main[c], late[c], count, latency);
    }

    // Fully bypassed: the late input and nothing else. The reference's gate
    // does not follow the audio meanwhile (it is found closed afterwards).
    if (bypassWanted && state.bypassPosition >= state.bypassFadeSteps)
    {
        state.wetIdle = true;
        for (int c = 0; c < channels; ++c)
            std::memcpy(block.main[c], late[c], static_cast<std::size_t>(count) * sizeof(float));
        // The level and pan controls keep moving while nothing is heard.
        for (Ramp *ramp : {&state.inputLevel, &state.outputLevel, &state.wetLevel, &state.dryLevel, &state.inputPan,
                           &state.outputPan, &state.wetPan, &state.dryPan})
            if (ramp->left > 0)
            {
                ramp->left = 0;
                ramp->value = ramp->target;
            }
        state.wetPosition = listenWanted ? 0 : state.listenFadeSteps;
        return;
    }
    if (state.wetIdle)
    {
        // Leaving bypass: the wet path starts as new, and the fade back waits
        // until its first samples have come through.
        state.wetIdle = false;
        resetWetPath(state);
        const int grid = fitted::bypassWaitGrid;
        state.bypassWait = (latency + grid - 1) / grid * grid;
    }

    float *wet[maxChannels]{};
    float *trigger[maxChannels]{};
    for (int c = 0; c < channels; ++c)
    {
        const auto index = static_cast<std::size_t>(c);
        wet[c] = state.wet[index].data();
        trigger[c] = state.trigger[index].data();
        std::memcpy(wet[c], block.main[c], static_cast<std::size_t>(count) * sizeof(float));
    }

    // Input side: mid/side, Input Level and Input Pan.
    if (midSide)
        toMidSide(wet[0], wet[1], count);
    {
        const LevelAndPan input = takeLevelAndPan(state.inputLevel, state.inputPan, stereo, count,
                                                  state.factor[0].data(), state.factor[1].data());
        for (int c = 0; c < channels; ++c)
            applyLevelAndPan(input, c, wet[c], count);
    }

    // The trigger: the key bus as it comes (mid/side when that is on), or the
    // signal just made. Then the key filters.
    if (external)
    {
        if (block.key == nullptr || block.keyChannels <= 0)
        {
            for (int c = 0; c < channels; ++c)
                std::fill_n(trigger[c], count, 0.f);
        }
        else if (!stereo && block.keyChannels >= 2)
        {
            for (int i = 0; i < count; ++i)
                trigger[0][i] = 0.5f * (block.key[0][i] + block.key[1][i]);
        }
        else
        {
            for (int c = 0; c < channels; ++c)
                std::memcpy(trigger[c], block.key[std::min(c, block.keyChannels - 1)],
                            static_cast<std::size_t>(count) * sizeof(float));
        }
        if (midSide)
            toMidSide(trigger[0], trigger[1], count);
    }
    else
    {
        for (int c = 0; c < channels; ++c)
            std::memcpy(trigger[c], wet[c], static_cast<std::size_t>(count) * sizeof(float));
    }
    updateKeyFilter(state.highPass, true, expert ? settings.keyHighPassHz : keyHighPassOffHz, state.hostRate);
    updateKeyFilter(state.lowPass, false, expert ? settings.keyLowPassHz : keyLowPassOffHz, state.hostRate);
    if (state.highPass.active)
        runKeyFilter(state.highPass, trigger, channels, count);
    if (state.lowPass.active)
        runKeyFilter(state.lowPass, trigger, channels, count);

    // Listen to Key: each output channel plays what its detector is fed: the
    // key with that channel's Key Level and Key Mix. Not delayed, not decoded
    // from mid/side, and Wet, Dry and Output controls do not touch it.
    const bool listening = listenWanted || state.wetPosition < state.listenFadeSteps;
    float *listen[maxChannels]{};
    if (listening)
    {
        const float levelLeft = std::pow(10.f, settings.keyLevelLeftDb / 20.f);
        const float levelRight = std::pow(10.f, settings.keyLevelRightDb / 20.f);
        listen[0] = state.listen[0].data();
        if (stereo)
        {
            listen[1] = state.listen[1].data();
            const float mixLeft = std::clamp(settings.keyMixLeft, -1.f, 1.f);
            const float mixRight = std::clamp(settings.keyMixRight, -1.f, 1.f);
            const float leftFromLeft = levelLeft * 0.5f * (1.f - mixLeft), leftFromRight = levelLeft * 0.5f * (1.f + mixLeft);
            const float rightFromLeft = levelRight * 0.5f * (1.f - mixRight),
                        rightFromRight = levelRight * 0.5f * (1.f + mixRight);
            for (int i = 0; i < count; ++i)
            {
                const float l = trigger[0][i], r = trigger[1][i];
                listen[0][i] = leftFromLeft * l + leftFromRight * r;
                listen[1][i] = rightFromLeft * l + rightFromRight * r;
            }
        }
        else
        {
            for (int i = 0; i < count; ++i)
                listen[0][i] = levelLeft * trigger[0][i];
        }
    }

    // Look-ahead: the audio waits; the trigger waits less (never less than
    // one sample), at the rate the gate runs at.
    const int lookaheadAudio = settings.lookaheadOn ? state.lookaheadLatency : 0;
    int triggerLate = oversampling == 1 ? fitted::triggerLagPerStage
                      : oversampling == 2 ? 3 * fitted::triggerLagPerStage
                                          : 0;
    if (settings.lookaheadOn)
    {
        // The look-ahead in whole samples, rounded down (the small addition
        // only keeps a time like 2 ms from landing just under a whole sample).
        const double ahead = static_cast<double>(std::clamp(settings.lookaheadMs, 0.f, 10.f)) * state.hostRate *
                             static_cast<double>(factor) / 1000.0;
        triggerLate += std::max(fitted::minimumTriggerDelay,
                                factor * state.lookaheadLatency - static_cast<int>(std::floor(ahead + 1e-4)));
    }
    // (The audio's own wait is applied at the rate the gate runs at, below:
    // a whole number of host samples either way, so the result is the same.)

    // The gate, at the host rate or at two or four times it. Where the trigger
    // is the very signal that is gated (no key bus, no key filter), it is not
    // raised to the higher rate a second time: the raised audio is used, and
    // the trigger's own filter memory is kept in step so that nothing jumps
    // when one of those controls is moved.
    const bool sameSignal = !external && !state.highPass.active && !state.lowPass.active;
    const int countOs = count * factor;
    gain::GainState &gainState = state.gainState[static_cast<std::size_t>(oversampling)];
    const float *triggerOs[maxChannels]{};
    float *audioOs[maxChannels]{};
    float *gainOs[maxChannels]{};
    for (int c = 0; c < channels; ++c)
    {
        const auto index = static_cast<std::size_t>(c);
        float *const triggerUp = state.triggerOs[index].data();
        gainOs[c] = state.gainOs[index].data();
        if (oversampling == 0)
        {
            audioOs[c] = wet[c];
            if (lookaheadAudio > 0)
                runDelay(state.lookaheadDelay[index], wet[c], wet[c], count, lookaheadAudio);
            if (triggerLate > 0)
            {
                runDelay(state.triggerDelay[index], trigger[c], triggerUp, count, triggerLate);
                triggerOs[c] = triggerUp;
            }
            else
                triggerOs[c] = trigger[c];
            continue;
        }
        float *const twice = state.twice[index].data();
        audioOs[c] = state.audioOs[index].data();
        if (oversampling == 1)
            runUp(state.stage1, state.audioUp1[index], wet[c], audioOs[c], count);
        else
        {
            runUp(state.stage1, state.audioUp1[index], wet[c], twice, count);
            runUp(state.stage2, state.audioUp2[index], twice, audioOs[c], 2 * count);
        }
        if (sameSignal)
        {
            std::memcpy(state.triggerUp1[index].buffer.data(), state.audioUp1[index].buffer.data(),
                        static_cast<std::size_t>(state.stage1.half) * sizeof(float));
            if (oversampling == 2)
                std::memcpy(state.triggerUp2[index].buffer.data(), state.audioUp2[index].buffer.data(),
                            static_cast<std::size_t>(state.stage2.half) * sizeof(float));
            runDelay(state.triggerDelay[index], audioOs[c], triggerUp, countOs, triggerLate);
        }
        else
        {
            if (oversampling == 1)
                runUp(state.stage1, state.triggerUp1[index], trigger[c], triggerUp, count);
            else
            {
                runUp(state.stage1, state.triggerUp1[index], trigger[c], twice, count);
                runUp(state.stage2, state.triggerUp2[index], twice, triggerUp, 2 * count);
            }
            runDelay(state.triggerDelay[index], triggerUp, triggerUp, countOs, triggerLate);
        }
        if (lookaheadAudio > 0)
            runDelay(state.lookaheadDelay[index], audioOs[c], audioOs[c], countOs, factor * lookaheadAudio);
        triggerOs[c] = triggerUp;
    }
    gain::process(gainState, settings, triggerOs, gainOs, channels, countOs, block.notesHeld);
    for (int c = 0; c < channels; ++c)
    {
        const auto index = static_cast<std::size_t>(c);
        float *const audio = audioOs[c];
        const float *const gains = gainOs[c];
        for (int i = 0; i < countOs; ++i)
            audio[i] *= gains[i];
        if (oversampling == 1)
            runDown(state.stage1, state.audioDown1[index], audio, wet[c], count);
        else if (oversampling == 2)
        {
            float *const twice = state.twice[index].data();
            runDown(state.stage2, state.audioDown2[index], audio, twice, 2 * count);
            runDown(state.stage1, state.audioDown1[index], twice, wet[c], count);
        }
    }
    if (report)
        for (int i = 0; i < count; ++i)
        {
            float low = gainOs[0][i * factor], high = low;
            for (int c = 0; c < channels; ++c)
                for (int k = 0; k < factor; ++k)
                {
                    const float g = gainOs[c][i * factor + k];
                    low = std::min(low, g);
                    high = std::max(high, g);
                }
            block.gainLow[i] = low;
            block.gainHigh[i] = high;
        }

    // Output side: Wet and Dry (the dry signal is the untouched input, late,
    // in mid/side when that is on), Output Level and Pan, back to left/right.
    {
        const LevelAndPan wetGain = takeLevelAndPan(state.wetLevel, state.wetPan, stereo, count, state.factor[0].data(),
                                                    state.factor[1].data());
        for (int c = 0; c < channels; ++c)
            applyLevelAndPan(wetGain, c, wet[c], count);
    }
    if (state.dryLevel.value != 0.f || state.dryLevel.left > 0)
    {
        // The trigger planes are free now: use them for the dry signal.
        for (int c = 0; c < channels; ++c)
            std::memcpy(trigger[c], late[c], static_cast<std::size_t>(count) * sizeof(float));
        if (midSide)
            toMidSide(trigger[0], trigger[1], count);
        const LevelAndPan dryGain = takeLevelAndPan(state.dryLevel, state.dryPan, stereo, count, state.factor[0].data(),
                                                    state.factor[1].data());
        for (int c = 0; c < channels; ++c)
        {
            applyLevelAndPan(dryGain, c, trigger[c], count);
            for (int i = 0; i < count; ++i)
                wet[c][i] += trigger[c][i];
        }
    }
    else if (state.dryPan.left > 0)
    {
        state.dryPan.left = 0;
        state.dryPan.value = state.dryPan.target;
    }
    {
        const LevelAndPan output = takeLevelAndPan(state.outputLevel, state.outputPan, stereo, count,
                                                   state.factor[0].data(), state.factor[1].data());
        for (int c = 0; c < channels; ++c)
            applyLevelAndPan(output, c, wet[c], count);
    }
    if (midSide)
        toLeftRight(wet[0], wet[1], count);

    // Listen to Key and the processed signal change places in a straight
    // cross-fade. On the way back the reference does not play the key itself
    // but half of its size (LIVE group, Listen to Key switched off).
    if (listening)
    {
        const int steps = state.listenFadeSteps;
        const float stepSize = 1.f / static_cast<float>(steps);
        int wetPosition = state.wetPosition;
        for (int i = 0; i < count; ++i)
        {
            const float wetMix = wetPosition >= steps ? 1.f : static_cast<float>(wetPosition) * stepSize;
            const float keyMix = 1.f - wetMix;
            if (listenWanted)
            {
                for (int c = 0; c < channels; ++c)
                    wet[c][i] = wetMix * wet[c][i] + keyMix * listen[c][i];
                wetPosition = std::max(0, wetPosition - 1);
            }
            else
            {
                for (int c = 0; c < channels; ++c)
                    wet[c][i] = wetMix * wet[c][i] + keyMix * 0.5f * std::abs(listen[c][i]);
                wetPosition = std::min(steps, wetPosition + 1);
            }
        }
        state.wetPosition = wetPosition;
    }

    // Bypass: a straight cross-fade with the late input.
    if (bypassWanted || state.bypassPosition > 0)
    {
        const int steps = state.bypassFadeSteps;
        const float stepSize = 1.f / static_cast<float>(steps);
        int position = state.bypassPosition;
        int wait = state.bypassWait;
        for (int i = 0; i < count; ++i)
        {
            if (position >= steps)
            {
                for (int c = 0; c < channels; ++c)
                    wet[c][i] = late[c][i];
            }
            else if (position > 0)
            {
                const float mix = static_cast<float>(position) * stepSize;
                for (int c = 0; c < channels; ++c)
                    wet[c][i] += mix * (late[c][i] - wet[c][i]);
            }
            if (bypassWanted)
                position = std::min(steps, position + 1);
            else if (wait > 0)
                --wait;
            else
                position = std::max(0, position - 1);
        }
        state.bypassPosition = position;
        state.bypassWait = bypassWanted ? 0 : wait;
    }

    for (int c = 0; c < channels; ++c)
        std::memcpy(block.main[c], wet[c], static_cast<std::size_t>(count) * sizeof(float));
}

float keyFilterResponseDb(const UserSettings &settings, double hostRate, float frequencyHz) noexcept
{
    if (!settings.expertMode || !(hostRate > 0.0) || !(frequencyHz > 0.f))
        return 0.f;
    const double omega = 2.0 * pi * std::min(static_cast<double>(frequencyHz), 0.5 * hostRate) / hostRate;
    const double c1 = std::cos(omega), s1 = std::sin(omega), c2 = std::cos(2.0 * omega), s2 = std::sin(2.0 * omega);
    double db = 0.0;
    for (int kind = 0; kind < 2; ++kind)
    {
        const bool highPass = kind == 0;
        const float frequency = highPass ? settings.keyHighPassHz : settings.keyLowPassHz;
        if (highPass ? !(frequency > keyHighPassOffHz) : !(frequency < keyLowPassOffHz))
            continue;
        KeyFilter filter;
        designKeyFilter(filter, highPass, static_cast<double>(frequency), hostRate);
        const double numRe = filter.b0 + filter.b1 * c1 + filter.b2 * c2, numIm = -(filter.b1 * s1 + filter.b2 * s2);
        const double denRe = 1.0 + filter.a1 * c1 + filter.a2 * c2, denIm = -(filter.a1 * s1 + filter.a2 * s2);
        const double power = (numRe * numRe + numIm * numIm) / std::max(1e-300, denRe * denRe + denIm * denIm);
        db += static_cast<double>(fitted::keyFilterSections) * 10.0 * std::log10(std::max(power, 1e-30));
    }
    return static_cast<float>(std::max(db, -300.0));
}
} // namespace adig::path
