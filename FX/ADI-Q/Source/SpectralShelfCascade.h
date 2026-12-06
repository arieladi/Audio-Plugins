#pragma once

#include "SpectralShelfRate.h"

namespace adi_q::spectral_internal
{
// Physical-channel and mid/side filter matrices do not commute. In this
// arrangement each detector still follows the original programme or key.
class SpectralShelfCascade
{
public:
    using DryFrame = SpectralShelfRate::DryFrame;
    using KeyFrame = std::array<float, 2>;

    SpectralShelfCascade(double sampleRate, SpectralDynamics::Resolution resolution, int capacityPerStage,
                         bool narrow = false, std::span<DryFrame> physicalDry = {}, std::span<DryFrame> spatialDry = {},
                         std::span<KeyFrame> sharedKey = {})
        : channels(sampleRate, resolution, capacityPerStage, narrow, physicalDry),
          midSide(sampleRate, resolution, capacityPerStage, narrow, spatialDry),
          ownedKey(sharedKey.empty() ? static_cast<std::size_t>(channels.delay()) : 0),
          keyHistory(sharedKey.empty() ? std::span<KeyFrame>(ownedKey) : sharedKey.first(static_cast<std::size_t>(channels.delay())))
    {}

    SpectralShelfRate& physicalChannels() noexcept { return channels; }
    SpectralShelfRate& midSideChannels() noexcept { return midSide; }
    const SpectralShelfRate& physicalChannels() const noexcept { return channels; }
    const SpectralShelfRate& midSideChannels() const noexcept { return midSide; }
    int delay() const noexcept { return channels.delay() + midSide.delay(); }

    void reset() noexcept
    {
        channels.reset();
        midSide.reset();
        std::fill(keyHistory.begin(), keyHistory.end(), KeyFrame {});
        position = 0;
    }

    std::array<double, 2> process(const std::array<double, 2>& input, const std::array<float, 2>& key,
                                  bool bypass = false) noexcept
    {
        const auto delayed = channels.delayedInput();
        const auto first = channels.process(input, key, bypass);
        auto& delayedKey = keyHistory[position];
        const auto result = midSide.processWithDetectorSource(first, {static_cast<float>(delayed[0]), static_cast<float>(delayed[1])},
                                                              delayedKey, bypass);
        delayedKey = key;
        if (++position == keyHistory.size()) position = 0;
        return result;
    }

private:
    SpectralShelfRate channels, midSide;
    std::vector<KeyFrame> ownedKey;
    std::span<KeyFrame> keyHistory;
    std::size_t position = 0;
};
}
