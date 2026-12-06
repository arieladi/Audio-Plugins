// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "BrightCharacter.h"
#include "DiodeCharacter.h"
#include "TubeCharacter.h"
#include "ModulatedEnvelope.h"

namespace adic {
enum class ColourMode { Off, Tube, Diode, Bright };

class CharacterRack {
public:
    bool prepare(double rate, std::uint32_t seed, adi::mix::compressor::HoldStorage* history) {
        if (!history) {
            owned = std::make_unique<adi::mix::compressor::HoldStorage>();
            if (!owned->prepare(rate, 10.f)) return false;
            history = owned.get();
        }
        Seeds states(seed);
        if (!tube.prepare(rate, states.noise, states.tube, history)
            || !diode.prepare(rate, states.noise, states.diode, history)
            || !bright.prepare(rate, states.noise, states.bright, history)) return false;
        instanceSeed = seed;
        mode = ColourMode::Off;
        currentDrive = 0.f;
        parked = false;
        fresh = true;
        drive.prepare(rate);
        setDrive(0.f);
        return true;
    }

    void configure(ColourMode requested, std::uint32_t seed, float driveDb, bool restart,
                   bool beforeFirstSample) noexcept {
        if (seed != instanceSeed) {
            Seeds states(seed);
            tube.reseed(states.noise, states.tube);
            diode.reseed(states.noise, states.diode);
            bright.reseed(states.noise, states.bright);
            instanceSeed = seed;
            restart = true;
        }
        const bool immediate = beforeFirstSample || mode == ColourMode::Off || requested == ColourMode::Off;
        if (driveDb != currentDrive) {
            currentDrive = driveDb;
            setDrive(driveDb);
            drive.set(driveDb, immediate || parked);
        } else if (immediate && drive.remaining() > 0) {
            drive.set(driveDb, true);
        }
        if (mode != requested || restart) {
            mode = requested;
            resetStage();
        }
    }
    void reset() noexcept {
        parked = false;
        drive.set(currentDrive, true);
        resetStage();
    }
    void park(int count) noexcept {
        parked = true;
        drive.advance(count);
    }
    void process(float* left, float* right, int count) noexcept {
        if (count == 0) return;
        if (fresh) {
            parked = false;
            fresh = false;
        }
        if (drive.remaining() > 0) {
            const int moving = std::min(count, drive.remaining());
            processMoving(left, right, moving);
            count -= moving;
            if (count == 0) return;
            left += moving;
            right += moving;
        }
        if (parked) {
            const float gain = drive.fixedGain();
            resume(left[0], right[0], gain, 1.f / gain);
            ++left;
            ++right;
            --count;
        }
        switch (mode) {
            case ColourMode::Tube: tube.processStereo(left, right, count); break;
            case ColourMode::Diode: diode.processStereo(left, right, count); break;
            case ColourMode::Bright:
                for (int i = 0; i < count; ++i) {
                    left[i] = bright.process(0, left[i]);
                    right[i] = bright.process(1, right[i]);
                }
                break;
            case ColourMode::Off: break;
        }
    }
private:
    void resume(float& left, float& right, float gain, float inverse) noexcept {
        // Prime filter histories from the returning sample, preserving oscillator phase.
        parked = false;
        const auto wake = [&](auto& stage) {
            left = stage.resume(0, left, gain, inverse);
            right = stage.resume(1, right, gain, inverse);
        };
        switch (mode) {
            case ColourMode::Tube: wake(tube); break;
            case ColourMode::Diode: wake(diode); break;
            case ColourMode::Bright: wake(bright); break;
            case ColourMode::Off: break;
        }
    }
    void resetStage() noexcept {
        fresh = true;
        switch (mode) {
            case ColourMode::Tube: tube.reset(); break;
            case ColourMode::Diode: diode.reset(); break;
            case ColourMode::Bright: bright.reset(); break;
            case ColourMode::Off: break;
        }
    }

    void processMoving(float* left, float* right, int count) noexcept {
        constexpr int tileSize = 256;
        std::array<float, tileSize> gains, inverses;
        for (int pos = 0; pos < count; pos += tileSize) {
            const int frames = std::min(count - pos, tileSize);
            drive.anchor();
            drive.fill(gains.data(), inverses.data(), frames);
            const int first = parked ? 1 : 0;
            if (parked) resume(left[pos], right[pos], gains[0], inverses[0]);
            switch (mode) {
                case ColourMode::Tube:
                    tube.processStereo(left + pos + first, right + pos + first, frames - first,
                                       gains.data() + first, inverses.data() + first);
                    break;
                case ColourMode::Diode:
                    diode.processStereo(left + pos + first, right + pos + first, frames - first,
                                        gains.data() + first, inverses.data() + first);
                    break;
                case ColourMode::Bright:
                    for (int i = first; i < frames; ++i) {
                        left[pos+i] = bright.process(0, left[pos+i], gains[i], inverses[i]);
                        right[pos+i] = bright.process(1, right[pos+i], gains[i], inverses[i]);
                    }
                    break;
                case ColourMode::Off: break;
            }
        }
    }
    struct Seeds {
        explicit Seeds(std::uint32_t instance) noexcept {
            for (unsigned channel = 0; channel < 2; ++channel) {
                const auto a = ModulatedEnvelope::makeSeeds(instance ^ 0xd1b54a35u, channel);
                const auto b = ModulatedEnvelope::makeSeeds(instance ^ 0x94d049bbu, channel);
                const auto c = ModulatedEnvelope::makeSeeds(instance ^ 0x369dea0fu, channel);
                const auto d = ModulatedEnvelope::makeSeeds(instance ^ 0x7f4a7c15u, channel);
                noise[channel] = (a[0].bits << 8) ^ a[1].bits;
                diode[channel] = b[0];
                tube[channel] = {b[1], c[0]};
                bright[channel] = {c[1], d[0], d[1]};
            }
        }
        CharacterNoise::Seeds noise{};
        std::array<RandomModulation::Seed, 2> diode{};
        std::array<std::array<RandomModulation::Seed, 2>, 2> tube{};
        BrightCharacter::Seeds bright{};
    };
    void setDrive(float db) noexcept { tube.setDrive(db); diode.setDrive(db); bright.setDrive(db); }
    std::unique_ptr<adi::mix::compressor::HoldStorage> owned;
    TubeCharacter tube;
    DiodeCharacter diode;
    BrightCharacter bright;
    CharacterDrive drive;
    ColourMode mode = ColourMode::Off;
    std::uint32_t instanceSeed{};
    bool parked = false, fresh = true;
    float currentDrive{};
};
} // namespace adic
