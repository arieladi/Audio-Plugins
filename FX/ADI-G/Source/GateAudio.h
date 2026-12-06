#pragma once
#include "Parameters.h"
#include "Quality.h"
#include "Engines/StyleEngine.hpp"
#include "Engines/KeyPath.hpp"
#include "adi/mix/gate/Core.hpp"

namespace adig
{
using Controls = std::array<float, controlCount>;
class GateAudio
{
  public:
    void prepare(double rate, int maximumFrames);
    void reset() noexcept;
    int configure(const Controls& values) noexcept;
    void process(float* const* main, const float* const* key, int frames, bool stereo, bool midiTriggered,
                 bool bypassed, GainTrace trace = {}) noexcept;
    int capacity() const noexcept { return blockCapacity; }

  private:
    using StereoGain = std::array<float, 2>;
    struct Bank
    {
        Quality stage;
        adi::mix::gate::Core classic;
        adi::mix::gate::StyleEngine styles;
        adi::mix::gate::KeyPath keyPath;
        void reset() noexcept;
    };
    std::array<Bank, 3> banks;
    Controls current{};
    adi::mix::gate::Settings dynamics{};
    adi::mix::gate::KeyPathControls keyControls{};
    StereoGain inputGains{}, wetGains{}, dryGains{}, outputGains{};
    std::array<std::vector<float>, 2> scratchKey, scratchMonitor;
    std::array<std::vector<float>, 2> bypassDelay;
    std::size_t delayHead = 0, delayMask = 0;
    int blockCapacity = 0, bankIndex = 0, delay = 0;
    bool configured = false;
    float lookaheadMs = 0;
};
} // namespace adig
