// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "CharacterCurve.h"
#include "CharacterDrive.h"
#include "CharacterNoise.h"
#include "RandomModulation.h"
#include "../adi/mix/filters/MatchedSection.hpp"
#include <bit>
#include <limits>

namespace adic {
class BrightCharacter {
    enum class Contour { Broad, Steep };
    struct Stage {
        Stage(Contour type, float asymmetry, float exponent) noexcept
            : contour(type), negative(asymmetry), power(exponent),
              inversePower(1.f / exponent), inverseNegative(1.f / asymmetry),
              calibration(type == Contour::Steep ? -20.f : 0.f,
                  [this](float x) { return evaluate(x, true); }) {
            for (unsigned sign = 0; sign < 2; ++sign) {
                auto& curve = shapes[sign];
                const float polarity = sign ? -1.f : 1.f;
                for (std::uint32_t i = 0; i <= cells; ++i) {
                    const float x = std::bit_cast<float>(firstBits + (i << fractionBits));
                    curve[i] = evaluate(polarity * x, false);
                }
                // Interpolation must never cross a transfer-function boundary.
                const auto guard = [&](float z) {
                    const float x = std::pow(z, inversePower) / (sign ? negative : 1.f);
                    const auto index = (std::bit_cast<std::uint32_t>(x) - firstBits) >> fractionBits;
                    if (index < cells) curve[index] = std::numeric_limits<float>::quiet_NaN();
                };
                if (contour == Contour::Broad) guard(sign ? 12.5f : 7.902206f);
                else if (sign) { guard(.0890500024f); guard(1.754818f); }
                else guard(.32001799f);
            }
        }

        float sample(float x, float db) const noexcept {
            const auto gain = calibration.at(db);
            return lookup(x * gain.drive) * gain.compensation;
        }
    private:
        Contour contour;
        float negative, power, inversePower, inverseNegative;
        CharacterCurve calibration;
        // A binary exponent gives each octave the same relative resolution.
        // Tables are prepared once and shared by every instance.
        static constexpr std::uint32_t fractionBits = 13;
        static constexpr std::uint32_t firstBits = 104u << 23; // 2^-23
        static constexpr std::uint32_t lastBits = 133u << 23;  // 2^6
        static constexpr std::uint32_t cells = (lastBits - firstBits) >> fractionBits;
        std::array<std::array<float, cells + 1>, 2> shapes;

        float lookup(float x) const noexcept {
            const auto bits = std::bit_cast<std::uint32_t>(x);
            const auto magnitude = bits & 0x7fffffffu;
            const auto& curve = shapes[bits >> 31];
            if (magnitude < firstBits) return std::abs(x) * (8388608.f * curve.front());
            if (magnitude >= lastBits) return curve.back();
            const auto index = (magnitude - firstBits) >> fractionBits;
            constexpr auto interval = 1u << fractionBits;
            const float fraction = static_cast<float>(magnitude & (interval - 1)) * (1.f / interval);
            const float a = curve[index], b = curve[index + 1];
            const float result = a + fraction * (b - a);
            return std::isnan(result) ? evaluate(x, false) : result;
        }

