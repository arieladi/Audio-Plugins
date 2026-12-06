// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "EnvelopeMath.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>

namespace adic {
// Derive drive and small-signal compensation together so the gain stays
// continuous between adjacent settings.
class CharacterCurve {
public:
    enum class Shape { Rounded, SoftKnee };
    struct Gain { float drive{}, compensation{}; };

    explicit CharacterCurve(Shape shape) noexcept
        : CharacterCurve(shape == Shape::Rounded ? -3.f : 0.f, [shape](float x) noexcept {
              return static_cast<float>(shape == Shape::Rounded
                  ? std::atan(x * (std::numbers::pi / 2.)) * (2. / std::numbers::pi)
                  : std::tanh(static_cast<double>(x)));
          }) {}

    template <class Transfer>
    CharacterCurve(float offset, const Transfer& transfer) noexcept {
        for (std::size_t i = 0; i < grid.size() - 1; ++i) {
            const float db = 72.f * (static_cast<float>(i) / 255.f)
                             + (offset - 36.f);
            const auto drive = static_cast<float>(std::pow(10., static_cast<double>(db) / 20.));
            const float probe = drive * .001f;
            const float span = transfer(probe) - transfer(-probe);
            grid[i] = {drive, (2.f / span) * .001f};
        }
        grid.back() = grid[255];
    }

    Gain at(float db) const noexcept {
        const float position = std::clamp((db + 36.f) * (1.f / 72.f), 0.f, 1.f) * 255.f;
        const auto index = static_cast<std::size_t>(position);
        const float fraction = position - static_cast<float>(index);
        const Gain& a = grid[index];
        const Gain& b = grid[index + 1];
        return {a.drive + (b.drive - a.drive) * fraction,
                a.compensation + (b.compensation - a.compensation) * fraction};
    }

    static float rounded(float input, Gain gain) noexcept {
        constexpr float halfPi = std::numbers::pi_v<float> / 2.f;
        const float x = input * gain.drive * halfPi;
        const float magnitude = std::abs(x);
        float reduced = magnitude;
        float bias = 0.f;
        if (magnitude > 2.41421356f) {
            reduced = -1.f / magnitude;
            bias = halfPi;
        } else if (magnitude > .41421356f) {
            reduced = (magnitude - 1.f) / (magnitude + 1.f);
            bias = halfPi / 2.f;
        }
        const float z = reduced * reduced;
        const float poly = ((.08053744f * z - .13877685f) * z + .19977711f) * z - .33332950f;
        const float angle = (poly * z * reduced + reduced) + bias;
        return std::copysign(angle, x) * (1.f / halfPi) * gain.compensation;
    }

    static float softKnee(float input, Gain gain, float knee) noexcept {
        const float x = input * gain.drive;
        const float magnitude = std::abs(x);
        if (magnitude <= knee) return x * gain.compensation;
        const float headroom = 1.f - knee;
        const float beyond = (magnitude - knee) / headroom;
        const float exp = envelope_math::amplitudeFromLog(std::min(beyond + beyond, 44.f));
        const float curved = knee + ((exp - 1.f) / (exp + 1.f)) * headroom;
        return std::copysign(curved, x) * gain.compensation;
    }
private:
    std::array<Gain, 257> grid;
};
} // namespace adic
