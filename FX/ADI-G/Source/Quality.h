#pragma once

#include "../../ADI-L/Source/Dsp/Multirate.h"
#include <array>
#include <vector>

namespace adig
{
struct GainTrace
{
    float* lowest{};
    float* highest{};
};
// One streaming quality. Buffers and FIR state are allocated at prepare time.
// The key may alias the programme; an internal key uses the same interpolation.
class Quality
{
  public:
    void prepare(double sampleRate, int blockSize, int multiplier);
    void reset() noexcept;
    int latencySamples(bool lookahead) const noexcept;
    double internalRate() const noexcept { return rate * factor; }
    static float effectiveLookaheadMs(float normalized) noexcept;
    static float effectiveLookaheadFromMilliseconds(float milliseconds) noexcept;
    void captureDirectGain(float* const* gains, int frames, GainTrace trace) const noexcept;
    float* envelope(int ch) noexcept { return envelopes[static_cast<std::size_t>(ch)].data(); }

    // The callback reads the unattenuated upsampled programme/key and writes
    // one linear envelope per channel. The gain stage is evaluated only once.
    template <class Detector>
    void process(float* const* main, const float* const* externalKey, int frames, bool lookahead,
                 float milliseconds, const std::array<float, 2>& dry, const std::array<float, 2>& wet,
                 Detector&& detector, GainTrace trace = {}) noexcept
    {
        if (frames <= 0 || frames > blockCapacity)
            return;
        auto* const* signal = factor == 1 ? main : programmeConverter.upsample(main, frames);
        const float* const* key = signal;
        if (externalKey != nullptr)
            key = factor == 1 ? externalKey : keyConverter.upsample(externalKey, frames);
        const int count = frames * factor;
        float* gains[2]{envelopes[0].data(), envelopes[1].data()};
        detector(signal, key, gains, count);
        if (trace.lowest != nullptr)
            mix<true>(signal, gains, count, lookahead, milliseconds, dry, wet, trace);
        else
            mix<false>(signal, gains, count, lookahead, milliseconds, dry, wet, {});
        if (factor != 1)
        {
            if (externalKey != nullptr)
                keyConverter.finishUpsampling();
            programmeConverter.downsample(main, frames);
        }
    }

  private:
    template <bool capture>
    void mix(float* const* signal, float* const* gains, int samples, bool lookahead, float milliseconds,
             const std::array<float, 2>& dry, const std::array<float, 2>& wet, GainTrace) noexcept;
    struct History
    {
        float signal[2]{};
        float gain[2]{};
    };
    double rate = 48000.0;
    int blockCapacity = 0, factor = 1, reserve = 0, padding = 0;
    std::size_t head = 0, mask = 0;
    bool usingDelay = false;
    std::size_t valid = 0;
    adil::Multirate programmeConverter, keyConverter;
    std::array<std::vector<float>, 2> envelopes;
    std::vector<History> history;
};
} // namespace adig
