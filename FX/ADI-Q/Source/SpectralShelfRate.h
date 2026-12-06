#pragma once

#include "SpectralShelfFIR.h"

namespace adi_q::spectral_internal
{
// The dry path always remains at the physical clock. A narrowband correction
// may use this cascade when its spectrum fits below the internal Nyquist.
class SpectralShelfRate
{
public:
    using DryFrame = std::array<double, 2>;

    static int delayFor(double deviceRate, SpectralDynamics::Resolution resolution) noexcept
    {
        return ((2048 << static_cast<int>(resolution)) + 1024) * rateFactor(deviceRate);
    }

    SpectralShelfRate(double deviceRate, SpectralDynamics::Resolution resolution, int bandCapacity = 1,
                      bool narrow = false, std::span<DryFrame> sharedDry = {})
        : division(narrow && rateFactor(deviceRate) <= 4 ? 4 : 1), factor(rateFactor(deviceRate) * division),
          processor(deviceRate, deviceRate / factor, resolution, bandCapacity, division == 4),
          physicalDelay(delayFor(deviceRate, resolution)),
          filters(static_cast<std::size_t>(std::countr_zero(static_cast<unsigned>(factor)))),
          ownedDry(sharedDry.empty() ? static_cast<std::size_t>(physicalDelay) : 0),
          dry(sharedDry.empty() ? std::span<DryFrame>(ownedDry) : sharedDry.first(static_cast<std::size_t>(physicalDelay))),
          wetPad(physicalDelay / factor - processor.delay() - 32 * (factor - 1) / factor)
    {
        reset();
    }

    void reset() noexcept
    {
        processor.reset();
        for (auto& filter : filters) filter.reset();
        for (auto& v : dry) v = {};
        for (auto& v : wetPad) v = {};
        expansion = {};
        phase = dryWrite = wetWrite = 0;
        // Align the first detector window with the physical input after the
        // linear-phase decimators' delay. No real programme is discarded.
        const int period = 1024 / division;
        const int lead = (period - 16 * (factor - 1) / factor) % period;
        for (int frame = 0; frame < lead; ++frame) processor.process({}, {});
    }

    void setBand(const SpectralDynamics::Band& band, float attack, float release) noexcept
    {
        routing = band.routing;
        externalKey = band.externalSidechain;
        processor.setBand(band, attack, release);
    }

    bool setBands(std::span<const SpectralShelfFIR::BandSettings> settings) noexcept
    {
        if (settings.empty()) return processor.setBands(settings);
        const auto& first = settings.front().band;
        for (const auto& item : settings)
            if (item.band.routing != first.routing || item.band.externalSidechain != first.externalSidechain)
                return false;
        if (!processor.setBands(settings)) return false;
        routing = first.routing;
        externalKey = first.externalSidechain;
        return true;
    }

    int delay() const noexcept { return physicalDelay; }
    DryFrame delayedInput() const noexcept { return dry[dryWrite]; }
    const SpectralShelfFIR& filter() const noexcept { return processor; }

    std::array<double, 2> process(const std::array<double, 2>& audio, const std::array<float, 2>& key,
                                  bool bypass = false) noexcept
    {
        const std::array<double, 2> input { clean(audio[0]), clean(audio[1]) };
        const auto detector = externalKey ? std::array<float, 2> {clean(key[0]), clean(key[1])}
                                          : detectorInput(static_cast<float>(input[0]), static_cast<float>(input[1]));
        return processClean(input, detector, bypass);
    }

    std::array<double, 2> processWithDetectorSource(const std::array<double, 2>& audio,
                                                    const std::array<float, 2>& original,
                                                    const std::array<float, 2>& key, bool bypass) noexcept
    {
        const auto detector = externalKey ? std::array<float, 2> {clean(key[0]), clean(key[1])}
                                          : detectorInput(clean(original[0]), clean(original[1]));
        return processClean({clean(audio[0]), clean(audio[1])}, detector, bypass);
    }

private:
    std::array<double, 2> processClean(const std::array<double, 2>& input,
                                       const std::array<float, 2>& detector, bool bypass) noexcept
    {
        std::array<float, 4> analysis { static_cast<float>(input[0]), static_cast<float>(input[1]), detector[0], detector[1] };
        bool emit = true;
        for (auto& filter : filters)
            if (!(emit = filter.decimate(analysis))) break;
        if (emit)
        {
            const auto change = processor.process({ analysis[0], analysis[1] }, { analysis[2], analysis[3] });
            auto& pad = wetPad[wetWrite];
            expansion[0] = pad;
            pad = change;
            if (++wetWrite == static_cast<int>(wetPad.size())) wetWrite = 0;
            int length = 1;
            auto* source = expansion.data();
            auto* destination = scratch.data();
            for (auto f = filters.rbegin(); f != filters.rend(); ++f)
            {
                for (int i = 0; i < length; ++i)
                    f->interpolate(source[i], destination[2 * i], destination[2 * i + 1]);
                length *= 2;
                std::swap(source, destination);
            }
        }
        auto result = dry[dryWrite];
        if (!bypass) addCorrection(result, (outputInScratch ? scratch : expansion)[phase]);
        dry[dryWrite] = input;
        if (++phase == factor) phase = 0;
        if (++dryWrite == physicalDelay) dryWrite = 0;
        return result;
    }

