#include "GateAudio.h"
#include <algorithm>
#include <bit>
#include <cmath>
#include <stdexcept>

namespace adig
{
namespace gate = adi::mix::gate;
namespace
{
std::array<float, 2> balanced(float gain, float pan) noexcept
{
    return {gain * (1.f - std::max(0.f, pan)), gain * (1.f + std::min(0.f, pan))};
}
void encode(float* const* signal, int frames) noexcept
{
    for (int i = 0; i < frames; ++i)
    {
        gate::KeyPath::encode(signal[0][i], signal[1][i], signal[0][i], signal[1][i]);
    }
}
void decode(float* const* signal, int frames) noexcept
{
    for (int i = 0; i < frames; ++i)
    {
        gate::KeyPath::decode(signal[0][i], signal[1][i], signal[0][i], signal[1][i]);
    }
}
void scale(float* const* signal, int frames, const std::array<float, 2>& levels) noexcept
{
    for (std::size_t ch = 0; ch < 2; ++ch)
        if (levels[ch] != 1.f)
            juce::FloatVectorOperations::multiply(signal[ch], levels[ch], frames);
}
} // namespace
void GateAudio::Bank::reset() noexcept
{
    stage.reset();
    classic.reset();
    styles.reset();
    keyPath.reset();
}
void GateAudio::prepare(double rate, int maximumFrames)
{
    blockCapacity = std::clamp(maximumFrames, 1, 4096);
    int longest = 0;
    for (std::size_t i = 0; i < banks.size(); ++i)
    {
        const int factor = 1 << i;
        auto& b = banks[i];
        b.stage.prepare(rate, blockCapacity, factor);
        const int length = blockCapacity * factor;
        const double virtualRate = b.stage.internalRate();
        gate::PrepareSpec spec{virtualRate, length, 2, gate::ProcessingContract::CompleteRequests,
                               gate::PreparationPolicy::Plugin};
        if (b.classic.prepare(spec) != gate::Status::Ok || !b.styles.prepare(virtualRate, length))
            throw std::runtime_error("Gate preparation failed");
        if (!b.keyPath.prepare(virtualRate))
            throw std::runtime_error("Gate key preparation failed");
        longest = std::max(longest, b.stage.latencySamples(true));
    }
    const auto ring = std::bit_ceil(static_cast<std::size_t>(longest + 1));
    delayMask = ring - 1;
    for (std::size_t ch = 0; ch < 2; ++ch)
    {
        scratchKey[ch].resize(static_cast<std::size_t>(blockCapacity) * 4);
        scratchMonitor[ch].resize(static_cast<std::size_t>(blockCapacity) * 4);
        bypassDelay[ch].resize(ring);
    }
    reset();
}
void GateAudio::reset() noexcept
{
    for (auto& b : banks)
        b.reset();
    for (auto& b : bypassDelay)
        std::fill(b.begin(), b.end(), 0.f);
    delayHead = 0;
    configured = false;
}
int GateAudio::configure(const Controls& values) noexcept
{
    if (configured && current == values)
        return delay;
    const auto selected = std::clamp(static_cast<int>(values[quality]), 0, 2);
    if (configured && selected != bankIndex)
        banks[static_cast<std::size_t>(selected)].reset();
    auto& b = banks[static_cast<std::size_t>(selected)];
    const auto nextStyle = static_cast<gate::Style>(std::clamp(static_cast<int>(values[style]), 0, 5));
    if (configured && nextStyle != dynamics.style)
    {
        b.classic.reset();
        b.styles.reset();
    }
    bankIndex = selected;
    current = values;
    const bool activeExpert = values[expert] > .5f;
    const bool upward = nextStyle == gate::Style::Upward;
    dynamics.style = nextStyle;
    dynamics.linearKeyMix = values[listen] > .5f;
    dynamics.thresholdDb = values[upward ? upwardThreshold : threshold];
    dynamics.ratio = values[upward ? upwardRatio : ratio];
    dynamics.rangeDb = values[range];
    dynamics.attackSeconds = values[attack] * .001f;
    dynamics.releaseSeconds = values[release] * .001f;
    dynamics.holdMs = values[hold];
    dynamics.kneeDb = values[knee];
    dynamics.leftKeyMix = activeExpert ? values[keyMixL] : 0.f;
    dynamics.rightKeyMix = activeExpert ? values[keyMixR] : 0.f;
    dynamics.leftKeyLevelDb = activeExpert ? values[keyLevelL] : 0.f;
    dynamics.rightKeyLevelDb = activeExpert ? values[keyLevelR] : 0.f;
    keyControls.highPassHz = values[highPass];
    keyControls.lowPassHz = values[lowPass];
    keyControls.leftLevelDb = values[keyLevelL];
    keyControls.rightLevelDb = values[keyLevelR];
    keyControls.leftMix = dynamics.leftKeyMix;
    keyControls.rightMix = dynamics.rightKeyMix;
    keyControls.expert = activeExpert;
    b.keyPath.configure(keyControls);
    inputGains = balanced(values[input], values[inputPan]);
    outputGains = balanced(values[output], values[outputPan]);
    wetGains = activeExpert ? balanced(values[wet], values[wetPan]) : StereoGain{1, 1};
    dryGains = activeExpert ? balanced(values[dry], values[dryPan]) : StereoGain{0, 0};
    lookaheadMs = Quality::effectiveLookaheadFromMilliseconds(values[ahead]);
    delay = b.stage.latencySamples(values[aheadOn] > .5f);
    configured = true;
    return delay;
}
void GateAudio::process(float* const* main, const float* const* key, int frames, bool stereo,
                        bool midiTriggered, bool bypassed, GainTrace trace) noexcept
{
    if (frames <= 0 || frames > blockCapacity)
        return;
    if (delay != 0)
    {
        for (int pos = 0; pos < frames;)
        {
            const auto length = delayMask + 1;
            const auto read = (delayHead - static_cast<std::size_t>(delay)) & delayMask;
            auto count = std::min(static_cast<std::size_t>(frames - pos), length - delayHead);
            // Keep read and write spans disjoint before copying either channel.
            if (bypassed)
                count = std::min({count, length - read, static_cast<std::size_t>(delay),
                                  length - static_cast<std::size_t>(delay)});
            for (std::size_t ch = 0; ch < 2; ++ch)
            {
                auto& ring = bypassDelay[ch];
                std::copy_n(main[ch] + pos, count, ring.data() + delayHead);
                if (bypassed)
                    std::copy_n(ring.data() + read, count, main[ch] + pos);
            }
            delayHead = (delayHead + count) & delayMask;
            pos += static_cast<int>(count);
        }
    }
    if (bypassed)
    {
        if (trace.lowest)
        {
            std::fill_n(trace.lowest, frames, 1.f);
            std::fill_n(trace.highest, frames, 1.f);
        }
        return;
    }
    const bool activeExpert = current[expert] > .5f;
    const bool matrix = activeExpert && current[midSide] > .5f && stereo;
    const bool audition = activeExpert && current[listen] > .5f;
    const bool ext = activeExpert && current[external] > .5f;
    const bool midiOpen = midiTriggered && current[midi] > .5f;
    const bool keyFiltered = activeExpert && (current[highPass] > 5 || current[lowPass] < 30000);
    auto& b = banks[static_cast<std::size_t>(bankIndex)];
    const float* routed[2]{};
    if (ext)
    {
        // Snapshot the optional bus before modifying programme audio. Some hosts alias buses.
        float* copy[2]{scratchMonitor[0].data(), scratchMonitor[1].data()};
        for (int ch = 0; ch < 2; ++ch)
        {
            if (key && key[ch])
                std::copy_n(key[ch], frames, copy[ch]);
            else
                std::fill_n(copy[ch], frames, 0.f);
            routed[ch] = copy[ch];
        }
        if (matrix)
            encode(copy, frames);
    }
    if (matrix)
        encode(main, frames);
    scale(main, frames, inputGains);
    const bool classic = dynamics.style == gate::Style::Classic;
    const bool simple = bankIndex == 0 && delay == 0 && !midiOpen && !keyFiltered && !audition &&
                        wetGains == StereoGain{1, 1} && dryGains == StereoGain{0, 0};
    if (simple)
    {
        float* gains[2]{b.stage.envelope(0), b.stage.envelope(1)};
        float* const* capture = trace.lowest ? gains : nullptr;
        dynamics.keySource = ext ? gate::KeySource::External : gate::KeySource::Internal;
        if (classic)
        {
            (void)b.classic.updateControls(dynamics);
            (void)b.classic.processThresholdRequest(frames, main, ext ? routed : nullptr, ext ? 2 : 0,
                                                    dynamics.thresholdDb, capture);
        }
        else
        {
            (void)b.styles.process(main, ext ? routed : main, frames, dynamics, 0, capture);
        }
        if (capture)
            b.stage.captureDirectGain(capture, frames, trace);
    }
    else
    {
        dynamics.keySource = gate::KeySource::External;
        b.stage.process(
            main, ext ? routed : nullptr, frames, current[aheadOn] > .5f, lookaheadMs,
            audition ? StereoGain{0, 0} : dryGains, audition ? StereoGain{1, 1} : wetGains,
            [&](float* const* signal, const float* const* source, float* const* gains, int count)
            {
                float* filtered[2]{scratchKey[0].data(), scratchKey[1].data()};
                float* monitor[2]{scratchMonitor[0].data(), scratchMonitor[1].data()};
                const float* const* detector = source;
                if (keyFiltered || audition)
                {
                    b.keyPath.process(source, filtered, audition ? monitor : nullptr, count);
                    detector = filtered;
                }
                if (midiOpen)
                {
                    for (auto* plane : filtered)
                        std::fill_n(plane, count, 1.f);
                    detector = filtered;
                }
                if (classic)
                {
                    (void)b.classic.updateControls(dynamics);
                    (void)b.classic.processGains(count, gains, detector, dynamics.thresholdDb);
                }
                else
                {
                    (void)b.styles.processGains(gains, detector, count, dynamics);
                }
                if (audition)
                {
                    for (int ch = 0; ch < 2; ++ch)
                    {
                        std::copy_n(monitor[ch], count, signal[ch]);
                        std::fill_n(gains[ch], count, 1.f);
                    }
                }
            },
            trace);
    }
    scale(main, frames, outputGains);
    if (matrix && !audition)
        decode(main, frames);
}
} // namespace adig
