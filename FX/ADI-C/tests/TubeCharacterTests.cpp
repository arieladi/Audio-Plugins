// SPDX-License-Identifier: AGPL-3.0-or-later
#include "Engines/TubeCharacter.h"
#include <array>
#include <bit>
#include <cmath>
#include <cstdio>

namespace {
using Frame = std::array<float, 2>;
constexpr adic::TubeCharacter::ModulationSeeds seeds{
    std::array<adic::RandomModulation::Seed, 2>{{{23, 1.25}, {517, 1.5}}},
    std::array<adic::RandomModulation::Seed, 2>{{{91, 1.625}, {37, 1.875}}}
};

bool check(double rate) {
    adic::TubeCharacter stage;
    if (!stage.prepare(rate, {15, 171}, seeds)) return false;
    std::array<Frame, 2048> saved{};
    float colourDifference = 0.f, stereoDifference = 0.f;
    for (int pass = 0; pass != 3; ++pass) {
        if (pass == 2) {
            auto other = seeds;
            other[0][0].bits = 57;
            stage.reseed({53, 117}, other);
            for (int i = 0; i < 65; ++i) (void)stage.process(0, .5f);
            stage.reseed({15, 171}, seeds);
        } else stage.reset();
        stage.setDrive(-12.f);
        for (std::size_t i = 0; i < saved.size(); ++i) {
            if (i == 577) stage.setDrive(24.f);
            if (i == 1425) stage.setDrive(-24.f);
            const auto sample = static_cast<float>(.72 * std::sin(i * .053) + .18 * std::sin(i * .71));
            for (unsigned mainLane = 0; mainLane < 2; ++mainLane) {
                // Reversing lane order must not alter either lane's state.
                const unsigned lane = pass ? 1 - mainLane : mainLane;
                const float out = stage.process(lane, sample);
                if (!std::isfinite(out)) return false;
                if (pass && std::bit_cast<unsigned>(saved[i][lane]) != std::bit_cast<unsigned>(out)) return false;
                saved[i][lane] = out;
                colourDifference = std::max(colourDifference, std::abs(out - sample));
            }
            stereoDifference = std::max(stereoDifference, std::abs(saved[i][0] - saved[i][1]));
        }
    }
    stage.reset();
    std::array<std::array<float, 2048>, 2> audio{};
    for (std::size_t i = 0; i < saved.size(); ++i)
        audio[0][i] = audio[1][i] = static_cast<float>(.72 * std::sin(i * .053) + .18 * std::sin(i * .71));
    constexpr std::array<int, 6> lengths{1, 9, 32, 81, 7, 256};
    constexpr std::array<int, 3> ends{577, 1425, 2048};
    constexpr std::array<float, 3> db{-12.f, 24.f, -24.f};
    int position = 0;
    std::size_t block = 0;
    for (std::size_t setting = 0; setting < ends.size(); ++setting) {
        stage.setDrive(db[setting]);
        while (position < ends[setting]) {
            const int count = std::min(ends[setting] - position, lengths[block++ % lengths.size()]);
            stage.processStereo(audio[0].data() + position, audio[1].data() + position, count);
            position += count;
        }
    }
    for (std::size_t i = 0; i < saved.size(); ++i)
        for (unsigned c = 0; c < 2; ++c)
            if (std::bit_cast<unsigned>(audio[c][i]) != std::bit_cast<unsigned>(saved[i][c])) return false;
    return colourDifference > .001f && stereoDifference > 0.f;
}

bool transferEdges() {
    const std::array<float, 12> inputs{-0.f, 0.f, -.05f, .05f, -.95f, .95f, 1.9f, -1.9f,
                                       -80.f, 80.f, std::numeric_limits<float>::denorm_min(),
                                       -std::numeric_limits<float>::denorm_min()};
    for (const float level : {-1.f, -.2f, .9f, 1.f}) for (const float blend : {0.f, .2f, 1.f}) {
        auto samples = inputs;
        std::array<float, inputs.size()> gains, levels, blends;
        gains.fill(1.f);
        levels.fill(level);
        blends.fill(blend);
        const float knee = adic::tube_transfer::knee(level, blend);
        adic::tube_transfer::process(samples.data(), gains.data(), gains.data(), levels.data(), blends.data(), static_cast<int>(samples.size()));
        for (std::size_t i = 0; i < inputs.size(); ++i)
            if (std::bit_cast<unsigned>(samples[i]) != std::bit_cast<unsigned>(
                adic::tube_transfer::sample(inputs[i], {1.f, 1.f}, knee))) return false;
    }
    return true;
}

bool driveRamp(double rate) {
    adic::CharacterDrive drive;
    drive.prepare(rate, -12.f);
    const float quiet = adic::CharacterDrive::gainForDb(-12.f);
    const float loud = adic::CharacterDrive::gainForDb(12.f);
    if (drive.remaining() || drive.fixedGain() != quiet) return false;
    drive.set(12.f);
    const int duration = drive.remaining();
    if (duration != static_cast<int>(rate * .15) || drive.next() != quiet) return false;
    const float step = (loud - quiet) / static_cast<float>(duration);
    for (int elapsed = 1; elapsed < 151; ++elapsed) {
        if (elapsed == 64 || elapsed == 128) drive.anchor();
        const int origin = elapsed < 64 ? 0 : elapsed < 128 ? 64 : 128;
        const float base = quiet + static_cast<float>(origin) * step;
        if (drive.next() != static_cast<float>(base + static_cast<double>(elapsed-origin) * step)) return false;
    }
    const int pending = drive.remaining();
    drive.set(12.f);
    if (drive.remaining() != pending) return false;
    drive.set(-24.f);
    const float interrupted = quiet + 151.f * step;
    if (drive.remaining() != duration || drive.next() != interrupted) return false;
    drive.set(6.f, true);
    return drive.remaining() == 0 && drive.next() == adic::CharacterDrive::gainForDb(6.f);
}

bool movingAudio() {
    adic::TubeCharacter fixed, moving, partitioned;
    constexpr double rate = 48000.;
    for (auto* stage : {&fixed,&moving,&partitioned}) {
        if (!stage->prepare(rate, {71, 77}, seeds)) return false;
        stage->setDrive(12.f);
    }
    adic::CharacterDrive drive;
    drive.prepare(rate, 12.f);
    std::array<float, 192> gains{}, inverses{};
    std::array<float, 192> left{}, right{};
    for (std::size_t i = 0; i < gains.size(); ++i) {
        left[i] = static_cast<float>(std::sin(i * .351));
        right[i] = static_cast<float>(std::cos(i * .19));
    }
    for (int segment = 0; segment < 2; ++segment) {
        if (segment) drive.set(-12.f);
        drive.anchor();
        drive.fill(gains.data(), inverses.data(), static_cast<int>(gains.size()));
        auto a = left, b = right, c = left, d = right;
        moving.processStereo(a.data(), b.data(), 192, gains.data(), inverses.data());
        partitioned.processStereo(c.data(), d.data(), 71, gains.data(), inverses.data());
        partitioned.processStereo(c.data()+71, d.data()+71, 121, gains.data()+71, inverses.data()+71);
        if (a != c || b != d) return false;
        c = left;
        d = right;
        fixed.processStereo(c.data(), d.data(), 192);
        if ((a == c && b == d) != (segment == 0)) return false;
    }
    return true;
}
}

int main() {
    if (!transferEdges() || !movingAudio()) return 3;
    for (const double rate : {44100.,48000.,88200.,96000.,176400.,192000.,352800.,384000.,705600.,768000.}) {
        for (const double factor : {1.,2.,4.,8.,16.,32.}) {
            if (!driveRamp(rate * factor) || !check(rate * factor)) {
                std::fprintf(stderr, "Tube circuit failed at %.0f Hz x%.0f\n", rate, factor);
                return 1;
            }
        }
    }
    auto invalid = seeds;
    invalid[0][1].phase = 2.;
    adic::TubeCharacter stage;
    if (stage.prepare(48000., {15, 171}, invalid)) return 2;
    std::puts("Tube circuit, independent stereo state and deterministic reset passed at 60 processing rates.");
}
