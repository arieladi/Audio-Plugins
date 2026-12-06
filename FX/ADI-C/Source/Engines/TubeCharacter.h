// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "CharacterCurve.h"
#include "CharacterDrive.h"
#include "CharacterNoise.h"
#include "RandomModulation.h"
#include "TubeFilters.h"
#include "TubeTransfer.h"
#include <limits>

namespace adic {
class TubeCharacter {
public:
    using ModulationSeeds = std::array<std::array<RandomModulation::Seed, 2>, 2>;

    bool prepare(double rate, CharacterNoise::Seeds noiseSeeds, const ModulationSeeds& seeds,
                 adi::mix::compressor::HoldStorage* shared = nullptr) noexcept {
        for (const auto& channel : seeds)
            for (const auto& seed : channel)
                if (seed.bits == 0 || seed.bits > 0xffffffu || !(seed.phase >= 1. && seed.phase < 2.)) return false;
        if (!noise.prepare(rate, noiseSeeds, shared)) return false;
        tube_filters::Coefficients end;
        if (!tube_filters::outputShelf(rate, end)) return false;
        static const CharacterCurve transfer(0.f, [](float x) noexcept {
            if (x < 0.f) return static_cast<float>(std::tanh(static_cast<double>(x * .5f))) * 2.f;
            return static_cast<float>(std::tanh(static_cast<double>(x)));
        });
        calibration = &transfer;
        sampleRate = rate;
        const float fs = static_cast<float>(rate);
        envelopeFall = envelope_math::plainCoefficient(.3f, fs);
        controlRise = envelope_math::plainCoefficient(.8f, fs);
        controlFall = envelope_math::plainCoefficient(.1f, fs);
        shelfGain = std::sqrt(static_cast<double>(static_cast<float>(std::exp(30. * .1151292546497023))));
        const double undoShelfGain = std::sqrt(static_cast<double>(static_cast<float>(std::exp(-30. * .1151292546497023))));
        const double t = tube_filters::warp(rate, shelfCenter);
        for (std::size_t c = 0; c < lanes.size(); ++c) {
            auto& lane = lanes[c];
            lane.thresholdDrift.initial = seeds[c][0];
            lane.thresholdDrift.lower = -.1f;
            lane.thresholdDrift.depth = .2f;
            lane.thresholdDrift.speed = .2367800f / fs;
            lane.filterDrift.initial = seeds[c][1];
            lane.filterDrift.lower = -.025f;
            lane.filterDrift.depth = .05f;
            lane.filterDrift.speed = .1739620f / fs;
            tube_filters::configureBandpass(lane.bandpass, t);
            lane.recovery.coefficients = tube_filters::shelf(t, undoShelfGain);
            lane.output.coefficients = end;
        }
        reset();
        return true;
    }

    void reset() noexcept {
        noise.reset();
        for (auto& lane : lanes) {
            lane.thresholdDrift.reset();
            lane.filterDrift.reset();
            lane.input.reset();
            for (auto& section : lane.bandpass) section.reset();
            for (auto& section : lane.highpass) section.reset();
            lane.recovery.reset();
            lane.output.reset();
            lane.envelope = lane.control = 0.;
            lane.lastShelf = lane.lastHighpass = -1.f;
            lane.clock = 0;
        }
    }

    void setDrive(float db) noexcept {
        drive = CharacterDrive::gainForDb(db);
        inverseDrive = 1.f / drive;
    }

    void reseed(CharacterNoise::Seeds noiseSeeds, const ModulationSeeds& seeds) noexcept {
        for (std::size_t i = 0; i < lanes.size(); ++i) {
            lanes[i].thresholdDrift.initial = seeds[i][0];
            lanes[i].filterDrift.initial = seeds[i][1];
        }
        noise.setSeeds(noiseSeeds);
        reset();
    }

    float process(unsigned channel, float input) noexcept {
        return processSample<false>(channel, input, drive, inverseDrive);
    }
    float resume(unsigned channel, float input, float gain, float inverse) noexcept {
        return processSample<true>(channel, input, gain, inverse);
    }
private:
    template<bool waking>
    float processSample(unsigned channel, float input, float gain, float inverse) noexcept {
        auto& lane = lanes[channel];
        const float drift = lane.thresholdDrift.next();
        const float filterOffset = lane.filterDrift.next() * .2f;
        if ((lane.clock++ & 31u) == 0u) updateFilter(lane, filterOffset);
        const float driven = -(noise.process(channel, input) * gain * trim);
        if constexpr (waking) lane.input.prime(driven);
        const float hot = lane.input.sample(driven);
        float detector = std::clamp(hot, -.9f, .9f);
        for (auto& section : lane.bandpass) {
            if constexpr (waking) section.prime(detector);
            detector = section.sample(detector);
        }
        const auto control = controls(lane, detector, drift);
        const float saturated = tube_transfer::sample(hot, control.gain, tube_transfer::knee(detector, control.blend));
        if constexpr (waking) lane.recovery.prime(-saturated);
        float result = lane.recovery.sample(-saturated) * (1.f / trim);
        for (auto& section : lane.highpass) {
            if constexpr (waking) section.prime(result);
            result = section.sample(result);
        }
        if constexpr (waking) lane.output.prime(result);
        return lane.output.sample(result) * inverse;
    }

public:
    void processStereo(float* left, float* right, int frames) noexcept {
        processLane<false>(0, left, frames, nullptr, nullptr);
        processLane<false>(1, right, frames, nullptr, nullptr);
    }
    void processStereo(float* left, float* right, int frames,
                       const float* linearDrives, const float* inverseDrives) noexcept {
        processLane<true>(0, left, frames, linearDrives, inverseDrives);
        processLane<true>(1, right, frames, linearDrives, inverseDrives);
    }

private:
    static constexpr float trim = .31622776601683794f;
    static constexpr float shelfCenter = 5.906890869140625f; // log2(60 Hz)
    static constexpr float dcCenter = 2.321928024291992f;   // log2(5 Hz)
    struct Lane {
        RandomModulation thresholdDrift, filterDrift;
        tube_filters::Section input, recovery, output;
        std::array<tube_filters::Section, 3> bandpass;
        std::array<tube_filters::Section, 2> highpass;
        double envelope{}, control{};
        float lastShelf{}, lastHighpass{};
        std::uint32_t clock{};
    };
    struct Control { CharacterCurve::Gain gain; float blend; };

