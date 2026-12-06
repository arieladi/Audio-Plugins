#pragma once

#include "FiniteSample.h"

#include "Multirate.h"

#include <array>
#if !defined(ADI_DSP_FORCE_SCALAR) && (defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2))
#include <immintrin.h>
#include <cstdint>
#endif

namespace adil
{
class TruePeakDetector
{
public:
    void prepare(double sampleRate, int channels, int maximumFrames)
    {
        const auto rate = static_cast<float>(sampleRate);
        factor = 8;
        while (factor > 2 && rate * factor > 384001.0f)
            factor /= 2;
        interpolator.prepare(sampleRate, channels, maximumFrames, factor, 60.0f, rate * 0.45351472f);
        delay = interpolator.getLatencySamples() / 2;
        maximumBlock = maximumFrames;
        states.resize(static_cast<std::size_t>(channels));
#if defined(ADIL_STEREO_AVX_OBJECT) && !defined(ADI_DSP_FORCE_SCALAR) && !defined(ADI_DISABLE_MULTIRATE_AVX) && !defined(ADIL_DISABLE_TP_STEREO)
        const auto stagingSize = channels > 0 && multirate_detail::avxAvailable()
            ? static_cast<std::size_t>(maximumFrames) + static_cast<std::size_t>(delay) + 5 : 0;
        contiguous.assign(stagingSize, 0.0f);
#endif
        for (auto& state : states)
        {
            state.history.assign(std::bit_ceil(static_cast<std::size_t>(delay + 12)), 0.0f);
            state.mask = state.history.size() - 1;
            state.position = 0;
        }
    }

    void reset() noexcept
    {
        interpolator.reset();
        for (auto& state : states)
        {
            std::fill(state.history.begin(), state.history.end(), 0.0f);
            state.position = 0;
        }
    }

    bool process(const float* const* input, float* const* output, int frames, float margin = 0.0f) noexcept
    {
        if (!input || !output || frames < 0 || frames > maximumBlock || !std::isfinite(margin) || margin < 0.0f)
            return false;
        for (std::size_t channel = 0; channel < states.size(); ++channel)
            if (!input[channel] || !output[channel])
                return false;
        const auto oversampled = interpolator.upsample(input, frames);
        if (!oversampled)
            return false;
#if defined(ADIL_STEREO_AVX_OBJECT) && !defined(ADI_DSP_FORCE_SCALAR) && !defined(ADI_DISABLE_MULTIRATE_AVX) && !defined(ADIL_DISABLE_TP_STEREO)
        if (!contiguous.empty() && frames > 0
            && (canUseContiguousWindow(input, output, frames)
                || (states.size() == 2 && stereoBuffersDisjoint(input, output, frames))))
        {
            if (factor == 2) processAvx<2>(input, output, oversampled, frames, margin);
            else if (factor == 4) processAvx<4>(input, output, oversampled, frames, margin);
            else processAvx<8>(input, output, oversampled, frames, margin);
            interpolator.finishUpsampling();
            return true;
        }
#endif
        for (std::size_t channel = 0; channel < states.size(); ++channel)
        {
            auto& state = states[channel];
            for (int frame = 0; frame < frames; ++frame)
            {
                state.position = (state.position + 1) & state.mask;
                state.history[state.position] = finiteSample(input[channel][frame]);
                float peak = 0.0f;
                for (int phase = 0; phase < factor; ++phase)
                    peak = std::max(peak, std::abs(oversampled[channel][frame * factor + phase]));
                peak *= 1.0f + margin;
#if !defined(ADI_DSP_FORCE_SCALAR) && (defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2))
                auto samples = _mm_setzero_ps();
                for (std::size_t tap = 0; tap < coefficients.size(); ++tap)
                {
                    const auto inputSample = _mm_set1_ps(state.history[(state.position - delay - 5 + tap) & state.mask]);
                    samples = _mm_add_ps(samples, _mm_mul_ps(_mm_loadu_ps(coefficients[tap].data()), inputSample));
                }
                std::array<float, 4> phases;
                _mm_storeu_ps(phases.data(), samples);
                for (const auto sample : phases) peak = std::max(peak, std::abs(sample));
#else
                for (std::size_t phase = 0; phase < 4; ++phase)
                {
                    float sample = 0.0f;
                    for (std::size_t tap = 0; tap < coefficients.size(); ++tap)
                        sample += coefficients[tap][phase] * state.history[(state.position - delay - 5 + tap) & state.mask];
                    peak = std::max(peak, std::abs(sample));
                }
#endif
                output[channel][frame] = peak;
            }
        }
        interpolator.finishUpsampling();
        return true;
    }

