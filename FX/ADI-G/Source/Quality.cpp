#include "Quality.h"
#include <algorithm>
#include <bit>
#include <cmath>
#include <stdexcept>

namespace adig
{
namespace
{
constexpr std::array timeX{0.f, .1f, .25f, .5f, .7f, .9f, 1.f};
constexpr std::array timeY{0.f, .002f, .05f, .16f, .36f, .91f, 1.f};

float interpolate(float value, const std::array<float, 7>& x, const std::array<float, 7>& y) noexcept
{
    if (!(value > x.front()))
        return y.front();
    for (std::size_t i = 1; i < x.size(); ++i)
        if (value <= x[i])
            return y[i - 1] + (value - x[i - 1]) / (x[i] - x[i - 1]) * (y[i] - y[i - 1]);
    return y.back();
}
} // namespace

float Quality::effectiveLookaheadMs(float normalized) noexcept
{
    const float duration = interpolate(normalized, timeX, timeY);
    return effectiveLookaheadFromMilliseconds(10.f * duration);
}

float Quality::effectiveLookaheadFromMilliseconds(float milliseconds) noexcept
{
    const float stored = interpolate((milliseconds / 10.f) * .19999998807907104f, timeY, timeX);
    return 50.f * interpolate(stored, timeX, timeY);
}

void Quality::prepare(double sampleRate, int blockSize, int multiplier)
{
    if (!std::isfinite(sampleRate) || sampleRate <= 0 || sampleRate > 768000 || blockSize <= 0 ||
        blockSize > 65536 || (multiplier != 1 && multiplier != 2 && multiplier != 4))
        throw std::invalid_argument("Invalid gate quality configuration");
    rate = sampleRate;
    factor = multiplier;
    blockCapacity = blockSize;
    if (factor != 1)
    {
        // Below 8 kHz the first stage already uses the minimum transition width.
        const double filterDesignRate = std::max(8000.0, rate);
        programmeConverter.prepare(filterDesignRate, 2, blockSize, factor);
        keyConverter.prepare(filterDesignRate, 2, blockSize, factor);
    }
    for (auto& buffer : envelopes)
        buffer.resize(static_cast<std::size_t>(blockSize) * static_cast<std::size_t>(factor));
    reserve = static_cast<int>(internalRate() * .01);
    padding = (reserve + factor - 1) / factor * factor - reserve;
    history.resize(std::bit_ceil(static_cast<std::size_t>(reserve + padding + 1)));
    mask = history.size() - 1;
    reset();
}

int Quality::latencySamples(bool lookahead) const noexcept
{
    const int firLatency = factor == 1 ? 0 : programmeConverter.getLatencySamples();
    return firLatency + (lookahead ? (reserve + padding) / factor : 0);
}

void Quality::reset() noexcept
{
    programmeConverter.reset();
    keyConverter.reset();
    head = valid = 0;
    usingDelay = false;
}

void Quality::captureDirectGain(float* const* gains, int frames, GainTrace trace) const noexcept
{
    for (int i = 0; i < frames; ++i)
    {
        float lo = gains[0][i * factor], hi = lo;
        for (int ch = 0; ch < 2; ++ch)
            for (int k = 0; k < factor; ++k)
            {
                const float gain = gains[ch][i * factor + k];
                lo = std::min(lo, gain);
                hi = std::max(hi, gain);
            }
        trace.lowest[i] = lo;
        trace.highest[i] = hi;
    }
}

template <bool capture>
void Quality::mix(float* const* signal, float* const* gains, int samples, bool lookahead, float milliseconds,
                  const std::array<float, 2>& dry, const std::array<float, 2>& wet, GainTrace trace) noexcept
{
    if (!lookahead)
    {
        usingDelay = false;
        if constexpr (capture)
            captureDirectGain(gains, samples / factor, trace);
        for (int ch = 0; ch < 2; ++ch)
        {
            auto* output = signal[ch];
            const auto channel = static_cast<std::size_t>(ch);
            for (int i = 0; i < samples; ++i)
                output[i] *= dry[channel] + gains[ch][i] * wet[channel];
        }
        return;
    }
    if (!usingDelay)
    {
        head = valid = 0;
        usingDelay = true;
    }
    const float ms = std::isfinite(milliseconds) ? std::clamp(milliseconds, 0.f, 10.f) : 0.f;
    const int advance = std::min(reserve, static_cast<int>(static_cast<double>(ms) * .001 * internalRate()));
    const auto signalDelay = static_cast<std::size_t>(reserve + padding);
    const auto gainDelay = signalDelay - static_cast<std::size_t>(advance);
    int phase = 0;
    int hostFrame = 0;
    float lowest = 1.f, highest = 1.f;
    for (int i = 0; i < samples; ++i)
    {
        history[head] = {{signal[0][i], signal[1][i]}, {gains[0][i], gains[1][i]}};
        const auto& delayedSignal = history[(head - signalDelay) & mask];
        const auto& delayedGain = history[(head - gainDelay) & mask];
        if constexpr (capture)
        {
            const float left = valid < signalDelay ? 1.f : delayedGain.gain[0];
            const float right = valid < signalDelay ? 1.f : delayedGain.gain[1];
            const float lo = std::min(left, right), hi = std::max(left, right);
            lowest = phase == 0 ? lo : std::min(lowest, lo);
            highest = phase == 0 ? hi : std::max(highest, hi);
            if (++phase == factor)
            {
                trace.lowest[hostFrame] = lowest;
                trace.highest[hostFrame++] = highest;
                phase = 0;
            }
        }
        for (std::size_t ch = 0; ch < 2; ++ch)
            signal[ch][i] = valid < signalDelay
                                ? 0.f
                                : delayedSignal.signal[ch] * (dry[ch] + delayedGain.gain[ch] * wet[ch]);
        head = (head + 1) & mask;
        valid = std::min(valid + 1, signalDelay);
    }
}
template void Quality::mix<true>(float* const*, float* const*, int, bool, float, const std::array<float, 2>&,
                                 const std::array<float, 2>&, GainTrace) noexcept;
template void Quality::mix<false>(float* const*, float* const*, int, bool, float, const std::array<float, 2>&,
                                  const std::array<float, 2>&, GainTrace) noexcept;
} // namespace adig
