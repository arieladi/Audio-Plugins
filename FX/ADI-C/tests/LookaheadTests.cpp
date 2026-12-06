// SPDX-License-Identifier: AGPL-3.0-or-later
#include "Engines/Lookahead.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <vector>

namespace {
bool parallelDryTiming(adic::Lookahead& unit) {
    if (!unit.prepare(48000.) || !unit.configure(1, 0.f)) return false;
    constexpr int frames = 400;
    std::array<float,frames> wet{}, dry{};
    for (int i = 0; i < frames; ++i) {
        dry[i] = static_cast<float>(i + 1) / 512.f;
        const bool separate = (i >= 81 && i < 98) || (i >= 109 && i < 218) || (i >= 314);
        wet[i] = separate ? -dry[i] : dry[i];
        float left = wet[i], right = -left, cleanLeft = dry[i], cleanRight = -cleanLeft;
        float keyLeft = 0.f, keyRight = 0.f;
        unit.delayBlock(&left, &right, &keyLeft, &keyRight, 1, &cleanLeft, &cleanRight, separate);
        const float expectedWet = i >= 48 ? wet[i - 48] : 0.f;
        const float expectedDry = i >= 48 ? dry[i - 48] : 0.f;
        if (left != expectedWet || right != -expectedWet || cleanLeft != expectedDry || cleanRight != -expectedDry)
            return false;
    }
    return true;
}
bool timing(adic::Lookahead &unit, int rate) {
    if (!unit.prepare(rate)) return false;
    for (int maximum : {0, 1, 2, 5, 10, 20}) {
        for (float request : {0.f, .125f, 2.5f, 6.25f, 20.f}) {
            unit.reset();
            if (!unit.configure(maximum, request)) return false;
            const int mainDelay = int(double(rate) * (maximum * .001));
            const int detectorDelay = mainDelay - int(rate * double(std::min(request, float(maximum))) * .001);
            if (unit.latency() != mainDelay || unit.detectorDelay() != detectorDelay) return false;
            for (int i = 0; i <= mainDelay + 3; ++i) {
                float l = i == 0 ? .5f : 0.f, r = -l, keyL = l * .5f, keyR = -keyL;
                float dryL = l, dryR = r;
                unit.delayBlock(&l, &r, &keyL, &keyR, 1, &dryL, &dryR);
                if (l != (i == mainDelay ? .5f : 0.f) || r != -l ||
                    keyL != (i == detectorDelay ? .25f : 0.f) || keyR != -keyL ||
                    l != dryL || r != dryR) return false;
            }
        }
    }
    return true;
}

bool qualityTaps(adic::Lookahead &unit) {
    struct Settings { double rate; int factor; int maximum; float request; };
    for (const auto row : {Settings{44100., 32, 5, 2.5f}, Settings{44100., 2, 1, .65f},
                           Settings{88200., 8, 1, .6f}, Settings{47950., 8, 2, 1.35f}}) {
        if (!unit.prepare(row.rate * row.factor, row.factor) || !unit.configure(row.maximum, row.request))
            return false;
        const int inputDelay = static_cast<int>(row.rate * (.001 * row.maximum));
        const int keyAdvance = static_cast<int>(row.rate * (.001 * row.request));
        if (unit.latency() != inputDelay * row.factor ||
            unit.detectorDelay() != (inputDelay - keyAdvance) * row.factor) return false;
    }
    return true;
}

bool movingHold(adic::Lookahead &unit) {
    if (!unit.prepare(48000.) || !unit.configure(20, 19.f)) return false;
    for (int i = -960; i < 0; ++i) {
        unit.smoothGain(i == -100 ? .125f : 1.f, 0);
        unit.smoothGain(1.f, 1);
    }
    if (!unit.configure(20, 0.f, false)) return false;
    // W shrinks from 912 previous samples to zero in 960 steps. The first
    // impulse ages out at frame 417 and the second at 778.
    for (int i = 0; i < 960; ++i) {
        const float expected = i < 417 ? .125f : (i >= 605 && i < 778 ? .5f : 1.f);
        if (!unit.shaping() || unit.smoothGain(i == 605 ? .5f : 1.f, 0) != expected ||
            unit.smoothGain(1.f, 1) != 1.f) return false;
    }
    return !unit.shaping();
}
bool retargetEnabledAverage(adic::Lookahead &unit) {
    if (!unit.prepare(48000.) || !unit.configure(20, 16.f)) return false;
    constexpr int event = 192;
    std::array<float, 416> firstAverage{};
    for (int i = 0; i < static_cast<int>(firstAverage.size()); ++i) {
        if (i == event && !unit.configure(20, 2.f, false)) return false;
        const float widthMs = i < event ? 7.875f : 7.875f - (i - event) * (7.f / 960.f);
        const int width = 1 + static_cast<int>(48.f * widthMs);
        const int missing = std::max(0, width - i - 1);
        firstAverage[i] = (.25f * (width - missing) + missing) / static_cast<float>(width);
        double total = missing;
        for (int j = std::max(0, i + 1 - width); j <= i; ++j) total += firstAverage[j];
        const auto measured = unit.smoothGain(.25f, 0);
        if (std::abs(measured - static_cast<float>(total / width)) > 1.e-6f) return false;
    }
    return true;
}
bool smoothing(adic::Lookahead &unit) {
    // At 48 kHz and 2.5 ms the minimum includes 120 prior detector samples.
    // Each consecutive average covers 55 samples, with unity before startup.
    if (!unit.prepare(48000.) || !unit.configure(5, 2.5f)) return false;
    std::vector<float> input(800, 1.f), minimum(input), mean(input);
    for (std::size_t i = 0; i < input.size(); ++i) {
        if (i % 171 == 0) input[i] = .25f;
        else if (i % 103 == 0) input[i] = .7f;
        minimum[i] = *std::min_element(input.begin() + std::max(0, int(i) - 120), input.begin() + i + 1);
        auto average = [i](const std::vector<float> &v) {
            double total = 0;
            for (int k = 0; k < 55; ++k) total += k > int(i) ? 1.f : v[i - k];
            return static_cast<float>(total / 55.);
        };
        mean[i] = average(minimum);
        if (std::abs(unit.smoothGain(input[i], 0) - average(mean)) > 1.e-7f ||
            unit.smoothGain(1.f, 1) != 1.f) return false;
    }
    unit.reset();
    return unit.smoothGain(1.f, 0) == 1.f && !unit.configure(12, 0.f);
}
}
int main() {
    adic::Lookahead unit;
    if (!parallelDryTiming(unit)) { std::fputs("Dry or wet timing changed across a routing switch\n", stderr); return 1; }
    for (int rate : {44100, 48000, 88200, 96000, 176400, 192000, 352800, 384000, 705600, 768000})
        if (!timing(unit, rate)) { std::fprintf(stderr, "Delay mismatch at %d Hz\n", rate); return 1; }
    if (!qualityTaps(unit)) { std::fputs("Fractional lookahead taps fell between input frames\n", stderr); return 1; }
    if (!retargetEnabledAverage(unit)) { std::fputs("Retargeted average mismatch\n", stderr); return 1; }
    if (!movingHold(unit)) { std::fputs("Moving gain hold mismatch\n", stderr); return 1; }
    if (!smoothing(unit)) { std::fputs("Gain smoothing mismatch\n", stderr); return 1; }
    return 0;
}
