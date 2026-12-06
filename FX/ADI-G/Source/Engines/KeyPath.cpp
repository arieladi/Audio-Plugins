// SPDX-License-Identifier: AGPL-3.0-or-later
#include "KeyPath.hpp"
#include "adi/mix/filters/FiniteInput.hpp"
#include <algorithm>
#include <cmath>
#include <numbers>

namespace adi::mix::gate {
void KeyPath::Filter::set(double hz, double rate, bool hp, bool active) noexcept {
    if (enabled != active) channels = {};
    enabled = active;
    if (!enabled) return;
    const auto omega = static_cast<float>(2. * std::numbers::pi * std::min(hz / rate, .49));
    const double k = std::tan(.5f * omega);
    const auto kk = k * k;
    const auto damp = std::numbers::sqrt2_v<float> * k;
    const double scale = 1. / (1. + damp + kk);
    b0 = hp ? scale : kk * scale;
    b1 = (hp ? -2. : 2.) * b0;
    a1 = 2. * (kk - 1.) * scale;
    a2 = (1. - damp + kk) * scale;
}
float KeyPath::Filter::tick(float x, std::size_t ch) noexcept {
    for (auto& section : channels[ch]) {
        const double a = b0 * x;
        const double y = a + section.z1;
        section.z1 = b1 * x - a1 * y + section.z2;
        section.z2 = a - a2 * y;
        // Finish an inaudible tail before arithmetic crosses into denormals.
        if (std::abs(section.z1) < 1.e-30 && std::abs(section.z2) < 1.e-30) section = {};
        x = filters::finiteInput(y);
    }
    return x;
}
bool KeyPath::prepare(double sr) noexcept {
    if (!(sr >= 1200. && sr <= 3072000.)) return false;
    rate = sr;
    const auto initial = controls;
    controls.highPassHz = controls.lowPassHz = 0;
    reset();
    return configure(initial);
}
void KeyPath::reset() noexcept {
    high.channels = {};
    low.channels = {};
}
bool KeyPath::configure(const KeyPathControls& next) noexcept {
    const auto valid = [](double x, double lo, double hi) { return x >= lo && x <= hi; };
    if (rate == 0 || !valid(next.highPassHz, 5, 30000) || !valid(next.lowPassHz, 5, 30000) ||
        !valid(next.leftLevelDb, -36, 36) || !valid(next.rightLevelDb, -36, 36) ||
        !valid(next.leftMix, -1, 1) || !valid(next.rightMix, -1, 1)) return false;
    if (controls == next) return true;
    if (next.expert != controls.expert || next.highPassHz != controls.highPassHz)
        high.set(next.highPassHz, rate, true, next.expert && next.highPassHz > 5.);
    if (next.expert != controls.expert || next.lowPassHz != controls.lowPassHz)
        low.set(next.lowPassHz, rate, false, next.expert && next.lowPassHz < 30000.);
    for (std::size_t ch = 0; ch < 2; ++ch) {
        const double m = next.expert ? (ch == 0 ? next.leftMix : next.rightMix) : 0.;
        mixes[ch] = {static_cast<float>((1. - m) * .5), static_cast<float>((1. + m) * .5)};
        levels[ch] = next.expert ? static_cast<float>(std::exp((ch == 0 ? next.leftLevelDb : next.rightLevelDb) *
                                                   .1151292546497023)) : 1.f;
    }
    controls = next;
    return true;
}
void KeyPath::process(const float* const* source, float* const* key, float* const* monitor, int frames) noexcept {
    if (!key && !monitor) return;
    if (!high.enabled && !low.enabled && !monitor && source && key &&
        source[0] && source[1] && key[0] == source[0] && key[1] == source[1]) return;
    for (int i = 0; i < frames; ++i) {
        float x[2]{};
        for (std::size_t ch = 0; ch < 2; ++ch) {
            x[ch] = source && source[ch] ? filters::finiteInput(source[ch][i]) : 0.f;
            if (high.enabled) x[ch] = high.tick(x[ch], ch);
            if (low.enabled) x[ch] = low.tick(x[ch], ch);
        }
        for (std::size_t ch = 0; ch < 2; ++ch) {
            if (key && key[ch]) key[ch][i] = x[ch];
            if (monitor && monitor[ch]) monitor[ch][i] =
                filters::finiteInput((mixes[ch][0] * x[0] + mixes[ch][1] * x[1]) * levels[ch]);
        }
    }
}
void KeyPath::encode(float left, float right, float& mid, float& side) noexcept {
    mid = .5f * (left + right);
    side = .5f * (right - left);
}
void KeyPath::decode(float mid, float side, float& left, float& right) noexcept {
    left = mid - side;
    right = mid + side;
}
} // namespace adi::mix::gate
