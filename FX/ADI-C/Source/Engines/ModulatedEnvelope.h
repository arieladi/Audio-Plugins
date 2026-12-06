// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "EnvelopeExponent.h"
#include "EnvelopeRamp.h"
#include "RandomModulation.h"
#include "DetectorFilterPair.h"
#include <array>
#include <cstdint>

namespace adic {
class ModulatedEnvelope {
public:
    // Seed and initial phase allow exact recall of each independent lane.
    using Seed = RandomModulation::Seed;
    using Seeds = std::array<Seed, 2>;
    static Seeds makeSeeds(std::uint32_t instanceSeed, unsigned channel) noexcept;
    bool prepare(double sampleRate, Seeds initial, int rateMultiplier = 1) noexcept;
    bool configure(float thresholdDb, float ratio, float rangeDb, float normalizedAttack, float normalizedRelease,
                   float kneeDb = 0.f) noexcept;
    void setMix(float value) noexcept { mix.set(value, 2.f, fs, !started); }
    float nextMix() noexcept { return mix.next(); }
    bool isMixMoving() const noexcept { return mix.remaining() != 0; }
    void setAutoRelease(bool enabled) noexcept { autoRelease = enabled; }
    void reset() noexcept;
    void reseed(std::uint32_t instanceSeed, unsigned channel) noexcept;
    float rawGain(float sample) noexcept;
    static std::array<float, 2> rawStereoGains(ModulatedEnvelope& left, ModulatedEnvelope& right,
                                                float leftKey, float rightKey) noexcept;
    float reductionDb(float sample) noexcept;
    float process(float keySample) noexcept;
private:
    std::array<RandomModulation, 2> lfos{};
    DetectorFilterPair keyFilters;
    const EnvelopeExponent *table{};
    double level{};
    float lastReleaseCount{}, lastReleaseCoefficient{};
    float fs{}, threshold{}, slope{}, range{}, attack{}, release{}, attackShape{}, attackCurve{};
    bool started{}, autoRelease{};
    float adaptiveSeconds{};
    int movingTransfer{}, movingTimes{};
    EnvelopeRamp thresholdControl, ratioControl{1.f, 1.f}, rangeControl, kneeControl;
    EnvelopeRamp attackControl, releaseControl, shapeControl, curveControl, slewAttackControl, slewReleaseControl;
    EnvelopeRamp mix{1.f, 1.f};
    float knee{}, slewRise{}, slewFall{}, slewLevel{};
    void advanceTransfer() noexcept;
    void advanceTimes() noexcept;
    std::array<float, 2> filterKey(float keySample) noexcept;
    float advanceEnvelope(float envelopeTarget, float slewTarget) noexcept;
};
}