        static float positivePower(float magnitude, float exponent, bool table) noexcept {
            if (magnitude == 0.f) return 0.f;
            if (table) return static_cast<float>(std::pow(static_cast<double>(magnitude), exponent));
            return envelope_math::amplitudeFromLog(exponent * envelope_math::logAmplitude(
                std::max(magnitude, std::numeric_limits<float>::min())));
        }
        float evaluate(float x, bool table) const noexcept {
            const float scaled = x < 0.f ? (table ? x * negative : x + x * (negative - 1.f)) : x;
            const float y = positivePower(std::abs(scaled), power, table);
            const float z = std::copysign(y, x);
            float result;
            if (contour == Contour::Broad) {
                const float v = std::clamp(z, -12.5f, 7.902206f);
                const float w = ((v + 25.f) * v) * .03846154f;
                const float k = .1f * w;
                result = (1.5f - (k * k) * .5f) * w;
            } else if (z < -1.754818f) {
                result = 1.17545104f;
            } else if (z < -.0890500024f) {
                const float d = y - .032847f;
                const float b = 1.f - d;
                float q = (b * b) * b;
                q *= q;
                q *= q;
                result = ((d / 3.f + 1.f) - q) * .75f + .01f;
            } else if (z < .32001799f) {
                result = z * 3.9375f - (y * y) * 6.153f;
            } else {
                result = .62993276f;
            }
            const float out = std::copysign(positivePower(std::abs(result), inversePower, table), x);
            return x < 0.f ? (table ? out / negative : out + out * (inverseNegative - 1.f)) : out;
        }
    };

public:
    using Seeds = std::array<std::array<RandomModulation::Seed, 3>, 2>;
    bool prepare(double rate, CharacterNoise::Seeds noiseSeeds, const Seeds& seeds,
                 adi::mix::compressor::HoldStorage* shared = nullptr) noexcept {
        for (const auto& channel : seeds)
            for (const auto& seed : channel)
                if (seed.bits == 0 || seed.bits > 0xffffffu || !(seed.phase >= 1. && seed.phase < 2.)) return false;
        if (!noise.prepare(rate, noiseSeeds, shared)) return false;
        static const std::array<Stage, 3> stages{{
            {Contour::Broad, .674423873f, .823148131f},
            {Contour::Broad, .679403305f, .881769478f},
            {Contour::Steep, .427016437f, .777654290f}}};
        curves = &stages;
        constexpr std::array speeds{.07224509f, 7.f, 3.1f};
        for (std::size_t i = 0; i < lanes.size(); ++i) {
            auto& lane = lanes[i];
            for (std::size_t j = 0; j < speeds.size(); ++j) {
                lane.drift[j].initial = seeds[i][j];
                lane.drift[j].lower = -.05f;
                lane.drift[j].depth = .1f;
                lane.drift[j].speed = speeds[j] / static_cast<float>(rate);
            }
            if (!bell(rate, 1.728126526f, lane.pre) || !bell(rate, -1.728126526f, lane.post)) return false;
        }
        reset();
        return true;
    }
    void reset() noexcept {
        noise.reset();
        for (auto& lane : lanes) {
            for (auto& drift : lane.drift) drift.reset();
            lane.pre.reset();
            lane.post.reset();
        }
    }
    void reseed(CharacterNoise::Seeds noiseSeeds, const Seeds& seeds) noexcept {
        for (std::size_t i = 0; i < lanes.size(); ++i)
            for (std::size_t j = 0; j < lanes[i].drift.size(); ++j) lanes[i].drift[j].initial = seeds[i][j];
        noise.setSeeds(noiseSeeds);
        reset();
    }
    void setDrive(float db) noexcept {
        drive = CharacterDrive::gainForDb(db);
        inverseDrive = 1.f / drive;
    }
    float process(unsigned channel, float sample) noexcept {
        return process(channel, sample, drive, inverseDrive);
    }
    float process(unsigned channel, float sample, float linearGain, float inverseGain) noexcept {
        return processSample<false>(channel, sample, linearGain, inverseGain);
    }
    float resume(unsigned channel, float sample, float linearGain, float inverseGain) noexcept {
        return processSample<true>(channel, sample, linearGain, inverseGain);
    }
private:
    template<bool waking>
    float processSample(unsigned channel, float sample, float linearGain, float inverseGain) noexcept {
        auto& lane = lanes[channel];
        constexpr float trim = .25118864f;
        const float driven = noise.process(channel, sample) * linearGain;
        if constexpr (waking) lane.pre.prime(driven);
        const float x = lane.pre.processFinite(driven) * trim;
        const float first = (*curves)[0].sample(x, 10.445f + lane.drift[0].nextCubic() * .00091457367f);
        const float parallel = (*curves)[1].sample(x, 4.460998535f + lane.drift[1].nextCubic() * .142661095f);
        const float serial = (*curves)[2].sample(first, -16.29499817f + lane.drift[2].nextCubic() * .0278930664f);
        const float sum = x + ((serial - x) - (parallel - x) * .57384586f);
        const float post = std::clamp(sum, -21.f, 21.f) * (1.f / trim);
        if constexpr (waking) lane.post.prime(post);
        return lane.post.processFinite(post) * inverseGain;
    }
    static bool bell(double fs, float gainDb, adi::mix::filters::DfiSection& section) noexcept {
        constexpr float inverseQ = 1.f / (.11000000685f * .70710677f);
        const double root = std::sqrt(static_cast<float>(std::pow(10., gainDb / 20.)));
        const double w = static_cast<float>(2. * std::exp2(9.286360740661621f) * std::numbers::pi / fs);
        adi::mix::filters::MatchRequest request;
        request.numerator = {1., inverseQ * root, 1.};
        request.denominator = {1., inverseQ / root, 1.};
        request.angularFrequency = w;
        request.points = {w, (1. - .8) * w, (1. - .8 * .05) * w};
        request.highReference = .9 * std::numbers::pi;
        adi::mix::filters::Coefficients coefficients;
        return adi::mix::filters::design(request, coefficients) == adi::mix::filters::Status::Ok
               && section.setCoefficients(coefficients);
    }
    struct Lane {
        std::array<RandomModulation, 3> drift;
        adi::mix::filters::DfiSection pre, post;
    };
    CharacterNoise noise;
    std::array<Lane, 2> lanes;
    const std::array<Stage, 3>* curves{};
    float drive = 3.98107171f, inverseDrive = 1.f / drive;
};
} // namespace adic