    template<class T> static T clean(T value) noexcept
    {
        return std::isfinite(value) ? std::clamp(value, static_cast<T>(-1.0e10), static_cast<T>(1.0e10)) : T {};
    }

    std::array<float, 2> detectorInput(float left, float right) const noexcept
    {
        using Route = SpectralDynamics::Routing;
        switch (routing)
        {
            case Route::Stereo: return { left, right };
            case Route::Left: return { left, left };
            case Route::Right: return { right, right };
            case Route::Mid: return { 0.5f * (left + right), 0.5f * (left + right) };
            case Route::Side: return { 0.5f * (left - right), 0.5f * (left - right) };
        }
        return {};
    }

    void addCorrection(std::array<double, 2>& output, const std::array<float, 2>& delta) const noexcept
    {
        using Route = SpectralDynamics::Routing;
        switch (routing)
        {
            case Route::Stereo: output[0] += delta[0]; output[1] += delta[1]; break;
            case Route::Left: output[0] += delta[0]; break;
            case Route::Right: output[1] += delta[1]; break;
            case Route::Mid:
            {
                const double mid = 0.5 * (delta[0] + delta[1]);
                output[0] += mid; output[1] += mid;
                break;
            }
            case Route::Side:
            {
                const double side = 0.5 * (delta[0] - delta[1]);
                output[0] += side; output[1] -= side;
                break;
            }
        }
    }

    static int rateFactor(double deviceRate) noexcept
    {
        int divisor = 1;
        while (deviceRate / divisor > 48000.0 && divisor < 16) divisor *= 2;
        return divisor;
    }

    struct HalfBand
    {
        void reset() noexcept { down = {}; up = {}; readDown = readUp = 0; next = true; }

        bool decimate(std::array<float, 4>& frame) noexcept
        {
            readDown = (readDown - 1) & 31;
            auto* history = down.data() + readDown;
            history[0] = history[32] = frame;
            if (next)
            {
                for (int c = 0; c < 4; ++c) frame[c] = 0.5f * history[16][c];
                for (int i = 0; i < 8; ++i)
                    for (int c = 0; c < 4; ++c)
                        frame[c] += taps[i] * (history[2 * i + 1][c] + history[31 - 2 * i][c]);
            }
            next = !next;
            return !next;
        }

        void interpolate(const std::array<float, 2>& frame, std::array<float, 2>& even,
                         std::array<float, 2>& odd) noexcept
        {
            readUp = (readUp - 1) & 15;
            auto* history = up.data() + readUp;
            history[0] = history[16] = frame;
            even = history[8];
            std::array<float, 2> result {};
            for (int i = 0; i < 8; ++i)
                for (int c = 0; c < 2; ++c)
                    result[c] += taps[i] * (history[i][c] + history[15 - i][c]);
            odd = {2.0f * result[0], 2.0f * result[1]};
        }

        std::array<std::array<float, 4>, 64> down {};
        std::array<std::array<float, 2>, 32> up {};
        // Non-zero odd coefficients of a 33-tap, unity-DC Kaiser halfband
        // (beta 9). The other half is symmetric and the central tap is 0.5.
        static constexpr std::array<float, 8> taps {
            -0x1.ba4a28p-14f, 0x1.8edb06p-11f, -0x1.7cf042p-9f, 0x1.0d0b4ep-7f,
            -0x1.3dc092p-6f, 0x1.55376ap-5f, -0x1.75e9d2p-4f, 0x1.40954ep-2f
        };
        int readDown = 0, readUp = 0;
        bool next = true;
    };

    const int division, factor;
    SpectralShelfFIR processor;
    const int physicalDelay;
    std::vector<HalfBand> filters;
    std::vector<DryFrame> ownedDry;
    std::span<DryFrame> dry;
    std::vector<std::array<float, 2>> wetPad;
    std::array<std::array<float, 2>, 16> expansion {}, scratch {};
    const bool outputInScratch = (filters.size() & 1u) != 0u;
    int phase = 0, dryWrite = 0, wetWrite = 0;
    SpectralDynamics::Routing routing = SpectralDynamics::Routing::Stereo;
    bool externalKey = false;
};
}
