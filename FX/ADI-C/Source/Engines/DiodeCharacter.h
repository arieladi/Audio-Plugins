// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "CharacterCurve.h"
#include "CharacterDrive.h"
#include "CharacterNoise.h"
#include "RandomModulation.h"
#include "../adi/mix/filters/MatchedSection.hpp"

namespace adic {
class DiodeCharacter {
public:
    bool prepare(double rate, CharacterNoise::Seeds noiseSeeds,
                 std::array<RandomModulation::Seed, 2> modulationSeeds,
                 adi::mix::compressor::HoldStorage* shared = nullptr) noexcept {
        for (const auto& seed : modulationSeeds)
            if (seed.bits == 0 || seed.bits > 0xffffffu || !(seed.phase >= 1. && seed.phase < 2.)) return false;
        if (!noise.prepare(rate, noiseSeeds, shared)) return false;
        static const CharacterCurve roundCurve(CharacterCurve::Shape::Rounded);
        static const CharacterCurve kneeCurve(CharacterCurve::Shape::SoftKnee);
        rounded = &roundCurve;
        soft = &kneeCurve;
        negativeGain = soft->at(-9.85f);
        for (std::size_t i = 0; i < lanes.size(); ++i) {
            auto& lane = lanes[i];
            lane.modulation.initial = modulationSeeds[i];
            lane.modulation.depth = .2f;
            lane.modulation.speed = .4227252f / static_cast<float>(rate);
            if (!lane.input.setCoefficients(shelf(rate, 6.))
                || !lane.output.setCoefficients(shelf(rate, -6.))) return false;
        }
        reset();
        return true;
    }

    void reseed(CharacterNoise::Seeds noiseSeeds, std::array<RandomModulation::Seed, 2> seeds) noexcept {
        for (std::size_t i = 0; i < lanes.size(); ++i) lanes[i].modulation.initial = seeds[i];
        noise.setSeeds(noiseSeeds);
        reset();
    }
    void setDrive(float db) noexcept {
        drive = CharacterDrive::gainForDb(db);
        inverseDrive = 1.f / drive;
    }

    void reset() noexcept {
        noise.reset();
        for (auto& lane : lanes) {
            lane.modulation.reset();
            lane.input.reset();
            lane.output.reset();
        }
    }

    float process(unsigned channel, float input) noexcept {
        return process(channel, input, drive, inverseDrive);
    }
    float process(unsigned channel, float input, float linearGain, float inverseGain) noexcept {
        return processSample<false>(channel, input, linearGain, inverseGain);
    }
    float resume(unsigned channel, float input, float linearGain, float inverseGain) noexcept {
        return processSample<true>(channel, input, linearGain, inverseGain);
    }
private:
    template<bool waking>
    float processSample(unsigned channel, float input, float linearGain, float inverseGain) noexcept {
        auto& lane = lanes[channel];
        const float shapedNoise = noise.process(channel, input);
        const float driven = shapedNoise * linearGain;
        if constexpr (waking) lane.input.prime(driven);
        const float x = lane.input.processFinite(driven) * trim;
        const float drift = lane.modulation.next();
        const float post = shape(x, drift) * (1.f / trim);
        if constexpr (waking) lane.output.prime(post);
        return lane.output.processFinite(post) * inverseGain;
    }

public:
    void processStereo(float* left, float* right, int count) noexcept {
        processBlock<false>(left, right, count, nullptr, nullptr);
    }
    void processStereo(float* left, float* right, int count, const float* gains, const float* inverses) noexcept {
        processBlock<true>(left, right, count, gains, inverses);
    }

private:
    static constexpr float trim = .3548133892f; // -9 dB internal operating level.

    template<bool moving>
    void processBlock(float* left, float* right, int count, const float* gains, const float* inverses) noexcept {
        if (count <= 0) return;
        for (int i = 0; i < count; ++i) {
            const float gain = moving ? gains[i] : drive;
            left[i] = noise.process(0, left[i]) * gain;
            right[i] = noise.process(1, right[i]) * gain;
        }
        lanes[0].input.processFiniteStereoInPlace(lanes[1].input, left, right, static_cast<std::size_t>(count));
        for (int i = 0; i < count; ++i) {
            left[i] = shape(left[i] * trim, lanes[0].modulation.next()) * (1.f / trim);
            right[i] = shape(right[i] * trim, lanes[1].modulation.next()) * (1.f / trim);
        }
        lanes[0].output.processFiniteStereoInPlace(lanes[1].output, left, right, static_cast<std::size_t>(count));
        for (int i = 0; i < count; ++i) {
            const float compensation = moving ? inverses[i] : inverseDrive;
            left[i] *= compensation;
            right[i] *= compensation;
        }
    }

    float shape(float x, float drift) const noexcept {
        const float first = CharacterCurve::rounded(x, rounded->at(-8.f + drift));
        const float asymmetrical = (x + x) - first;
        float result;
        if (asymmetrical < 0.f) {
            result = CharacterCurve::softKnee(asymmetrical, negativeGain, .7f);
        } else {
            const float excess = std::clamp(asymmetrical, 80.f, 132.f) - 80.f;
            result = CharacterCurve::softKnee(asymmetrical, soft->at(-8.5f + drift), .6f) - .05f * excess;
        }
        return result;
    }

    static adi::mix::filters::Coefficients shelf(double rate, double db) noexcept {
        const float q = std::pow(32.f, std::log(2.0000002384f) * .135542512f + .5f) * .125f;
        const double damping = .70710677f / q;
        const double gain = static_cast<float>(std::pow(10., db / 20.));
        const double root = std::sqrt(std::sqrt(gain));
        const float omega = static_cast<float>(80. * std::numbers::pi / rate);
        const double t = std::tan(omega * .5f);
        const double b = t * t * (root * root);
        const double a = t * t / (root * root);
        const double bn = t * static_cast<float>(std::numbers::sqrt2 * root * damping);
        const double an = t * static_cast<float>(std::numbers::sqrt2 / root * damping);
        const double norm = 1. / ((1. + a) + an);
        return {((1. + b) + bn) * norm, (b - 1.) * (norm + norm), ((1. + b) - bn) * norm,
                (a - 1.) * (norm + norm), ((1. + a) - an) * norm};
    }
    struct Lane {
        RandomModulation modulation;
        adi::mix::filters::DfiSection input, output;
    };
    std::array<Lane, 2> lanes;
    CharacterNoise noise;
    const CharacterCurve* rounded{};
    const CharacterCurve* soft{};
    CharacterCurve::Gain negativeGain{};
    float drive = 3.98107171f, inverseDrive = 1.f / drive;
};
} // namespace adic
