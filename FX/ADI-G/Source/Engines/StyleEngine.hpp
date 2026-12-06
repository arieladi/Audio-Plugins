// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "adi/mix/gate/Settings.hpp"
#include <memory>

namespace adi::mix::gate
{

// Signed steady-state controller gain in dB, for a detector level
// after key mixing and spectral weighting. It excludes time response.
float targetGainDb(const Settings&, float detectorDb, bool previouslyOpen) noexcept;

// Stereo detector/gain stage for all styles other than Classic.
// The caller selects and filters the internal or external key. Both key planes
// may alias programme planes. An absent key is silence. This engine applies
// each output channel's key mix and level after its detector front end.
class StyleEngine final
{
  public:
    StyleEngine();
    ~StyleEngine();
    StyleEngine(const StyleEngine &) = delete;
    StyleEngine &operator=(const StyleEngine &) = delete;

    bool prepare(double sampleRate, int maximumFrames);
    void reset() noexcept;

    // In-place programme. Counts refer to this segment. Pass its offset in the
    // actual processing block to preserve detector cadence across automation.
    // Returns false without touching samples for invalid buffers or settings.
    // Optional linear gain taps must be two writable, disjoint planes of frames
    // samples, disjoint from programme and key.
    bool process(float *const *programme, const float *const *key, int frames, const Settings &settings,
                 int blockOffset = 0, float *const *gainsNow = nullptr) noexcept;

    // Writes the linear gain envelopes for a caller with delayed programme audio.
    bool processGains(float *const *gains, const float *const *key, int frames, const Settings &settings,
                      int blockOffset = 0) noexcept;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};
} // namespace adi::mix::gate
