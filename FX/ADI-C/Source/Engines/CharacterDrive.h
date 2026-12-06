// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "EnvelopeRamp.h"
#include <cmath>

namespace adic {
// Ramp the physical drive amplitude. The input stage and its output trim
// share the same sample clock, including a change during an existing ramp.
class CharacterDrive {
public:
    static float gainForDb(float db) noexcept {
        return static_cast<float>(std::exp(static_cast<double>(db + 12.f) * .1151292546497023));
    }
    void prepare(double physicalRate, float initialDb = 0.f) noexcept {
        rate = static_cast<float>(physicalRate);
        set(initialDb, true);
    }
    void set(float db, bool immediate = false) noexcept {
        const float goal = gainForDb(db);
        if (!immediate && goal == ramp.target) return;
        ramp.setFixed150ms(goal, rate, immediate);
        ramp.anchor();
    }
    void anchor() noexcept { ramp.anchor(); }
    void advance(int count) noexcept { ramp.elapsed += std::min(count, ramp.remaining()); }
    int remaining() const noexcept { return ramp.remaining(); }
    float fixedGain() const noexcept { return ramp.target; }
    float next() noexcept { return ramp.next(); }
    void fill(float* gain, float* inverse, int count) noexcept {
        for (int i = 0; i < count; ++i) {
            gain[i] = next();
            inverse[i] = 1.f / gain[i];
        }
    }
private:
    float rate{};
    AnchoredControlRamp ramp;
};
} // namespace adic
