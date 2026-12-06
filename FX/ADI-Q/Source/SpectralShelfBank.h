#pragma once

#include "SpectralShelfCascade.h"

namespace adi_q::spectral_internal
{
class SpectralShelfBank
{
    using Route = SpectralDynamics::Routing;
    using Band = SpectralDynamics::Band;
    using Resolution = SpectralDynamics::Resolution;
    using Setting = SpectralShelfFIR::BandSettings;
    enum class Layout { none, shared, cascade };
    static constexpr int capacity = 4;

public:
    void prepare(double rate)
    {
        sampleRate = rate;
        const bool narrow = rate <= 192000.0;
        double workingRate = rate;
        while (workingRate > 48000.0) workingRate *= 0.5;
        if (narrow) workingRate *= 0.25;
        upperHz = 0.35 * workingRate;
        for (auto& previous : levels) previous.reset();
        // Changing resolution resets the active delay lines. Only one resolution
        // owns their contents, so each stage needs one longest physical ring.
        const auto length = static_cast<std::size_t>(SpectralShelfRate::delayFor(rate, Resolution::High));
        const auto setHistorySize = [length]<typename Frame>(std::vector<Frame>& frames)
        {
            if (frames.capacity() > length) std::vector<Frame>().swap(frames);
            frames.resize(length);
        };
        for (auto& stage : dryHistory) setHistorySize(stage);
        setHistorySize(keyHistory);
        for (std::size_t i = 0; i < levels.size(); ++i)
            levels[i] = std::make_unique<SpectralShelfCascade>(rate, static_cast<Resolution>(i), capacity, narrow,
                                                               dryHistory[0], dryHistory[1], keyHistory);
        layout = Layout::none;
    }

    bool configure(const std::array<Band, SpectralDynamics::bandCount>& bands, Resolution resolution) noexcept
    {
        const auto previous = layout;
        const auto oldLevel = level;
        level = static_cast<std::size_t>(resolution);
        layout = Layout::none;
        if (!levels[level]) return previous != layout;
        std::array<Setting, capacity> physical, spatial;
        std::size_t leftRight = 0, midSide = 0;
        const auto audible = [](const Band& band)
        {
            return band.enabled && !band.bypassed && (band.staticGainDb != 0.0f || band.rangeDb != 0.0f);
        };
        const bool hasAudibleBand = std::any_of(bands.begin(), bands.end(), audible);
        for (std::size_t i = 0; i < bands.size(); ++i)
        {
            const auto& band = bands[i];
            if (!band.enabled || (hasAudibleBand && !audible(band))) continue;
            if (!eligible(band))
            {
                if (band.bypassed || (band.staticGainDb == 0.0f && band.rangeDb == 0.0f)) continue;
                return previous != layout;
            }
            const bool ms = band.routing == Route::Mid || band.routing == Route::Side;
            auto& count = ms ? midSide : leftRight;
            auto& group = ms ? spatial : physical;
            if (count >= group.size()) return previous != layout;
            if (count > 0 && (group[0].band.routing != band.routing
                              || group[0].band.externalSidechain != band.externalSidechain))
                return previous != layout;
            auto settings = band;
            if (settings.bypassed) settings.rangeDb = settings.staticGainDb = 0.0f;
            group[count++] = {settings, timePosition(band.attackMs, 20.0f), timePosition(band.releaseMs, 100.0f),
                              static_cast<int>(i)};
        }
        auto& bank = *levels[level];
        auto lr = std::span(physical.data(), leftRight);
        auto ms = std::span(spatial.data(), midSide);
        if (!lr.empty() && !ms.empty())
        {
            // A stereo band can share either basis. Mixing it with another
            // basis requires two simultaneous output responses for one stage.
            if (lr.front().band.routing == Route::Stereo) return previous != layout;
            if (bank.physicalChannels().setBands(lr) && bank.midSideChannels().setBands(ms)) layout = Layout::cascade;
        }
        else if ((!lr.empty() || !ms.empty()) && bank.physicalChannels().setBands(lr.empty() ? ms : lr))
            layout = Layout::shared;
        return previous != layout || oldLevel != level;
    }

