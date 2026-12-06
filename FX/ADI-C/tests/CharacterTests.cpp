// SPDX-License-Identifier: AGPL-3.0-or-later
#include "Engines/DiodeCharacter.h"
#include "Engines/BrightCharacter.h"
#include <array>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstdint>

template <class Stage>
int checkRecall(Stage& stage) {
    stage.setDrive(12.f);
    std::array<std::array<float, 2>, 2048> first{};
    float stereoDifference{}, colourDifference{};
    for (int pass = 0; pass < 2; ++pass) {
        stage.reset();
        for (std::size_t i = 0; i < first.size(); ++i) {
            const float sample = static_cast<float>(.8 * std::sin(i * .17));
            for (unsigned lane = 0; lane < 2; ++lane) {
                const float output = stage.process(lane, sample);
                if (!std::isfinite(output) || std::abs(output) > 2.f) return 2;
                if (!pass) first[i][lane] = output;
                else if (first[i][lane] != output) return 3;
                colourDifference = std::max(colourDifference, std::abs(output - sample));
            }
            stereoDifference = std::max(stereoDifference, std::abs(first[i][0] - first[i][1]));
        }
    }
    if (!stereoDifference || colourDifference < .01f) return 4;
    return 0;
}

bool checkDiodeBlocks(double rate, const std::array<adic::RandomModulation::Seed, 2>& seeds) {
    adic::DiodeCharacter scalar, packed;
    if (!scalar.prepare(rate, {5, 17}, seeds) || !packed.prepare(rate, {5, 17}, seeds)) return false;
    scalar.setDrive(6.f);
    packed.setDrive(6.f);
    std::array<float, 513> left{}, right{}, expectedLeft{}, expectedRight{}, gains{}, inverses{};
    unsigned clock{};
    for (int length : {0, 1, 257, 2, 127, 3, 513, 255, 4}) {
        const bool moving = length % 2 == 1;
        for (int i = 0; i < length; ++i, ++clock) {
            left[i] = static_cast<float>(1.2 * std::sin(clock * .033));
            right[i] = static_cast<float>(.75 * std::cos(clock * .187));
            gains[i] = .5f + static_cast<float>(clock % 347) / 62.f;
            inverses[i] = 1.f / gains[i];
            expectedLeft[i] = moving ? scalar.process(0, left[i], gains[i], inverses[i]) : scalar.process(0, left[i]);
            expectedRight[i] = moving ? scalar.process(1, right[i], gains[i], inverses[i]) : scalar.process(1, right[i]);
        }
        if (moving) packed.processStereo(left.data(), right.data(), length, gains.data(), inverses.data());
        else packed.processStereo(left.data(), right.data(), length);
        for (int i = 0; i < length; ++i)
            if (std::bit_cast<std::uint32_t>(left[i]) != std::bit_cast<std::uint32_t>(expectedLeft[i])
                || std::bit_cast<std::uint32_t>(right[i]) != std::bit_cast<std::uint32_t>(expectedRight[i])) return false;
    }
    return true;
}

bool positiveOverdriveFoldsBack(const std::array<adic::RandomModulation::Seed, 2>& seeds) {
    adic::DiodeCharacter diode;
    if (!diode.prepare(48000., {5, 17}, seeds)) return false;
    diode.setDrive(0.f);
    const auto settled = [&](float level) {
        diode.reset();
        std::array<float, 2> output{};
        for (int i = 0; i < 10000; ++i)
            output = {diode.process(0, level), diode.process(1, -level)};
        return output;
    };
    const auto below = settled(12.f), middle = settled(20.f), above = settled(32.f), louder = settled(64.f);
    return below[0] > .8f && middle[0] > .25f && middle[0] < .55f
        && std::abs(above[0]) < .1f && std::abs(louder[0] - above[0]) < .002f
        && std::abs(below[1] - louder[1]) < .002f;
}

int main() {
    constexpr std::array<adic::RandomModulation::Seed, 2> seeds{{{23, 1.25}, {71, 1.875}}};
    if (!positiveOverdriveFoldsBack(seeds)) {
        std::fprintf(stderr, "Positive overload must fold back while the negative branch stays saturated\n");
        return 6;
    }
    const adic::BrightCharacter::Seeds brightSeeds{{{seeds[0], seeds[1], seeds[0]}, {seeds[1], seeds[0], seeds[1]}}};
    for (const double rate : {44100., 48000., 88200., 96000., 176400., 192000.,
                              352800., 384000., 705600., 768000., 24576000.}) {
        adic::DiodeCharacter diode;
        adic::BrightCharacter bright;
        if (!diode.prepare(rate, {5, 17}, seeds) || !bright.prepare(rate, {5, 17}, brightSeeds)) {
            std::fprintf(stderr, "Colour preparation failed at %.0f Hz\n", rate);
            return 1;
        }
        if (const auto result = checkRecall(diode)) return result;
        if (const auto result = checkRecall(bright)) return result;
        if (!checkDiodeBlocks(rate, seeds)) {
            std::fprintf(stderr, "Diode block and scalar output differed at %.0f Hz\n", rate);
            return 5;
        }
    }
    std::puts("Diode and bright colour, independent stereo drift and deterministic reset passed.");
}
