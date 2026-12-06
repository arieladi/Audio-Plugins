#pragma once

#include <array>
#include <cstddef>

namespace adiq
{
// Display-side half-band conversion. Keep the 30 kHz display band and reject
// ultrasonic input before thinning. The audio processor does no extra work.
class SpectrumRate
{
public:
    using Frame = std::array<float, 4>;

    bool configure(double sampleRate) noexcept
    {
        if (inputRate == sampleRate)
            return false;
        inputRate = analysisRate = sampleRate;
        stageCount = 0;
        while (analysisRate >= 176400.0 && stageCount < stages.size())
        {
            analysisRate *= .5;
            ++stageCount;
        }
        stages = {};
        return true;
    }

    double rate() const noexcept { return analysisRate; }
    bool converting() const noexcept { return stageCount != 0; }

    bool process(Frame& frame) noexcept
    {
        for (std::size_t i = 0; i < stageCount; ++i)
            if (!stages[i].process(frame))
                return false;
        return true;
    }

private:
    struct Stage
    {
        // 47-tap symmetric half-band FIR, Kaiser beta 10.5, unity DC.
        // Even offsets from the centre are zero, apart from the centre.
        static constexpr std::array taps { -3.05681012657e-6f, 4.83644185222e-5f,
            -.000230700643382f, .000745598584086f, -.00192997770374f, .00430181104748f,
            -.00861236598055f, .0159785281837f, -.0283312613221f, .05014411386f,
            -.0974278802422f, .315317379157f };
        std::array<Frame, 64> history {};
        std::size_t head = 0;

        bool process(Frame& frame) noexcept
        {
            const auto current = head;
            history[current] = frame;
            head = (head + 1) & 63;
            if ((current & 1) == 0)
                return false;
            const auto& centre = history[(current - 23) & 63];
            for (std::size_t ch = 0; ch < frame.size(); ++ch)
                frame[ch] = .499998894903f * centre[ch];
            for (std::size_t tap = 0; tap < taps.size(); ++tap)
            {
                const auto& a = history[(current - 2 * tap) & 63];
                const auto& b = history[(current - 46 + 2 * tap) & 63];
                for (std::size_t ch = 0; ch < frame.size(); ++ch)
                    frame[ch] += taps[tap] * (a[ch] + b[ch]);
            }
            return true;
        }
    };
    std::array<Stage, 3> stages {};
    std::size_t stageCount = 0;
    double inputRate = 0, analysisRate = 48000;
};
}