    Control controls(Lane& lane, float detector, float drift) const noexcept {
        const auto magnitude = std::abs(detector);
        const double peakDistance = magnitude - lane.envelope;
        lane.envelope += (peakDistance > 0. ? 1. : envelopeFall) * peakDistance;
        const double distance = static_cast<float>(lane.envelope) - lane.control;
        lane.control += (distance > 0. ? controlRise : controlFall) * distance;
        const float weight = std::clamp(static_cast<float>(lane.control), 0.f, 1.f);
        const float blend = ((weight * 2.f - 1.f) + 1.f) * .5f;
        const auto gain = calibration->at((weight * -2.f - 16.f) + drift * .2f);
        return {gain, blend};
    }

    template <bool moving>
    void processLane(unsigned channel, float* samples, int frames,
                     const float* linearDrives, const float* inverseDrives) noexcept {
        constexpr int interval = 32;
        auto& lane = lanes[channel];
        std::array<float, interval> drift, detector, blend, driveGain, compensation;
        while (frames > 0) {
            const int phase = static_cast<int>(lane.clock & (interval - 1));
            const int count = std::min(frames, interval - phase);
            const float first = lane.filterDrift.next();
            if (phase == 0) updateFilter(lane, first * .2f);
            for (int i = 1; i < count; ++i) (void)lane.filterDrift.next();
            for (int i = 0; i < count; ++i) drift[i] = lane.thresholdDrift.next();
            lane.clock += static_cast<unsigned>(count);
            for (int i = 0; i < count; ++i) samples[i] = noise.process(channel, samples[i]);
            for (int i = 0; i < count; ++i) {
                const float inputGain = moving ? linearDrives[i] : drive;
                samples[i] = lane.input.sample(-(samples[i] * inputGain * trim));
                detector[i] = std::clamp(samples[i], -.9f, .9f);
            }
            for (auto& section : lane.bandpass)
                for (int i = 0; i < count; ++i) detector[i] = section.sample(detector[i]);
            for (int i = 0; i < count; ++i) {
                const auto control = controls(lane, detector[i], drift[i]);
                driveGain[i] = control.gain.drive;
                compensation[i] = control.gain.compensation;
                blend[i] = control.blend;
            }
            tube_transfer::process(samples, driveGain.data(), compensation.data(), detector.data(), blend.data(), count);
            for (int i = 0; i < count; ++i) samples[i] = lane.recovery.sample(-samples[i]) * (1.f / trim);
            for (auto& section : lane.highpass)
                for (int i = 0; i < count; ++i) samples[i] = section.sample(samples[i]);
            for (int i = 0; i < count; ++i) {
                const float outputGain = moving ? inverseDrives[i] : inverseDrive;
                samples[i] = lane.output.sample(samples[i]) * outputGain;
            }
            if constexpr (moving) {
                linearDrives += count;
                inverseDrives += count;
            }
            samples += count;
            frames -= count;
        }
    }
    void updateFilter(Lane& lane, float offset) const noexcept {
        const float shelf = shelfCenter + offset;
        if (std::abs(shelf - lane.lastShelf) > std::numeric_limits<float>::epsilon()) {
            lane.input.coefficients = tube_filters::shelf(tube_filters::warp(sampleRate, shelf), shelfGain);
            lane.lastShelf = shelf;
        }
        const float highpass = dcCenter + offset;
        if (std::abs(highpass - lane.lastHighpass) > std::numeric_limits<float>::epsilon()) {
            tube_filters::configureHighpass(lane.highpass, tube_filters::warp(sampleRate, highpass));
            lane.lastHighpass = highpass;
        }
    }
    std::array<Lane, 2> lanes;
    CharacterNoise noise;
    const CharacterCurve* calibration{};
    double sampleRate{}, shelfGain{}, envelopeFall{}, controlRise{}, controlFall{};
    float drive = 3.98107171f, inverseDrive = 1.f / drive;
};
} // namespace adic