    int getLatencySamples() const noexcept { return delay; }
    int getFactor() const noexcept { return factor; }

private:
#if defined(ADIL_STEREO_AVX_OBJECT) && !defined(ADI_DSP_FORCE_SCALAR) && !defined(ADI_DISABLE_MULTIRATE_AVX) && !defined(ADIL_DISABLE_TP_STEREO)
    static bool overlaps(const void* left, const void* right, std::uintptr_t bytes) noexcept
    {
        const auto a = reinterpret_cast<std::uintptr_t>(left);
        const auto b = reinterpret_cast<std::uintptr_t>(right);
        return a <= b ? b - a < bytes : a - b < bytes;
    }

    bool canUseContiguousWindow(const float* const* input, float* const* output, int frames) const noexcept
    {
        if (frames < 8 || delay < 6) return false;
        const auto bytes = static_cast<std::uintptr_t>(frames) * sizeof(float);
        // Complete each plane in scalar channel order. Within a plane, exact
        // in-place use is safe; shifted overlap needs the scalar read/write order.
        for (std::size_t channel = 0; channel < states.size(); ++channel)
            if (input[channel] != output[channel] && overlaps(input[channel], output[channel], bytes))
                return false;
        return true;
    }

    static bool stereoBuffersDisjoint(const float* const* input, float* const* output, int frames) noexcept
    {
        const auto bytes = static_cast<std::uintptr_t>(frames) * sizeof(float);
        if (overlaps(output[0], output[1], bytes)) return false;
        for (int destination = 0; destination != 2; ++destination)
            for (int source = 0; source != 2; ++source)
                if (overlaps(output[destination], input[source], bytes)) return false;
        return true;
    }

    template<int Factor>

    void processAvx(const float* const* input, float* const* output,
                          const float* const* oversampled, int frames, float margin) noexcept;

#endif

    struct State
    {
        std::vector<float> history;
        std::size_t position = 0, mask = 0;
    };

    static constexpr std::array<std::array<float, 4>, 12> coefficients{{
        {0.001708984375f, -0.0291748046875f, -0.0189208984375f, -0.00830078125f},
        {0.010986328125f, 0.029296875f, 0.0330810546875f, 0.014892578125f},
        {-0.0196533203125f, -0.0517578125f, -0.0582275390625f, -0.026611328125f},
        {0.033203125f, 0.089111328125f, 0.1015625f, 0.047607421875f},
        {-0.0594482421875f, -0.16650390625f, -0.2003173828125f, -0.102294921875f},
        {0.1373291015625f, 0.465087890625f, 0.77978515625f, 0.97216796875f},
        {0.97216796875f, 0.77978515625f, 0.465087890625f, 0.1373291015625f},
        {-0.102294921875f, -0.2003173828125f, -0.16650390625f, -0.0594482421875f},
        {0.047607421875f, 0.1015625f, 0.089111328125f, 0.033203125f},
        {-0.026611328125f, -0.0582275390625f, -0.0517578125f, -0.0196533203125f},
        {0.014892578125f, 0.0330810546875f, 0.029296875f, 0.010986328125f},
        {-0.00830078125f, -0.0189208984375f, -0.0291748046875f, 0.001708984375f}
    }};

#if defined(ADIL_STEREO_AVX_OBJECT) && !defined(ADI_DSP_FORCE_SCALAR) && !defined(ADI_DISABLE_MULTIRATE_AVX) && !defined(ADIL_DISABLE_TP_STEREO)
    std::vector<float> contiguous;
#endif
    Multirate interpolator;
    std::vector<State> states;
    int factor = 8, delay = 0, maximumBlock = 0;
};
}