    int delay() const noexcept
    {
        if (layout == Layout::none) return 0;
        return layout == Layout::cascade ? levels[level]->delay() : levels[level]->physicalChannels().delay();
    }

    int maximumDelay() const noexcept { return levels.back() ? levels.back()->delay() : 0; }

    void reset() noexcept
    {
        if (layout == Layout::cascade) levels[level]->reset();
        else if (layout == Layout::shared) levels[level]->physicalChannels().reset();
        lastDisplay = {};
    }

    template<class T>
    void process(double* const audio[2], const T* const key[2], int channels, int count, bool bypass) noexcept
    {
        if (layout == Layout::cascade) processStage(*levels[level], audio, key, channels, count, bypass);
        else processStage(levels[level]->physicalChannels(), audio, key, channels, count, bypass);
    }

    bool readDisplay(std::array<float, SpectralDynamics::displayBinCount>& curve,
                     std::array<float, SpectralDynamics::bandCount>& peaks) noexcept
    {
        if (layout == Layout::none) return false;
        const auto& stages = *levels[level];
        const auto& first = stages.physicalChannels().filter();
        const auto& next = stages.midSideChannels().filter();
        const std::array<std::uint64_t, 2> revision {first.displayRevision(),
                                                     layout == Layout::cascade ? next.displayRevision() : 0};
        if (revision == lastDisplay) return false;
        lastDisplay = revision;
        curve.fill(0.0f);
        peaks.fill(0.0f);
        first.addDisplay(curve, peaks);
        if (layout == Layout::cascade) next.addDisplay(curve, peaks);
        return true;
    }

private:
    bool eligible(const Band& band) const noexcept
    {
        if (band.shape != SpectralDynamics::Shape::LowShelf || band.automaticThreshold || band.staticGainDb != 0.0f)
            return false;
        const auto q = zldsp::filter::FilterDesign::shelfPrototypeQuality(zldsp::filter::kLowShelf, 2,
                                                                          band.order == 1 ? 1.f : band.q);
        const double width = 1.0 / (band.order * q);
        const auto upperRatio = std::hypot(1.0, width) + width;
        const SpectralRegionLayout partition(band, sampleRate * 0.5, upperRatio);
        // One additional interval admits the upper detector skirt.
        return band.frequencyHz * upperRatio * std::exp2(partition.step) <= upperHz;
    }

    static float timePosition(float milliseconds, float offset) noexcept
    {
        // The attack and release controls have the same normalized range
        // after scaling their respective millisecond offsets.
        const float position = milliseconds / offset + 1.0f;
        return position < 6.0f ? std::log(position) / (2.0f * std::log(6.0f))
                               : 0.5f + std::log(position / 6.0f) / (2.0f * std::log(8.5f));
    }

    template<class Processor, class T>
    static void processStage(Processor& processor, double* const audio[2], const T* const key[2],
                             int channels, int count, bool bypass) noexcept
    {
        const int right = channels - 1;
        for (int n = 0; n < count; ++n)
        {
            const std::array<double, 2> in {audio[0][n], audio[right][n]};
            const std::array<float, 2> side {
                key && key[0] ? static_cast<float>(key[0][n]) : 0.0f,
                key && key[right] ? static_cast<float>(key[right][n]) : 0.0f};
            const auto out = processor.process(in, side, bypass);
            audio[0][n] = out[0];
            if (right != 0) audio[1][n] = out[1];
        }
    }

    std::array<std::vector<SpectralShelfRate::DryFrame>, 2> dryHistory;
    std::vector<SpectralShelfCascade::KeyFrame> keyHistory;
    std::array<std::unique_ptr<SpectralShelfCascade>, 3> levels;
    std::array<std::uint64_t, 2> lastDisplay {};
    double sampleRate = 48000.0, upperHz = 0.0;
    std::size_t level = 1;
    Layout layout = Layout::none;
};
}
